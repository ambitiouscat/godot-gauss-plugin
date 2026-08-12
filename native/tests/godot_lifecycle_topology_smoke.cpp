#include <gdspatial/core/godot_buffer_completion_ingress.h>
#include <gdspatial/core/godot_res_asset_accessor.h>
#include <gdspatial/core/godot_worker_task_processor.h>
#include <gdspatial/core/spatial_asset_accessor_router.h>
#include <gdspatial/core/spatial_process_services.h>
#include <gdspatial/core/spatial_raw_byte_budget.h>
#include <gdspatial/core/spatial_tileset_instance.h>
#include <gdspatial/core/spatial_tileset_work_ledger.h>
#include <gdspatial/core/spatial_view_context.h>

#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/Future.h>

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/sub_viewport.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/core/memory.hpp>
#include <godot_cpp/godot.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace gdspatial::test {
namespace {

constexpr std::size_t world_count = 2;
constexpr std::size_t tilesets_per_world = 2;
constexpr std::size_t views_per_world = 2;
constexpr std::size_t tileset_count = world_count * tilesets_per_world;
constexpr std::size_t view_count = world_count * views_per_world;
constexpr std::uint64_t cycle_count = 100;
constexpr std::uint64_t content_bytes = 16;
constexpr std::uint64_t decoded_bytes = 64;
constexpr std::uint64_t transition_bytes = 16;
constexpr std::uint64_t workspace_bytes = 128;
constexpr std::string_view root_uri =
    "res://lifecycle_topology/tileset.json";

[[nodiscard]] SpatialBudgetConfig budget_config() noexcept {
    return {
        64 * 1024 * 1024,
        16 * 1024 * 1024,
        32 * 1024 * 1024,
        8 * 1024 * 1024,
        4 * 1024 * 1024,
        48 * 1024 * 1024,
        8,
    };
}

[[nodiscard]] std::array<double, 16> projection_values(
    const godot::Projection& projection) {
    std::array<double, 16> result{};
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            result[static_cast<std::size_t>(column * 4 + row)] =
                static_cast<double>(projection[column][row]);
        }
    }
    return result;
}

[[nodiscard]] bool all_budget_bytes_zero(
    const SpatialBudgetSnapshot& snapshot) noexcept {
    return snapshot.process_raw_inflight == 0 &&
        snapshot.physical_gpu.reserved == 0 &&
        snapshot.physical_gpu.committed == 0 &&
        snapshot.physical_gpu.pending_retirement == 0 &&
        snapshot.staging.reserved == 0 &&
        snapshot.staging.committed == 0 &&
        snapshot.staging.pending_retirement == 0 &&
        snapshot.world_decoded_reserved == 0 &&
        snapshot.world_decoded_committed == 0 &&
        snapshot.world_decoded_pending_retirement == 0 &&
        snapshot.world_transition_reserved == 0 &&
        snapshot.world_transition_committed == 0 &&
        snapshot.world_transition_pending_retirement == 0 &&
        snapshot.view_workspace_reserved == 0 &&
        snapshot.view_workspace_committed == 0 &&
        snapshot.view_workspace_pending_retirement == 0 &&
        snapshot.active_tickets == 0 && snapshot.active_loads == 0;
}

} // namespace

class GodotLifecycleTopologySmoke final : public godot::Node {
    GDCLASS(GodotLifecycleTopologySmoke, godot::Node)

public:
    void _ready() override {
        set_process(true);
        if (!initialize_real_topology()) {
            fail("real RenderingDevice, World3D, tileset anchors, or views are invalid");
            return;
        }
        processor_ = std::make_shared<GodotWorkerTaskProcessor>();
        if (!processor_->valid()) {
            fail("Godot WorkerThreadPool task processor is invalid");
            return;
        }
        start_cycle();
    }

    void _process(double) override {
        ++frames_;
        if (services_) {
            services_->async_system().dispatchMainThreadTasks();
        }
        if (failed_) {
            finish_failure();
            return;
        }
        if (frames_ > 30000) {
            fail("timed out before the 100-cycle topology drained");
            return;
        }

        switch (phase_) {
        case Phase::waiting_for_roots:
            poll_roots();
            break;
        case Phase::waiting_for_completions:
            poll_completions();
            break;
        case Phase::waiting_for_render_cleanup:
            poll_render_cleanup();
            break;
        case Phase::waiting_for_tileset_destruction:
            poll_tileset_destruction();
            break;
        case Phase::complete:
            break;
        }
    }

protected:
    static void _bind_methods() {}

private:
    enum class Phase : std::uint8_t {
        waiting_for_roots,
        waiting_for_completions,
        waiting_for_render_cleanup,
        waiting_for_tileset_destruction,
        complete,
    };

    struct ViewRecord final {
        SpatialOwnerId owner_id = 0;
        SpatialOwnerId world_id = 0;
        godot::Camera3D* camera = nullptr;
        godot::SubViewport* viewport = nullptr;
        std::unique_ptr<SpatialViewContext> context;
        bool registered = false;
    };

    struct TilesetRecord final {
        SpatialTilesetOwnerId tileset_id = 0;
        SpatialAdapterOwnerId adapter_id = 0;
        SpatialOwnerId world_id = 0;
        std::unique_ptr<SpatialTilesetInstance> instance;
        std::unique_ptr<SpatialTilesetWorkLedger> work;
        std::unique_ptr<SpatialReadinessOverlay> readiness;
        godot::Ref<GodotBufferCompletionIngress> ingress;
        GodotBufferCompletionIngress* ingress_owner = nullptr;
        SpatialContentOwnerTag tag;
        SpatialTilesetWorkTicket work_ticket;
        std::vector<std::uint64_t> budget_tickets;
        std::uint64_t load_token = 0;
        godot::RID buffer;
        bool root_ready = false;
        bool cancel_expected = false;
        bool unload_started = false;
        bool unloaded = false;
        bool budget_retirement_started = false;
        std::atomic<bool> worker_admitted{false};
        std::atomic<bool> main_advanced{false};
        std::atomic<bool> render_submitted{false};
        std::atomic<bool> render_submission_valid{false};
        std::atomic<bool> render_cleanup_done{false};
        std::atomic<bool> render_cleanup_valid{false};
    };

    [[nodiscard]] bool initialize_real_topology() {
        godot::RenderingServer* server =
            godot::RenderingServer::get_singleton();
        godot::RenderingDevice* device =
            server == nullptr ? nullptr : server->get_rendering_device();
        if (device == nullptr) {
            return false;
        }
        rendering_device_owner_id_ = device->get_instance_id();
        if (rendering_device_owner_id_ == 0) {
            return false;
        }

        for (std::size_t world_index = 0; world_index < world_count;
             ++world_index) {
            worlds_[world_index].instantiate();
            if (worlds_[world_index].is_null()) {
                return false;
            }
            godot::SubViewport* viewport = memnew(godot::SubViewport);
            viewport->set_name(
                godot::String("LifecycleWorldViewport") +
                godot::String::num_int64(
                    static_cast<std::int64_t>(world_index)));
            viewport->set_size(godot::Vector2i(320, 180));
            viewport->set_update_mode(godot::SubViewport::UPDATE_DISABLED);
            viewport->set_world_3d(worlds_[world_index]);
            add_child(viewport);
            world_viewports_[world_index] = viewport;

            const SpatialOwnerId world_id =
                worlds_[world_index]->get_instance_id();
            if (world_id == 0 ||
                !worlds_[world_index]->get_scenario().is_valid() ||
                !worlds_[world_index]->get_space().is_valid()) {
                return false;
            }
            world_owner_ids_[world_index] = world_id;

            for (std::size_t view_index = 0; view_index < views_per_world;
                 ++view_index) {
                godot::Camera3D* camera = memnew(godot::Camera3D);
                camera->set_name(
                    godot::String("LifecycleCamera") +
                    godot::String::num_int64(
                        static_cast<std::int64_t>(
                            world_index * views_per_world + view_index)));
                camera->set_perspective(
                    view_index == 0 ? 65.0F : 50.0F,
                    0.1F,
                    10000.0F);
                camera->set_position(godot::Vector3(
                    static_cast<godot::real_t>(world_index * 5),
                    static_cast<godot::real_t>(view_index * 2 + 1),
                    static_cast<godot::real_t>(8 + view_index * 3)));
                viewport->add_child(camera);
                cameras_[world_index][view_index] = camera;
                const SpatialOwnerId view_id = camera->get_instance_id();
                if (view_id == 0) {
                    return false;
                }
                view_owner_ids_[world_index][view_index] = view_id;
            }

            for (std::size_t tileset_index = 0;
                 tileset_index < tilesets_per_world;
                 ++tileset_index) {
                godot::Node3D* anchor = memnew(godot::Node3D);
                anchor->set_name(
                    godot::String("LifecycleTilesetAnchor") +
                    godot::String::num_int64(
                        static_cast<std::int64_t>(
                            world_index * tilesets_per_world + tileset_index)));
                viewport->add_child(anchor);
                tileset_anchors_[world_index][tileset_index] = anchor;
                if (anchor->get_instance_id() == 0) {
                    return false;
                }
            }
        }
        return world_owner_ids_[0] != world_owner_ids_[1];
    }

    [[nodiscard]] SpatialViewInput view_input(
        std::size_t world_index,
        std::size_t view_index) const {
        godot::Camera3D& camera = *cameras_[world_index][view_index];
        godot::SubViewport& viewport = *world_viewports_[world_index];
        SpatialViewInput input;
        input.source = view_index == 0
            ? SpatialViewSourceKind::runtime_camera
            : SpatialViewSourceKind::editor_camera;
        input.camera_owner_id = camera.get_instance_id();
        input.viewport_owner_id = viewport.get_instance_id();
        input.view_matrix = projection_values(
            godot::Projection(
                camera.get_camera_transform().affine_inverse()));
        input.projection_matrix =
            projection_values(camera.get_camera_projection());
        input.viewport_width = 320;
        input.viewport_height = 180;
        input.subview_count = 1;
        return input;
    }

    void start_cycle() {
        ++cycle_;
        views_.clear();
        tilesets_.clear();
        futures_.clear();

        services_ = std::make_unique<SpatialProcessServices>(processor_);
        if (!services_->valid() ||
            services_->register_rendering_device(
                rendering_device_owner_id_,
                budget_config()) != SpatialProcessServicesResult::registered) {
            fail("process service or RenderingDevice registration failed");
            return;
        }
        for (const SpatialOwnerId world_id : world_owner_ids_) {
            if (services_->register_world(
                    world_id,
                    rendering_device_owner_id_) !=
                SpatialProcessServicesResult::registered) {
                fail("World3D runtime registration failed");
                return;
            }
        }

        if (!create_views()) {
            fail("explicit view registration or workspace admission failed");
            return;
        }

        SpatialAccessorRouteConfig route;
        route.enable_project_res = true;
        route.declared_project_root_uri = "res://lifecycle_topology";
        const std::shared_ptr<CesiumAsync::IAssetAccessor> accessor =
            services_->make_asset_accessor(route);
        accessor_router_ =
            std::dynamic_pointer_cast<SpatialAssetAccessorRouter>(accessor);
        if (!accessor || !accessor_router_) {
            fail("process-owned res:// accessor router failed");
            return;
        }

        SpatialBudgetCoordinator* coordinator =
            services_->budget_coordinator(rendering_device_owner_id_);
        if (coordinator == nullptr) {
            fail("RenderingDevice budget coordinator is unavailable");
            return;
        }

        tilesets_.reserve(tileset_count);
        for (std::size_t world_index = 0; world_index < world_count;
             ++world_index) {
            for (std::size_t tileset_index = 0;
                 tileset_index < tilesets_per_world;
                 ++tileset_index) {
                auto record = std::make_unique<TilesetRecord>();
                record->world_id = world_owner_ids_[world_index];
                record->tileset_id =
                    tileset_anchors_[world_index][tileset_index]
                        ->get_instance_id();
                record->adapter_id =
                    record->tileset_id +
                    static_cast<SpatialAdapterOwnerId>(1000000);
                record->cancel_expected =
                    tileset_index == 1;
                record->instance = services_->make_tileset_instance(
                    record->world_id,
                    record->tileset_id,
                    record->adapter_id,
                    accessor);
                const SpatialLoadAdmission load = coordinator->begin_load();
                if (!record->instance ||
                    load.result != SpatialBudgetResult::accepted ||
                    record->instance->request_load(root_uri) !=
                        SpatialTilesetInstanceResult::accepted) {
                    fail("real Cesium tileset request was not admitted");
                    return;
                }
                record->load_token = load.token;
                tilesets_.push_back(std::move(record));
            }
        }
        phase_ = Phase::waiting_for_roots;
    }

    [[nodiscard]] bool create_views() {
        views_.reserve(view_count);
        for (std::size_t world_index = 0; world_index < world_count;
             ++world_index) {
            for (std::size_t view_index = 0; view_index < views_per_world;
                 ++view_index) {
                auto record = std::make_unique<ViewRecord>();
                record->owner_id =
                    view_owner_ids_[world_index][view_index];
                record->world_id = world_owner_ids_[world_index];
                record->camera = cameras_[world_index][view_index];
                record->viewport = world_viewports_[world_index];
                if (services_->register_view(
                        record->owner_id,
                        record->world_id) !=
                    SpatialProcessServicesResult::registered) {
                    return false;
                }
                record->registered = true;
                record->context = services_->make_view_context(
                    record->owner_id,
                    "lifecycle-conformance-workspace-v1",
                    "lifecycle-conformance-pipeline-v1");
                if (!record->context ||
                    record->context->update_input(
                        view_input(world_index, view_index)) !=
                        SpatialViewContextResult::accepted ||
                    record->context->begin_frame(workspace_bytes) !=
                        SpatialViewContextResult::accepted) {
                    return false;
                }
                views_.push_back(std::move(record));
            }
        }
        return services_->snapshot().live_views == view_count;
    }

    void poll_roots() {
        bool all_ready = true;
        for (const std::unique_ptr<TilesetRecord>& record : tilesets_) {
            if (record->root_ready) {
                continue;
            }
            const SpatialTilesetInstanceResult result =
                record->instance->pump_main_thread();
            if (result == SpatialTilesetInstanceResult::pending) {
                all_ready = false;
                continue;
            }
            if (result != SpatialTilesetInstanceResult::root_ready) {
                fail("a real Cesium root failed before streaming");
                return;
            }
            record->root_ready = true;
        }
        if (!all_ready) {
            return;
        }

        SpatialBudgetCoordinator* coordinator =
            services_->budget_coordinator(rendering_device_owner_id_);
        if (coordinator == nullptr) {
            fail("budget coordinator disappeared after root load");
            return;
        }
        for (const std::unique_ptr<TilesetRecord>& record : tilesets_) {
            if (coordinator->finish_load(record->load_token) !=
                    SpatialBudgetResult::released ||
                record->instance->pause_streaming() !=
                    SpatialTilesetInstanceResult::accepted ||
                record->instance->resume_streaming() !=
                    SpatialTilesetInstanceResult::accepted) {
                fail("root load accounting or explicit pause/resume failed");
                return;
            }
            record->load_token = 0;
        }
        if (!start_conformance_jobs(*coordinator)) {
            fail("renderer-neutral worker/main/render admission failed");
            return;
        }
        phase_ = Phase::waiting_for_completions;
    }

    [[nodiscard]] bool reserve_budget(
        TilesetRecord& record,
        SpatialBudgetCoordinator& coordinator,
        SpatialBudgetCategory category,
        std::uint64_t bytes,
        std::string identity = {}) {
        const SpatialBudgetTicket ticket = coordinator.reserve({
            category,
            record.world_id,
            bytes,
            SpatialBudgetFailureMode::fail_root,
            identity,
        });
        if (ticket.result != SpatialBudgetResult::accepted ||
            ticket.ticket_id == 0 ||
            coordinator.commit(ticket.ticket_id) !=
                SpatialBudgetResult::committed) {
            return false;
        }
        record.budget_tickets.push_back(ticket.ticket_id);
        return true;
    }

    [[nodiscard]] bool start_conformance_jobs(
        SpatialBudgetCoordinator& coordinator) {
        futures_.reserve(tilesets_.size());
        for (std::size_t index = 0; index < tilesets_.size(); ++index) {
            TilesetRecord& record = *tilesets_[index];
            const SpatialTilesetInstanceSnapshot instance =
                record.instance->snapshot();
            const SpatialGeneration generation =
                instance.lifecycle.active_generation;
            if (!instance.root_available || generation == 0) {
                return false;
            }
            record.work =
                std::make_unique<SpatialTilesetWorkLedger>(
                    record.tileset_id);
            record.readiness =
                std::make_unique<SpatialReadinessOverlay>(
                    record.tileset_id);
            record.tag = {
                record.tileset_id,
                record.adapter_id,
                static_cast<SpatialContentId>(
                    cycle_ * 100 + index + 1),
                generation,
                1,
            };
            record.ingress.instantiate();
            record.ingress_owner = record.ingress.ptr();
            const std::string allocation_identity =
                "lifecycle-cycle-" + std::to_string(cycle_) +
                "-tileset-" + std::to_string(index);
            if (record.work->configure_generation(generation) !=
                    SpatialTilesetWorkResult::configured ||
                record.readiness->consume_cesium_selection(
                    generation,
                    1,
                    SpatialRefinementMode::replace,
                    true,
                    {record.tag}) != SpatialReadinessResult::accepted ||
                record.ingress_owner == nullptr ||
                record.ingress_owner->configure(*record.readiness) !=
                    GodotCompletionIngressResult::configured ||
                !reserve_budget(
                    record,
                    coordinator,
                    SpatialBudgetCategory::decoded_cpu,
                    decoded_bytes) ||
                !reserve_budget(
                    record,
                    coordinator,
                    SpatialBudgetCategory::transition,
                    transition_bytes) ||
                !reserve_budget(
                    record,
                    coordinator,
                    SpatialBudgetCategory::staging_upload,
                    content_bytes) ||
                !reserve_budget(
                    record,
                    coordinator,
                    SpatialBudgetCategory::physical_gpu,
                    content_bytes,
                    allocation_identity)) {
                return false;
            }

            futures_.emplace_back(
                services_->async_system()
                    .runInWorkerThread([this, index]() {
                        TilesetRecord& worker_record =
                            *tilesets_[index];
                        const SpatialTilesetWorkTransition admitted =
                            worker_record.work->admit_worker(
                                worker_record.tag);
                        worker_record.work_ticket = admitted.ticket;
                        worker_record.worker_admitted.store(
                            admitted.result ==
                                SpatialTilesetWorkResult::admitted,
                            std::memory_order_release);
                    })
                    .thenInMainThread([this, index]() {
                        advance_job_to_render(index);
                    }));
        }
        return true;
    }

    void advance_job_to_render(std::size_t index) {
        TilesetRecord& record = *tilesets_[index];
        if (!record.worker_admitted.load(std::memory_order_acquire)) {
            record.main_advanced.store(false, std::memory_order_release);
            return;
        }
        SpatialTilesetWorkTransition main =
            record.work->advance(record.work_ticket, WorkLane::main);
        if (main.result != SpatialTilesetWorkResult::advanced ||
            record.readiness->mark_decoded(record.tag) !=
                SpatialReadinessResult::accepted ||
            record.readiness->mark_main_prepared(record.tag) !=
                SpatialReadinessResult::accepted ||
            record.readiness->mark_upload_submitted(record.tag) !=
                SpatialReadinessResult::accepted) {
            record.main_advanced.store(false, std::memory_order_release);
            return;
        }
        SpatialTilesetWorkTransition render =
            record.work->advance(main.ticket, WorkLane::render);
        if (render.result != SpatialTilesetWorkResult::advanced) {
            record.main_advanced.store(false, std::memory_order_release);
            return;
        }
        record.work_ticket = render.ticket;
        record.main_advanced.store(true, std::memory_order_release);
        godot::RenderingServer* server =
            godot::RenderingServer::get_singleton();
        if (server == nullptr) {
            return;
        }
        server->call_on_render_thread(
            callable_mp(
                this,
                &GodotLifecycleTopologySmoke::run_render_submission)
                .bind(static_cast<std::int64_t>(index)));
    }

    void run_render_submission(std::int64_t bound_index) {
        const std::size_t index =
            static_cast<std::size_t>(bound_index);
        TilesetRecord& record = *tilesets_[index];
        godot::RenderingServer* server =
            godot::RenderingServer::get_singleton();
        godot::RenderingDevice* device =
            server == nullptr ? nullptr : server->get_rendering_device();
        bool valid = server != nullptr && device != nullptr &&
            server->is_on_render_thread() &&
            record.main_advanced.load(std::memory_order_acquire);
        if (valid) {
            godot::PackedByteArray bytes;
            bytes.resize(static_cast<std::int64_t>(content_bytes));
            for (std::int64_t byte = 0; byte < bytes.size(); ++byte) {
                bytes.ptrw()[byte] = static_cast<std::uint8_t>(
                    (cycle_ + index + static_cast<std::size_t>(byte)) &
                    0xffU);
            }
            record.buffer =
                device->storage_buffer_create(content_bytes, bytes);
            SpatialTilesetWorkTransition resident =
                record.work->advance(
                    record.work_ticket,
                    WorkLane::rendering_device_resource);
            valid = record.buffer.is_valid() &&
                resident.result == SpatialTilesetWorkResult::advanced;
            if (valid) {
                record.work_ticket = resident.ticket;
                valid =
                    record.ingress_owner->submit_buffer_completion(
                        *device,
                        record.buffer,
                        record.tag,
                        0,
                        static_cast<std::uint32_t>(content_bytes)) ==
                    GodotCompletionIngressResult::scheduled;
            }
            if (valid && record.cancel_expected) {
                valid =
                    record.ingress_owner->cancel_content(record.tag) ==
                        GodotCompletionIngressResult::cancelled &&
                    record.work->cancel_content(record.tag) ==
                        SpatialTilesetWorkResult::cancelled;
            }
        }
        record.render_submission_valid.store(
            valid,
            std::memory_order_release);
        record.render_submitted.store(true, std::memory_order_release);
    }

    void poll_completions() {
        bool all_complete = true;
        for (const std::unique_ptr<TilesetRecord>& record : tilesets_) {
            if (!record->render_submitted.load(std::memory_order_acquire) ||
                !record->render_submission_valid.load(
                    std::memory_order_acquire)) {
                if (record->render_submitted.load(
                        std::memory_order_acquire)) {
                    fail("render submission or cancellation failed");
                    return;
                }
                all_complete = false;
                continue;
            }
            const GodotCompletionIngressSnapshot completion =
                record->ingress_owner->snapshot();
            if (completion.pending_callbacks != 0) {
                all_complete = false;
                continue;
            }
            const bool expected =
                completion.scheduled_callbacks == 1 &&
                completion.callback_thread_violations == 0 &&
                (record->cancel_expected
                     ? completion.accepted_completions == 0 &&
                         completion.logical_cancellations == 1 &&
                         completion.suppressed_callbacks == 1
                     : completion.accepted_completions == 1 &&
                         completion.logical_cancellations == 0 &&
                         completion.suppressed_callbacks == 0);
            if (!expected) {
                fail("completion counters did not match accepted/cancelled topology");
                return;
            }
        }
        if (!all_complete) {
            return;
        }

        if (!begin_reverse_cleanup()) {
            fail("shutdown admission, retirement, or render cleanup scheduling failed");
            return;
        }
        phase_ = Phase::waiting_for_render_cleanup;
    }

    [[nodiscard]] bool begin_reverse_cleanup() {
        if (services_->begin_shutdown() !=
            SpatialProcessServicesResult::shutdown_started) {
            return false;
        }
        SpatialBudgetCoordinator* coordinator =
            services_->budget_coordinator(rendering_device_owner_id_);
        godot::RenderingServer* server =
            godot::RenderingServer::get_singleton();
        if (coordinator == nullptr || server == nullptr) {
            return false;
        }

        for (std::size_t index = 0; index < tilesets_.size(); ++index) {
            TilesetRecord& record = *tilesets_[index];
            if (!record.cancel_expected &&
                record.readiness->commit_at_frame_boundary(
                    record.tag.tileset_generation,
                    1) != SpatialReadinessResult::committed) {
                return false;
            }
            record.ingress_owner->begin_shutdown();
            if (record.work->begin_shutdown(
                    record.tag.tileset_generation) !=
                    SpatialTilesetWorkResult::shutdown_started) {
                return false;
            }
            (void)record.readiness->invalidate_tileset_generation(
                record.tag.tileset_generation);
            for (const std::uint64_t ticket : record.budget_tickets) {
                if (coordinator->begin_retire(ticket) !=
                    SpatialBudgetResult::retirement_started) {
                    return false;
                }
            }
            record.budget_retirement_started = true;
            server->call_on_render_thread(
                callable_mp(
                    this,
                    &GodotLifecycleTopologySmoke::run_render_cleanup)
                    .bind(static_cast<std::int64_t>(index)));
        }
        return true;
    }

    void run_render_cleanup(std::int64_t bound_index) {
        const std::size_t index =
            static_cast<std::size_t>(bound_index);
        TilesetRecord& record = *tilesets_[index];
        godot::RenderingServer* server =
            godot::RenderingServer::get_singleton();
        godot::RenderingDevice* device =
            server == nullptr ? nullptr : server->get_rendering_device();
        bool valid = server != nullptr && device != nullptr &&
            server->is_on_render_thread() &&
            record.ingress_owner->confirm_render_thread_drain() ==
                GodotCompletionIngressResult::drained;
        if (device != nullptr && record.buffer.is_valid()) {
            device->free_rid(record.buffer);
            record.buffer = godot::RID();
        } else {
            valid = false;
        }
        // begin_shutdown() invalidates publication for every still-owned ticket.
        // Retirement is successful when complete() removes that ticket and
        // reports the intentionally suppressed publication as cancelled.
        valid = record.work->complete(record.work_ticket) ==
                SpatialTilesetWorkResult::cancelled &&
            valid;
        record.render_cleanup_valid.store(
            valid,
            std::memory_order_release);
        record.render_cleanup_done.store(
            true,
            std::memory_order_release);
    }

    void poll_render_cleanup() {
        for (const std::unique_ptr<TilesetRecord>& record : tilesets_) {
            if (!record->render_cleanup_done.load(
                    std::memory_order_acquire)) {
                return;
            }
            if (!record->render_cleanup_valid.load(
                    std::memory_order_acquire)) {
                fail("render-thread completion drain or RID retirement failed");
                return;
            }
        }

        SpatialBudgetCoordinator* coordinator =
            services_->budget_coordinator(rendering_device_owner_id_);
        if (coordinator == nullptr) {
            fail("budget coordinator disappeared before retirement acknowledgement");
            return;
        }
        for (const std::unique_ptr<TilesetRecord>& record : tilesets_) {
            for (const std::uint64_t ticket : record->budget_tickets) {
                if (coordinator->finish_retire(ticket) !=
                    SpatialBudgetResult::released) {
                    fail("feature budget ticket did not finish retirement");
                    return;
                }
            }
            for (int barrier = 0; barrier < 4; ++barrier) {
                const SpatialTilesetWorkResult result =
                    record->work->advance_shutdown_barrier();
                if (result == SpatialTilesetWorkResult::drain_pending ||
                    result == SpatialTilesetWorkResult::invalid_state) {
                    fail("work ledger reverse barrier did not drain");
                    return;
                }
                if (result == SpatialTilesetWorkResult::drained) {
                    break;
                }
            }
            if (!record->work->snapshot().safe_to_release ||
                record->readiness->retire_all(
                    record->tag.tileset_generation) !=
                    SpatialReadinessResult::accepted ||
                record->readiness->snapshot().tracked_content != 0 ||
                record->ingress_owner->snapshot().pending_callbacks != 0 ||
                !record->ingress_owner->snapshot().safe_to_destroy) {
                fail("conformance owner state did not reconcile before tileset destroy");
                return;
            }
            if (record->instance->begin_unload() !=
                SpatialTilesetInstanceResult::unload_started) {
                fail("real Cesium async destruction did not start");
                return;
            }
            record->unload_started = true;
        }
        phase_ = Phase::waiting_for_tileset_destruction;
    }

    void poll_tileset_destruction() {
        bool all_unloaded = true;
        for (const std::unique_ptr<TilesetRecord>& record : tilesets_) {
            if (record->unloaded) {
                continue;
            }
            const SpatialTilesetInstanceResult result =
                record->instance->pump_main_thread();
            if (result == SpatialTilesetInstanceResult::pending) {
                all_unloaded = false;
                continue;
            }
            if (result != SpatialTilesetInstanceResult::unloaded) {
                fail("real Cesium async destruction did not finish");
                return;
            }
            record->unloaded = true;
        }
        if (!all_unloaded) {
            return;
        }
        if (!finish_cycle()) {
            fail("cycle teardown failed exact-zero reconciliation");
            return;
        }
        if (cycle_ < cycle_count) {
            start_cycle();
            return;
        }
        finish_success();
    }

    [[nodiscard]] bool finish_views() {
        bool valid = true;
        for (const std::unique_ptr<ViewRecord>& record : views_) {
            valid =
                record->context->begin_shutdown() ==
                    SpatialViewContextResult::shutdown_started &&
                record->context->finish_shutdown(true) ==
                    SpatialViewContextResult::shutdown_complete &&
                valid;
            record->context.reset();
            if (record->registered) {
                valid =
                    services_->remove_view(record->owner_id) ==
                        SpatialProcessServicesResult::removed &&
                    valid;
                record->registered = false;
            }
        }
        return valid;
    }

    [[nodiscard]] bool finish_cycle() {
        SpatialBudgetCoordinator* coordinator =
            services_->budget_coordinator(rendering_device_owner_id_);
        if (coordinator == nullptr) {
            return false;
        }
        for (const std::unique_ptr<TilesetRecord>& record : tilesets_) {
            const SpatialTilesetInstanceSnapshot snapshot =
                record->instance->snapshot();
            if (snapshot.cesium_tilesets_created != 1 ||
                snapshot.cesium_tilesets_destroyed != 1 ||
                snapshot.ownership_registered ||
                snapshot.cesium_tileset_live ||
                snapshot.composite_prepare_owner_live ||
                snapshot.work.active_work != 0) {
                return false;
            }
            cumulative_tilesets_created_ +=
                snapshot.cesium_tilesets_created;
            cumulative_tilesets_destroyed_ +=
                snapshot.cesium_tilesets_destroyed;
            const GodotCompletionIngressSnapshot completion =
                record->ingress_owner->snapshot();
            cumulative_callbacks_scheduled_ +=
                completion.scheduled_callbacks;
            cumulative_callbacks_accepted_ +=
                completion.accepted_completions;
            cumulative_logical_cancellations_ +=
                completion.logical_cancellations;
            cumulative_callbacks_suppressed_ +=
                completion.suppressed_callbacks;
            cumulative_work_admitted_ +=
                record->work->snapshot().admitted_work;
            cumulative_work_completed_ +=
                record->work->snapshot().completed_work;
            record->instance.reset();
            record->ingress.unref();
            record->ingress_owner = nullptr;
        }

        if (!finish_views()) {
            return false;
        }
        const SpatialAssetAccessorRouterSnapshot route =
            accessor_router_->snapshot();
        if (route.requests != tileset_count ||
            route.project_res_requests != tileset_count ||
            route.remote_https_requests != 0 ||
            route.rejected_scheme_requests != 0 ||
            route.missing_backend_requests != 0) {
            return false;
        }
        accessor_router_.reset();

        SpatialBudgetSnapshot zero_budget = coordinator->snapshot();
        if (!all_budget_bytes_zero(zero_budget) ||
            zero_budget.registered_views != 0 ||
            zero_budget.registered_worlds != world_count) {
            return false;
        }
        for (const SpatialOwnerId world_id : world_owner_ids_) {
            if (services_->remove_world(world_id) !=
                SpatialProcessServicesResult::removed) {
                return false;
            }
        }
        if (services_->remove_rendering_device(
                rendering_device_owner_id_) !=
                SpatialProcessServicesResult::removed ||
            services_->finish_shutdown() !=
                SpatialProcessServicesResult::shutdown_complete) {
            return false;
        }
        const SpatialProcessServicesSnapshot process =
            services_->snapshot();
        if (!process.shutdown_complete ||
            process.rendering_device_domains != 0 ||
            process.world_runtimes != 0 || process.live_tilesets != 0 ||
            process.live_views != 0 ||
            process.accessor_routers_created != 1 ||
            process.tileset_instances_created != tileset_count ||
            process.view_contexts_created != view_count ||
            process.credit_owner_sets != 0 ||
            process.unique_credits != 0 ||
            spatial_raw_byte_budget_snapshot().inflight_bytes != 0) {
            return false;
        }

        processor_->wait_for_idle();
        const GodotWorkerTaskProcessorSnapshot worker =
            processor_->snapshot();
        if (worker.active_tasks != 0 ||
            worker.inline_fallback_tasks != 0 ||
            worker.late_tasks != 0 ||
            worker.schedule_failures != 0 ||
            worker.task_exceptions != 0) {
            return false;
        }
        services_.reset();
        views_.clear();
        tilesets_.clear();
        futures_.clear();
        return true;
    }

    void finish_success() {
        if (processor_->begin_shutdown()) {
            processor_->wait_for_idle();
        }
        const GodotWorkerTaskProcessorSnapshot worker =
            processor_->snapshot();
        const bool totals_valid =
            cumulative_tilesets_created_ ==
                cycle_count * tileset_count &&
            cumulative_tilesets_destroyed_ ==
                cycle_count * tileset_count &&
            cumulative_callbacks_scheduled_ ==
                cycle_count * tileset_count &&
            cumulative_callbacks_accepted_ ==
                cycle_count * world_count &&
            cumulative_logical_cancellations_ ==
                cycle_count * world_count &&
            cumulative_callbacks_suppressed_ ==
                cycle_count * world_count &&
            cumulative_work_admitted_ ==
                cycle_count * tileset_count &&
            cumulative_work_completed_ ==
                cycle_count * tileset_count &&
            worker.active_tasks == 0 &&
            spatial_raw_byte_budget_snapshot().inflight_bytes == 0;
        if (!totals_valid) {
            fail("100-cycle cumulative counters did not reconcile");
            return;
        }

        phase_ = Phase::complete;
        godot::UtilityFunctions::print(
            "[gdspatial-lifecycle-topology] JSON "
            "{\"schema\":\"gdspatial-lifecycle-topology-v1\","
            "\"cycles\":100,\"worlds_per_cycle\":2,"
            "\"tilesets_per_world\":2,\"views_per_world\":2,"
            "\"cesium_tilesets_created\":400,"
            "\"cesium_tilesets_destroyed\":400,"
            "\"callbacks_scheduled\":400,"
            "\"callbacks_accepted\":200,"
            "\"logical_cancellations\":200,"
            "\"callbacks_suppressed\":200,"
            "\"work_admitted\":400,\"work_completed\":400,"
            "\"final_active_workers\":0,\"final_pending_callbacks\":0,"
            "\"final_live_tilesets\":0,\"final_live_views\":0,"
            "\"final_tracked_bytes\":0,"
            "\"adapter\":\"test_only_renderer_neutral\","
            "\"production_registration\":false}");
        godot::UtilityFunctions::print(
            "[gdspatial-lifecycle-topology] PASS cycles=100 worlds=2 "
            "tilesets_per_world=2 views_per_world=2 workers=0 callbacks=0 "
            "tilesets=0 views=0 bytes=0 api=test_only");
        get_tree()->quit(0);
    }

    void fail(const std::string& message) {
        if (failed_) {
            return;
        }
        failed_ = true;
        failure_message_ = message;
    }

    void finish_failure() {
        if (failure_reported_) {
            return;
        }
        failure_reported_ = true;
        godot::UtilityFunctions::print(
            godot::String("[gdspatial-lifecycle-topology] FAIL ") +
            godot::String::utf8(failure_message_.c_str()));
        get_tree()->quit(1);
    }

    std::array<godot::Ref<godot::World3D>, world_count> worlds_;
    std::array<godot::SubViewport*, world_count> world_viewports_{};
    std::array<
        std::array<godot::Camera3D*, views_per_world>,
        world_count>
        cameras_{};
    std::array<
        std::array<godot::Node3D*, tilesets_per_world>,
        world_count>
        tileset_anchors_{};
    std::array<SpatialOwnerId, world_count> world_owner_ids_{};
    std::array<
        std::array<SpatialOwnerId, views_per_world>,
        world_count>
        view_owner_ids_{};
    std::shared_ptr<GodotWorkerTaskProcessor> processor_;
    std::unique_ptr<SpatialProcessServices> services_;
    std::shared_ptr<SpatialAssetAccessorRouter> accessor_router_;
    std::vector<std::unique_ptr<ViewRecord>> views_;
    std::vector<std::unique_ptr<TilesetRecord>> tilesets_;
    std::vector<CesiumAsync::Future<void>> futures_;
    SpatialOwnerId rendering_device_owner_id_ = 0;
    std::uint64_t cycle_ = 0;
    std::uint64_t frames_ = 0;
    std::uint64_t cumulative_tilesets_created_ = 0;
    std::uint64_t cumulative_tilesets_destroyed_ = 0;
    std::uint64_t cumulative_callbacks_scheduled_ = 0;
    std::uint64_t cumulative_callbacks_accepted_ = 0;
    std::uint64_t cumulative_logical_cancellations_ = 0;
    std::uint64_t cumulative_callbacks_suppressed_ = 0;
    std::uint64_t cumulative_work_admitted_ = 0;
    std::uint64_t cumulative_work_completed_ = 0;
    Phase phase_ = Phase::waiting_for_roots;
    bool failed_ = false;
    bool failure_reported_ = false;
    std::string failure_message_;
};

void initialize_lifecycle_topology_smoke(
    godot::ModuleInitializationLevel level) {
    if (level != godot::MODULE_INITIALIZATION_LEVEL_SCENE) {
        return;
    }
    godot::ClassDB::register_internal_class<
        GodotBufferCompletionIngress>();
    godot::ClassDB::register_class<GodotLifecycleTopologySmoke>();
}

void uninitialize_lifecycle_topology_smoke(
    godot::ModuleInitializationLevel) {}

} // namespace gdspatial::test

extern "C" {

GDExtensionBool GDE_EXPORT
gdspatial_lifecycle_topology_smoke_library_init(
    GDExtensionInterfaceGetProcAddress get_proc_address,
    GDExtensionClassLibraryPtr library,
    GDExtensionInitialization* initialization) {
    godot::GDExtensionBinding::InitObject init_object(
        get_proc_address,
        library,
        initialization);
    init_object.register_initializer(
        gdspatial::test::initialize_lifecycle_topology_smoke);
    init_object.register_terminator(
        gdspatial::test::uninitialize_lifecycle_topology_smoke);
    init_object.set_minimum_library_initialization_level(
        godot::MODULE_INITIALIZATION_LEVEL_SCENE);
    return init_object.init();
}

}
