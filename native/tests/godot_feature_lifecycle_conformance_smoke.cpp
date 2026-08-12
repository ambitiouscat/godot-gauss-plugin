#include <gdspatial/core/godot_buffer_completion_ingress.h>
#include <gdspatial/core/godot_worker_task_processor.h>
#include <gdspatial/core/spatial_asset_accessor_router.h>
#include <gdspatial/core/spatial_feature_prepare_adapter.h>
#include <gdspatial/core/spatial_process_services.h>
#include <gdspatial/core/spatial_tileset_instance.h>

#include <Cesium3DTilesContent/registerAllTileContentTypes.h>
#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/TileLoadResult.h>
#include <Cesium3DTilesSelection/ViewState.h>
#include <CesiumAsync/AsyncSystem.h>
#include <CesiumGeospatial/Ellipsoid.h>
#include <CesiumGltf/Model.h>

#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/godot.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <any>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gdspatial::test {
namespace {

constexpr std::string_view fixture_root =
    "res://feature_lifecycle_conformance";
constexpr std::string_view add_uri =
    "res://feature_lifecycle_conformance/positive-explicit-add.json";
constexpr std::string_view replace_uri =
    "res://feature_lifecycle_conformance/positive-explicit-replace.json";
constexpr std::string_view cancel_uri =
    "res://feature_lifecycle_conformance/cancel.json";
constexpr std::uint64_t resource_bytes = 64;

class RendererNeutralFeatureAdapter final
    : public ISpatialFeaturePrepareAdapter {
public:
    struct Resource final {
        SpatialContentOwnerTag tag;
        // Core issues the tag on the worker thread, then the exactly-once
        // main-thread claim binds it to Cesium's Tile. Keep the lease serial
        // with the resource so all pre-bind failure paths can return the
        // reservation instead of bypassing the selected-set state machine.
        std::uint64_t ticket_claim_serial = 0;
        bool ticket_claimed = false;
        bool ticket_terminal = false;
        SpatialTilesetWorkTicket work_ticket;
        std::vector<std::uint64_t> budget_tickets;
        std::string tile_id;
        godot::RID buffer;
        bool main_prepared = false;
        bool submission_queued = false;
        bool render_submission_valid = false;
        bool retirement_queued = false;
    };

    using QueueCallback =
        std::function<void(std::shared_ptr<Resource>)>;

    RendererNeutralFeatureAdapter(
        SpatialAdapterOwnerId owner_id,
        bool cancel_on_submit,
        QueueCallback queue_submission,
        QueueCallback queue_retirement)
        : owner_id_(owner_id),
          cancel_on_submit_(cancel_on_submit),
          queue_submission_(std::move(queue_submission)),
          queue_retirement_(std::move(queue_retirement)) {}

    [[nodiscard]] SpatialAdapterOwnerId adapter_owner_id()
        const noexcept override {
        return owner_id_;
    }

    [[nodiscard]] bool bind_context(
        const SpatialFeaturePrepareContext& context) override {
        std::scoped_lock lock(mutex_);
        if (context_bound_ || !context.valid() ||
            context.feature_adapter_owner_id != owner_id_) {
            return false;
        }
        ingress_.instantiate();
        if (ingress_.is_null() ||
            ingress_->configure(*context.readiness) !=
                GodotCompletionIngressResult::configured) {
            ingress_.unref();
            return false;
        }
        context_ = context;
        context_bound_ = true;
        accepting_work_ = true;
        shutting_down_ = false;
        drain_probe_queued_ = false;
        return true;
    }

    void begin_shutdown(
        SpatialGeneration tileset_generation) noexcept override {
        std::scoped_lock lock(mutex_);
        if (!context_bound_ ||
            context_.tileset_generation != tileset_generation) {
            return;
        }
        accepting_work_ = false;
        shutting_down_ = true;
        if (ingress_.is_valid()) {
            ingress_->begin_shutdown();
            ingress_->suppress_all_pending();
        }
    }

    [[nodiscard]] bool release_context() noexcept override {
        std::scoped_lock lock(mutex_);
        if (!safe_to_release_locked()) {
            return false;
        }
        context_ = {};
        context_bound_ = false;
        accepting_work_ = false;
        shutting_down_ = false;
        ingress_.unref();
        return true;
    }

    CesiumAsync::Future<
        Cesium3DTilesSelection::TileLoadResultAndRenderResources>
    prepareInLoadThread(
        const CesiumAsync::AsyncSystem& async_system,
        Cesium3DTilesSelection::TileLoadResult&& tile_load_result,
        const glm::dmat4&,
        const std::any&) override {
        load_thread_calls_.fetch_add(1, std::memory_order_relaxed);
        SpatialFeaturePrepareContext context;
        {
            std::scoped_lock lock(mutex_);
            if (!context_bound_ || !accepting_work_ ||
                !std::holds_alternative<CesiumGltf::Model>(
                    tile_load_result.contentKind)) {
                tile_load_result.state =
                    Cesium3DTilesSelection::TileLoadResultState::Failed;
                return resolved_failure(
                    async_system,
                    std::move(tile_load_result));
            }
            context = context_;
        }

        const SpatialContentRegistration ticket =
            context.selected_set_adapter->reserve_content_ticket(
                context.tileset_generation);
        if (ticket.result != SpatialCesiumAdapterResult::accepted ||
            !ticket.tag.valid() || ticket.claim_serial == 0) {
            tile_load_result.state =
                Cesium3DTilesSelection::TileLoadResultState::Failed;
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        std::shared_ptr<Resource> resource;
        try {
            resource = std::make_shared<Resource>();
        } catch (...) {
            (void)context.selected_set_adapter->release_reserved_content(
                ticket.tag,
                ticket.claim_serial);
            tile_load_result.state =
                Cesium3DTilesSelection::TileLoadResultState::Failed;
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        resource->tag = ticket.tag;
        resource->ticket_claim_serial = ticket.claim_serial;

        if (context.readiness->admit_content(resource->tag) !=
            SpatialReadinessResult::accepted) {
            release_unclaimed_ticket(context, *resource);
            tile_load_result.state =
                Cesium3DTilesSelection::TileLoadResultState::Failed;
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        if (!reserve_and_commit_all(context, *resource)) {
            (void)context.readiness->deny_content_by_budget(resource->tag);
            release_budget_immediately(context, *resource);
            release_unclaimed_ticket(context, *resource);
            tile_load_result.state =
                Cesium3DTilesSelection::TileLoadResultState::Failed;
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        const SpatialTilesetWorkTransition admitted =
            context.work_ledger->admit_worker(resource->tag);
        if (admitted.result != SpatialTilesetWorkResult::admitted) {
            (void)context.readiness->fail_content(resource->tag);
            release_budget_immediately(context, *resource);
            release_unclaimed_ticket(context, *resource);
            tile_load_result.state =
                Cesium3DTilesSelection::TileLoadResultState::Failed;
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        resource->work_ticket = admitted.ticket;
        if (context.readiness->mark_decoded(resource->tag) !=
            SpatialReadinessResult::accepted) {
            cancel_and_complete_work(context, *resource);
            (void)context.readiness->fail_content(resource->tag);
            release_budget_immediately(context, *resource);
            release_unclaimed_ticket(context, *resource);
            tile_load_result.state =
                Cesium3DTilesSelection::TileLoadResultState::Failed;
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        Handle* handle = nullptr;
        try {
            handle = new Handle{resource};
        } catch (...) {
            cancel_and_complete_work(context, *resource);
            (void)context.readiness->fail_content(resource->tag);
            release_budget_immediately(context, *resource);
            release_unclaimed_ticket(context, *resource);
            tile_load_result.state =
                Cesium3DTilesSelection::TileLoadResultState::Failed;
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        bool resource_tracked = false;
        {
            std::scoped_lock lock(mutex_);
            if (context_bound_ && accepting_work_ &&
                context_.tileset_generation == context.tileset_generation) {
                try {
                    resources_.push_back(resource);
                    resource_tracked = true;
                } catch (...) {
                    // Release after the adapter lock is no longer held.
                }
            }
        }
        if (!resource_tracked) {
            delete handle;
            cancel_and_complete_work(context, *resource);
            (void)context.readiness->cancel_content(resource->tag);
            release_budget_immediately(context, *resource);
            release_unclaimed_ticket(context, *resource);
            tile_load_result.state =
                Cesium3DTilesSelection::TileLoadResultState::Failed;
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        return async_system.createResolvedFuture(
            Cesium3DTilesSelection::TileLoadResultAndRenderResources{
                .result = std::move(tile_load_result),
                .pRenderResources = handle,
            });
    }

    void* prepareInMainThread(
        Cesium3DTilesSelection::Tile& tile,
        void* load_thread_result) override {
        main_thread_calls_.fetch_add(1, std::memory_order_relaxed);
        std::unique_ptr<Handle> load(
            static_cast<Handle*>(load_thread_result));
        if (!load || !load->resource) {
            return nullptr;
        }
        const std::shared_ptr<Resource> resource = load->resource;
        SpatialFeaturePrepareContext context;
        bool context_bound = false;
        {
            std::scoped_lock lock(mutex_);
            context = context_;
            context_bound = context_bound_;
        }
        if (!context_bound) {
            return fail_main_resource(resource, context, tile);
        }

        const SpatialTilesetWorkTransition main =
            context.work_ledger->advance(
                resource->work_ticket,
                WorkLane::main);
        if (main.result != SpatialTilesetWorkResult::advanced) {
            return fail_main_resource(resource, context, tile);
        }
        resource->work_ticket = main.ticket;
        const SpatialContentRegistration bound =
            context.selected_set_adapter->claim_reserved_content(
                tile,
                resource->tag,
                resource->ticket_claim_serial);
        // already_registered confirms an existing Core binding but does not
        // transfer another ownership lease to this callback. Only accepted
        // authorizes its retirement on a later local failure/free.
        resource->ticket_claimed =
            bound.result == SpatialCesiumAdapterResult::accepted;
        if (bound.result == SpatialCesiumAdapterResult::already_registered) {
            return fail_main_resource(resource, context, tile, true);
        }
        if (bound.result != SpatialCesiumAdapterResult::accepted ||
            context.readiness->mark_main_prepared(resource->tag) !=
                SpatialReadinessResult::accepted) {
            return fail_main_resource(resource, context, tile);
        }
        const SpatialTilesetWorkTransition render =
            context.work_ledger->advance(
                main.ticket,
                WorkLane::render);
        if (render.result != SpatialTilesetWorkResult::advanced) {
            return fail_main_resource(resource, context, tile);
        }
        resource->work_ticket = render.ticket;
        if (const auto* id =
                std::get_if<std::string>(&tile.getTileID())) {
            resource->tile_id = *id;
        }
        resource->main_prepared = true;
        try {
            return new Handle{resource};
        } catch (...) {
            return fail_main_resource(resource, context, tile);
        }
    }

    void free(
        Cesium3DTilesSelection::Tile& tile,
        void* load_thread_result,
        void* main_thread_result) noexcept override {
        free_calls_.fetch_add(1, std::memory_order_relaxed);
        std::unique_ptr<Handle> load(
            static_cast<Handle*>(load_thread_result));
        std::unique_ptr<Handle> main(
            static_cast<Handle*>(main_thread_result));
        const std::shared_ptr<Resource> resource =
            main && main->resource
            ? main->resource
            : load ? load->resource : nullptr;
        if (!resource) {
            return;
        }

        SpatialFeaturePrepareContext context;
        bool context_bound = false;
        {
            std::scoped_lock lock(mutex_);
            if (resource->retirement_queued) {
                return;
            }
            context = context_;
            context_bound = context_bound_;
            if (context_bound) {
                resource->retirement_queued = true;
                ++pending_render_retirements_;
            }
        }
        if (!context_bound) {
            release_unclaimed_ticket(context, *resource);
            return;
        }
        if (resource->ticket_claimed) {
            retire_claimed_ticket(context, tile, *resource);
        } else {
            release_unclaimed_ticket(context, *resource);
        }
        for (const std::uint64_t ticket : resource->budget_tickets) {
            (void)context.budget_coordinator->begin_retire(ticket);
        }
        queue_retirement_(resource);
    }

    [[nodiscard]] SpatialFeaturePrepareSnapshot snapshot()
        const noexcept override {
        std::scoped_lock lock(mutex_);
        return {
            owner_id_,
            context_bound_,
            accepting_work_,
            safe_to_release_locked(),
            load_thread_calls_.load(std::memory_order_relaxed),
            main_thread_calls_.load(std::memory_order_relaxed),
            free_calls_.load(std::memory_order_relaxed),
            static_cast<std::uint64_t>(resources_.size()),
            pending_render_retirements_,
        };
    }

    [[nodiscard]] bool queue_submission_for(
        std::string_view tile_suffix) {
        std::shared_ptr<Resource> selected;
        {
            std::scoped_lock lock(mutex_);
            const auto found = std::find_if(
                resources_.begin(),
                resources_.end(),
                [tile_suffix](const std::shared_ptr<Resource>& resource) {
                    return resource->main_prepared &&
                           !resource->submission_queued &&
                           resource->tile_id.ends_with(tile_suffix);
                });
            if (found == resources_.end()) {
                return false;
            }
            selected = *found;
            selected->submission_queued = true;
        }
        queue_submission_(std::move(selected));
        return true;
    }

    [[nodiscard]] bool render_submit(
        const std::shared_ptr<Resource>& resource,
        godot::RenderingDevice& device) {
        SpatialFeaturePrepareContext context;
        godot::Ref<GodotBufferCompletionIngress> ingress;
        {
            std::scoped_lock lock(mutex_);
            if (!context_bound_ || !resource ||
                !resource->main_prepared) {
                return false;
            }
            context = context_;
            ingress = ingress_;
        }

        godot::PackedByteArray bytes;
        bytes.resize(static_cast<std::int64_t>(resource_bytes));
        for (std::int64_t index = 0; index < bytes.size(); ++index) {
            bytes.ptrw()[index] = static_cast<std::uint8_t>(
                (resource->tag.content_id +
                 static_cast<std::uint64_t>(index)) &
                0xffU);
        }
        resource->buffer =
            device.storage_buffer_create(resource_bytes, bytes);
        const SpatialTilesetWorkTransition resident =
            context.work_ledger->advance(
                resource->work_ticket,
                WorkLane::rendering_device_resource);
        bool valid =
            resource->buffer.is_valid() &&
            resident.result == SpatialTilesetWorkResult::advanced &&
            context.readiness->mark_upload_submitted(resource->tag) ==
                SpatialReadinessResult::accepted;
        if (valid) {
            resource->work_ticket = resident.ticket;
            valid = ingress->submit_buffer_completion(
                        device,
                        resource->buffer,
                        resource->tag,
                        0,
                        static_cast<std::uint32_t>(resource_bytes)) ==
                GodotCompletionIngressResult::scheduled;
        }
        if (valid && cancel_on_submit_) {
            valid =
                ingress->cancel_content(resource->tag) ==
                    GodotCompletionIngressResult::cancelled &&
                context.work_ledger->cancel_content(resource->tag) ==
                    SpatialTilesetWorkResult::cancelled;
        }
        resource->render_submission_valid = valid;
        return valid;
    }

    [[nodiscard]] bool render_retire(
        const std::shared_ptr<Resource>& resource,
        godot::RenderingDevice& device) {
        SpatialFeaturePrepareContext context;
        {
            std::scoped_lock lock(mutex_);
            if (!context_bound_ || !resource) {
                return false;
            }
            context = context_;
        }
        if (resource->buffer.is_valid()) {
            device.free_rid(resource->buffer);
            resource->buffer = godot::RID();
        }
        const SpatialTilesetWorkResult completed =
            context.work_ledger->complete(resource->work_ticket);
        bool valid =
            completed == SpatialTilesetWorkResult::completed ||
            completed == SpatialTilesetWorkResult::cancelled;
        for (const std::uint64_t ticket : resource->budget_tickets) {
            valid =
                context.budget_coordinator->finish_retire(ticket) ==
                    SpatialBudgetResult::released &&
                valid;
        }
        {
            std::scoped_lock lock(mutex_);
            resources_.erase(
                std::remove(resources_.begin(), resources_.end(), resource),
                resources_.end());
            if (pending_render_retirements_ != 0) {
                --pending_render_retirements_;
            } else {
                valid = false;
            }
        }
        return valid;
    }

    [[nodiscard]] bool request_drain_probe() {
        std::scoped_lock lock(mutex_);
        if (!context_bound_ || !shutting_down_ ||
            !resources_.empty() ||
            pending_render_retirements_ != 0 ||
            drain_probe_queued_ ||
            ingress_.is_null() ||
            ingress_->snapshot().pending_callbacks != 0 ||
            ingress_->snapshot().safe_to_destroy) {
            return false;
        }
        drain_probe_queued_ = true;
        return true;
    }

    [[nodiscard]] bool confirm_render_drain() {
        godot::Ref<GodotBufferCompletionIngress> ingress;
        {
            std::scoped_lock lock(mutex_);
            ingress = ingress_;
        }
        const bool valid =
            ingress.is_valid() &&
            ingress->confirm_render_thread_drain() ==
                GodotCompletionIngressResult::drained;
        {
            std::scoped_lock lock(mutex_);
            drain_probe_queued_ = false;
        }
        return valid;
    }

    [[nodiscard]] GodotCompletionIngressSnapshot completion_snapshot()
        const {
        std::scoped_lock lock(mutex_);
        return ingress_.is_valid()
            ? ingress_->snapshot()
            : GodotCompletionIngressSnapshot{};
    }

    [[nodiscard]] std::string tile_ids() const {
        std::scoped_lock lock(mutex_);
        std::string result;
        for (const std::shared_ptr<Resource>& resource : resources_) {
            if (!result.empty()) {
                result.push_back(',');
            }
            result += resource->tile_id.empty()
                ? "<worker-only>"
                : resource->tile_id;
        }
        return result;
    }

private:
    struct Handle final {
        std::shared_ptr<Resource> resource;
    };

    [[nodiscard]] CesiumAsync::Future<
        Cesium3DTilesSelection::TileLoadResultAndRenderResources>
    resolved_failure(
        const CesiumAsync::AsyncSystem& async_system,
        Cesium3DTilesSelection::TileLoadResult&& result) {
        return async_system.createResolvedFuture(
            Cesium3DTilesSelection::TileLoadResultAndRenderResources{
                .result = std::move(result),
                .pRenderResources = nullptr,
            });
    }

    static void release_unclaimed_ticket(
        const SpatialFeaturePrepareContext& context,
        Resource& resource) noexcept {
        if (resource.ticket_claimed || resource.ticket_terminal ||
            resource.ticket_claim_serial == 0 || !resource.tag.valid() ||
            context.selected_set_adapter == nullptr) {
            return;
        }
        const SpatialCesiumAdapterResult result =
            context.selected_set_adapter->release_reserved_content(
                resource.tag,
                resource.ticket_claim_serial);
        resource.ticket_terminal =
            result == SpatialCesiumAdapterResult::retired ||
            result == SpatialCesiumAdapterResult::already_registered;
    }

    static void cancel_and_complete_work(
        const SpatialFeaturePrepareContext& context,
        Resource& resource) noexcept {
        if (!resource.work_ticket.valid() ||
            context.work_ledger == nullptr) {
            return;
        }
        (void)context.work_ledger->cancel_content(resource.tag);
        const SpatialTilesetWorkResult result =
            context.work_ledger->complete(resource.work_ticket);
        if (result == SpatialTilesetWorkResult::completed ||
            result == SpatialTilesetWorkResult::cancelled ||
            result == SpatialTilesetWorkResult::not_found) {
            resource.work_ticket = {};
        }
    }

    static void complete_owned_work(
        const SpatialFeaturePrepareContext& context,
        Resource& resource) noexcept {
        if (!resource.work_ticket.valid() ||
            context.work_ledger == nullptr) {
            return;
        }
        const SpatialTilesetWorkResult result =
            context.work_ledger->complete(resource.work_ticket);
        if (result == SpatialTilesetWorkResult::completed ||
            result == SpatialTilesetWorkResult::cancelled ||
            result == SpatialTilesetWorkResult::not_found) {
            resource.work_ticket = {};
        }
    }

    void* fail_main_resource(
        const std::shared_ptr<Resource>& resource,
        const SpatialFeaturePrepareContext& context,
        Cesium3DTilesSelection::Tile& tile,
        bool preserve_existing_content = false) noexcept {
        if (!resource) {
            return nullptr;
        }
        if (preserve_existing_content) {
            complete_owned_work(context, *resource);
        } else {
            if (resource->ticket_claimed) {
                retire_claimed_ticket(context, tile, *resource);
            } else {
                release_unclaimed_ticket(context, *resource);
            }
            if (context.valid()) {
                (void)context.readiness->fail_content(resource->tag);
                cancel_and_complete_work(context, *resource);
            }
        }
        if (context.valid()) {
            release_budget_immediately(context, *resource);
        }
        remove_resource(resource);
        return nullptr;
    }

    void remove_resource(
        const std::shared_ptr<Resource>& resource) noexcept {
        std::scoped_lock lock(mutex_);
        resources_.erase(
            std::remove(resources_.begin(), resources_.end(), resource),
            resources_.end());
    }

    static void retire_claimed_ticket(
        const SpatialFeaturePrepareContext& context,
        Cesium3DTilesSelection::Tile& tile,
        Resource& resource) noexcept {
        if (!resource.ticket_claimed || resource.ticket_terminal ||
            context.selected_set_adapter == nullptr) {
            return;
        }
        resource.ticket_terminal =
            context.selected_set_adapter->retire_content(
                tile,
                resource.tag,
                resource.ticket_claim_serial) ==
            SpatialCesiumAdapterResult::retired;
    }

    [[nodiscard]] bool reserve_and_commit(
        const SpatialFeaturePrepareContext& context,
        Resource& resource,
        SpatialBudgetCategory category,
        std::uint64_t bytes,
        std::string_view accounting_identity = {}) {
        const SpatialBudgetTicket ticket =
            context.budget_coordinator->reserve({
                category,
                context.world_owner_id,
                bytes,
                SpatialBudgetFailureMode::fail_root,
                accounting_identity,
            });
        if (ticket.result != SpatialBudgetResult::accepted ||
            ticket.ticket_id == 0 ||
            context.budget_coordinator->commit(ticket.ticket_id) !=
                SpatialBudgetResult::committed) {
            return false;
        }
        resource.budget_tickets.push_back(ticket.ticket_id);
        return true;
    }

    [[nodiscard]] bool reserve_and_commit_all(
        const SpatialFeaturePrepareContext& context,
        Resource& resource) {
        const std::string physical_identity =
            "renderer-neutral-conformance-" +
            std::to_string(context.tileset_owner_id) + "-" +
            std::to_string(resource.tag.content_id);
        return reserve_and_commit(
                   context,
                   resource,
                   SpatialBudgetCategory::decoded_cpu,
                   resource_bytes) &&
               reserve_and_commit(
                   context,
                   resource,
                   SpatialBudgetCategory::transition,
                   resource_bytes) &&
               reserve_and_commit(
                   context,
                   resource,
                   SpatialBudgetCategory::staging_upload,
                   resource_bytes) &&
               reserve_and_commit(
                   context,
                   resource,
                   SpatialBudgetCategory::physical_gpu,
                   resource_bytes,
                   physical_identity);
    }

    void release_budget_immediately(
        const SpatialFeaturePrepareContext& context,
        Resource& resource) {
        for (const std::uint64_t ticket : resource.budget_tickets) {
            if (context.budget_coordinator->begin_retire(ticket) ==
                SpatialBudgetResult::retirement_started) {
                (void)context.budget_coordinator->finish_retire(ticket);
            }
        }
        resource.budget_tickets.clear();
    }

    [[nodiscard]] bool safe_to_release_locked() const {
        if (!context_bound_) {
            return true;
        }
        return shutting_down_ && resources_.empty() &&
               pending_render_retirements_ == 0 &&
               ingress_.is_valid() &&
               ingress_->snapshot().safe_to_destroy;
    }

    const SpatialAdapterOwnerId owner_id_ = 0;
    const bool cancel_on_submit_ = false;
    QueueCallback queue_submission_;
    QueueCallback queue_retirement_;
    mutable std::mutex mutex_;
    SpatialFeaturePrepareContext context_;
    godot::Ref<GodotBufferCompletionIngress> ingress_;
    std::vector<std::shared_ptr<Resource>> resources_;
    std::atomic<std::uint64_t> load_thread_calls_{0};
    std::atomic<std::uint64_t> main_thread_calls_{0};
    std::atomic<std::uint64_t> free_calls_{0};
    std::uint64_t pending_render_retirements_ = 0;
    bool context_bound_ = false;
    bool accepting_work_ = false;
    bool shutting_down_ = false;
    bool drain_probe_queued_ = false;
};

class GodotFeatureLifecycleConformanceSmoke final : public godot::Node {
    GDCLASS(GodotFeatureLifecycleConformanceSmoke, godot::Node)

public:
    void _ready() {
        set_process(true);
        if (!initialize()) {
            fail("initialization failed");
        }
    }

    void _process(double) {
        if (failed_) {
            return;
        }
        if (++ticks_ > 20000) {
            fail("conformance smoke timed out");
            return;
        }
        switch (phase_) {
        case Phase::roots:
            poll_roots();
            break;
        case Phase::replace_parent_completion:
            poll_replace_parent();
            break;
        case Phase::replace_first_child_completion:
            poll_replace_first_child();
            break;
        case Phase::replace_second_child_completion:
            poll_replace_second_child();
            break;
        case Phase::add_parent_completion:
            poll_add_parent();
            break;
        case Phase::add_child_completion:
            poll_add_child();
            break;
        case Phase::cancel_completion:
            poll_cancel();
            break;
        case Phase::unload:
            poll_unload();
            break;
        case Phase::complete:
            break;
        }
    }

protected:
    static void _bind_methods() {}

private:
    enum class Phase : std::uint8_t {
        roots,
        replace_parent_completion,
        replace_first_child_completion,
        replace_second_child_completion,
        add_parent_completion,
        add_child_completion,
        cancel_completion,
        unload,
        complete,
    };

    enum class RenderOperationKind : std::uint8_t {
        submit,
        retire,
        confirm_drain,
    };

    struct Record final {
        SpatialTilesetOwnerId tileset_id = 0;
        SpatialAdapterOwnerId composite_id = 0;
        std::shared_ptr<RendererNeutralFeatureAdapter> adapter;
        std::unique_ptr<SpatialTilesetInstance> instance;
        bool root_ready = false;
        bool unloaded = false;
    };

    struct RenderOperation final {
        RenderOperationKind kind = RenderOperationKind::submit;
        std::shared_ptr<RendererNeutralFeatureAdapter> adapter;
        std::shared_ptr<RendererNeutralFeatureAdapter::Resource> resource;
    };

    [[nodiscard]] static SpatialBudgetConfig budget_config() {
        return {
            16 * 1024 * 1024,
            16 * 1024 * 1024,
            16 * 1024 * 1024,
            16 * 1024 * 1024,
            1024 * 1024,
            32 * 1024 * 1024,
            16,
        };
    }

    [[nodiscard]] static Cesium3DTilesSelection::ViewState view(
        double distance) {
        constexpr double pi = 3.14159265358979323846;
        return Cesium3DTilesSelection::ViewState(
            glm::dvec3(0.0, 0.0, distance),
            glm::dvec3(0.0, 0.0, -1.0),
            glm::dvec3(0.0, 1.0, 0.0),
            glm::dvec2(1280.0, 720.0),
            pi / 3.0,
            pi / 3.0,
            CesiumGeospatial::Ellipsoid::UNIT_SPHERE);
    }

    [[nodiscard]] bool initialize() {
        Cesium3DTilesContent::registerAllTileContentTypes();
        godot::RenderingServer* server =
            godot::RenderingServer::get_singleton();
        godot::RenderingDevice* device =
            server == nullptr ? nullptr : server->get_rendering_device();
        if (device == nullptr) {
            return false;
        }
        device_owner_id_ = device->get_instance_id();
        world_.instantiate();
        if (device_owner_id_ == 0 || world_.is_null()) {
            return false;
        }
        world_owner_id_ = world_->get_instance_id();
        processor_ = std::make_shared<GodotWorkerTaskProcessor>();
        services_ =
            std::make_unique<SpatialProcessServices>(processor_);
        if (!services_->valid() ||
            services_->register_rendering_device(
                device_owner_id_,
                budget_config()) !=
                SpatialProcessServicesResult::registered ||
            services_->register_world(
                world_owner_id_,
                device_owner_id_) !=
                SpatialProcessServicesResult::registered) {
            return false;
        }

        SpatialAccessorRouteConfig route;
        route.enable_project_res = true;
        route.declared_project_root_uri = std::string(fixture_root);
        accessor_ = services_->make_asset_accessor(route);
        if (!accessor_) {
            return false;
        }

        if (!create_record(add_, 101, 1101, 2101, false) ||
            !create_record(replace_, 102, 1102, 2102, false) ||
            !create_record(cancel_, 103, 1103, 2103, true)) {
            return false;
        }
        return add_.instance->request_load(add_uri) ==
                   SpatialTilesetInstanceResult::accepted &&
               replace_.instance->request_load(replace_uri) ==
                   SpatialTilesetInstanceResult::accepted &&
               cancel_.instance->request_load(cancel_uri) ==
                   SpatialTilesetInstanceResult::accepted;
    }

    [[nodiscard]] bool create_record(
        Record& record,
        SpatialTilesetOwnerId tileset_id,
        SpatialAdapterOwnerId composite_id,
        SpatialAdapterOwnerId feature_id,
        bool cancel_on_submit) {
        record.tileset_id = tileset_id;
        record.composite_id = composite_id;
        record.adapter =
            std::make_shared<RendererNeutralFeatureAdapter>(
                feature_id,
                cancel_on_submit,
                [this, feature_id](
                    std::shared_ptr<
                        RendererNeutralFeatureAdapter::Resource>
                        resource) {
                    queue_render_operation(
                        RenderOperationKind::submit,
                        adapter_for(feature_id),
                        std::move(resource));
                },
                [this, feature_id](
                    std::shared_ptr<
                        RendererNeutralFeatureAdapter::Resource>
                        resource) {
                    queue_render_operation(
                        RenderOperationKind::retire,
                        adapter_for(feature_id),
                        std::move(resource));
                });
        record.instance = services_->make_tileset_instance(
            world_owner_id_,
            tileset_id,
            composite_id,
            accessor_,
            record.adapter);
        return record.instance != nullptr;
    }

    [[nodiscard]] std::shared_ptr<RendererNeutralFeatureAdapter>
    adapter_for(SpatialAdapterOwnerId owner_id) const {
        for (const Record* record : {&add_, &replace_, &cancel_}) {
            if (record->adapter &&
                record->adapter->adapter_owner_id() == owner_id) {
                return record->adapter;
            }
        }
        return {};
    }

    void poll_roots() {
        bool ready = true;
        for (Record* record : {&add_, &replace_, &cancel_}) {
            if (record->root_ready) {
                continue;
            }
            const SpatialTilesetInstanceResult result =
                record->instance->pump_main_thread();
            if (result == SpatialTilesetInstanceResult::pending) {
                ready = false;
                continue;
            }
            if (result != SpatialTilesetInstanceResult::root_ready) {
                fail("a root tileset failed");
                return;
            }
            record->root_ready = true;
        }
        if (!ready) {
            return;
        }

        if (replace_.instance->update_view_offline(view(20000.0)) !=
                SpatialCesiumAdapterResult::accepted ||
            !replace_.adapter->queue_submission_for("parent.glb")) {
            fail("REPLACE parent selection or submission failed");
            return;
        }
        phase_ = Phase::replace_parent_completion;
    }

    void poll_replace_parent() {
        if (replace_.adapter->completion_snapshot().accepted_completions < 1) {
            return;
        }
        if (!replace_parent_committed_) {
            const SpatialReadinessResult commit =
                replace_.instance->commit_readiness_at_frame_boundary();
            const SpatialReadinessSnapshot readiness =
                replace_.instance->snapshot().readiness;
            if (commit != SpatialReadinessResult::committed ||
                readiness.displayable_content != 1) {
                fail("REPLACE parent did not publish");
                return;
            }
            replace_parent_committed_ = true;
        }
        const SpatialCesiumAdapterResult update =
            replace_.instance->update_view_offline(view(50.0));
        const SpatialTilesetInstanceSnapshot instance =
            replace_.instance->snapshot();
        if (update == SpatialCesiumAdapterResult::invalid_view_update &&
            instance.last_view_fading_content != 0) {
            return;
        }
        const bool queued =
            update == SpatialCesiumAdapterResult::accepted &&
            replace_.adapter->queue_submission_for("left.glb");
        if (update != SpatialCesiumAdapterResult::accepted ||
            !queued) {
            fail(
                "REPLACE child state update=" +
                std::to_string(static_cast<int>(update)) +
                " queued=" + (queued ? "1" : "0") +
                " frame=" +
                std::to_string(instance.last_view_frame) +
                " selected=" +
                std::to_string(instance.last_view_selected_content) +
                " fading=" +
                std::to_string(instance.last_view_fading_content) +
                " exceptions=" +
                std::to_string(instance.view_update_exceptions));
            return;
        }
        phase_ = Phase::replace_first_child_completion;
    }

    void poll_replace_first_child() {
        if (replace_.adapter->completion_snapshot().accepted_completions < 2) {
            return;
        }
        const SpatialReadinessResult commit =
            replace_.instance->commit_readiness_at_frame_boundary();
        const SpatialReadinessSnapshot readiness =
            replace_.instance->snapshot().readiness;
        if (commit != SpatialReadinessResult::incomplete ||
            !readiness.ancestor_displayable ||
            readiness.displayable_content != 0 ||
            !replace_.adapter->queue_submission_for("right.glb")) {
            fail("partial REPLACE did not retain its ancestor");
            return;
        }
        phase_ = Phase::replace_second_child_completion;
    }

    void poll_replace_second_child() {
        if (replace_.adapter->completion_snapshot().accepted_completions < 3) {
            return;
        }
        const SpatialReadinessResult commit =
            replace_.instance->commit_readiness_at_frame_boundary();
        const SpatialReadinessSnapshot readiness =
            replace_.instance->snapshot().readiness;
        const SpatialCesiumAdapterResult add_update =
            add_.instance->update_view_offline(view(50.0));
        const SpatialTilesetInstanceSnapshot add_snapshot =
            add_.instance->snapshot();
        const bool add_queued =
            add_update == SpatialCesiumAdapterResult::accepted &&
            add_.adapter->queue_submission_for("parent.b3dm");
        if (commit != SpatialReadinessResult::committed ||
            readiness.ancestor_displayable ||
            readiness.displayable_content != 2 ||
            add_update != SpatialCesiumAdapterResult::accepted ||
            !add_queued) {
            fail(
                "REPLACE/ADD state commit=" +
                std::to_string(static_cast<int>(commit)) +
                " replace_ancestor=" +
                (readiness.ancestor_displayable ? "1" : "0") +
                " replace_displayable=" +
                std::to_string(readiness.displayable_content) +
                " add_update=" +
                std::to_string(static_cast<int>(add_update)) +
                " add_selected=" +
                std::to_string(
                    add_snapshot.last_view_selected_content) +
                " add_registered=" +
                std::to_string(
                    add_snapshot.selection.registered_content) +
                " add_resources=" +
                std::to_string(
                    add_snapshot.feature_prepare.live_renderer_resources) +
                " add_fading=" +
                std::to_string(
                    add_snapshot.last_view_fading_content) +
                " add_queued=" + (add_queued ? "1" : "0") +
                " resource_ids=" + add_.adapter->tile_ids());
            return;
        }
        phase_ = Phase::add_parent_completion;
    }

    void poll_add_parent() {
        if (add_.adapter->completion_snapshot().accepted_completions < 1) {
            return;
        }
        const SpatialReadinessResult commit =
            add_.instance->commit_readiness_at_frame_boundary();
        const SpatialReadinessSnapshot readiness =
            add_.instance->snapshot().readiness;
        if (commit != SpatialReadinessResult::committed ||
            readiness.displayable_content != 1 ||
            !add_.adapter->queue_submission_for("detail.glb")) {
            fail("ADD parent did not publish independently");
            return;
        }
        phase_ = Phase::add_child_completion;
    }

    void poll_add_child() {
        if (add_.adapter->completion_snapshot().accepted_completions < 2) {
            return;
        }
        const SpatialReadinessResult commit =
            add_.instance->commit_readiness_at_frame_boundary();
        const SpatialReadinessSnapshot readiness =
            add_.instance->snapshot().readiness;
        if (commit != SpatialReadinessResult::committed ||
            readiness.displayable_content != 2 ||
            cancel_.instance->update_view_offline(view(500.0)) !=
                SpatialCesiumAdapterResult::accepted ||
            !cancel_.adapter->queue_submission_for("cancel.glb")) {
            fail("ADD child publication or cancellation selection failed");
            return;
        }
        phase_ = Phase::cancel_completion;
    }

    void poll_cancel() {
        const GodotCompletionIngressSnapshot completion =
            cancel_.adapter->completion_snapshot();
        if (completion.pending_callbacks != 0 ||
            completion.scheduled_callbacks == 0) {
            return;
        }
        accepted_completions_ =
            add_.adapter->completion_snapshot().accepted_completions +
            replace_.adapter->completion_snapshot().accepted_completions +
            completion.accepted_completions;
        logical_cancellations_ =
            add_.adapter->completion_snapshot().logical_cancellations +
            replace_.adapter->completion_snapshot().logical_cancellations +
            completion.logical_cancellations;
        suppressed_callbacks_ =
            add_.adapter->completion_snapshot().suppressed_callbacks +
            replace_.adapter->completion_snapshot().suppressed_callbacks +
            completion.suppressed_callbacks;
        if (accepted_completions_ != 5 ||
            logical_cancellations_ != 1 ||
            suppressed_callbacks_ != 1 ||
            completion.accepted_completions != 0 ||
            services_->begin_shutdown() !=
                SpatialProcessServicesResult::shutdown_started) {
            fail("matching logical cancellation did not suppress publication");
            return;
        }
        for (Record* record : {&add_, &replace_, &cancel_}) {
            if (record->instance->begin_unload() !=
                SpatialTilesetInstanceResult::unload_started) {
                fail("unload did not start");
                return;
            }
        }
        phase_ = Phase::unload;
    }

    void poll_unload() {
        for (Record* record : {&add_, &replace_, &cancel_}) {
            if (record->adapter->request_drain_probe()) {
                queue_render_operation(
                    RenderOperationKind::confirm_drain,
                    record->adapter,
                    {});
            }
        }
        bool unloaded = true;
        for (Record* record : {&add_, &replace_, &cancel_}) {
            if (record->unloaded) {
                continue;
            }
            const SpatialTilesetInstanceResult result =
                record->instance->pump_main_thread();
            if (result == SpatialTilesetInstanceResult::pending) {
                unloaded = false;
                continue;
            }
            if (result != SpatialTilesetInstanceResult::unloaded) {
                fail("unified composite/feature teardown failed");
                return;
            }
            record->unloaded = true;
        }
        if (!unloaded) {
            return;
        }
        finish_success();
    }

    void queue_render_operation(
        RenderOperationKind kind,
        std::shared_ptr<RendererNeutralFeatureAdapter> adapter,
        std::shared_ptr<RendererNeutralFeatureAdapter::Resource> resource) {
        if (!adapter) {
            fail("render operation lost its adapter owner");
            return;
        }
        std::int64_t index = 0;
        {
            std::scoped_lock lock(render_mutex_);
            index = static_cast<std::int64_t>(render_operations_.size());
            render_operations_.push_back(
                RenderOperation{kind, std::move(adapter), std::move(resource)});
        }
        godot::RenderingServer* server =
            godot::RenderingServer::get_singleton();
        if (server == nullptr) {
            fail("RenderingServer is unavailable");
            return;
        }
        server->call_on_render_thread(
            callable_mp(
                this,
                &GodotFeatureLifecycleConformanceSmoke::
                    run_render_operation)
                .bind(index));
    }

    void run_render_operation(std::int64_t index) {
        RenderOperation operation;
        {
            std::scoped_lock lock(render_mutex_);
            if (index < 0 ||
                static_cast<std::size_t>(index) >=
                    render_operations_.size()) {
                render_failure_.store(true, std::memory_order_release);
                return;
            }
            operation =
                render_operations_[static_cast<std::size_t>(index)];
        }
        godot::RenderingServer* server =
            godot::RenderingServer::get_singleton();
        godot::RenderingDevice* device =
            server == nullptr ? nullptr : server->get_rendering_device();
        bool valid =
            server != nullptr && device != nullptr &&
            server->is_on_render_thread();
        if (valid) {
            switch (operation.kind) {
            case RenderOperationKind::submit:
                valid = operation.adapter->render_submit(
                    operation.resource,
                    *device);
                break;
            case RenderOperationKind::retire:
                valid = operation.adapter->render_retire(
                    operation.resource,
                    *device);
                break;
            case RenderOperationKind::confirm_drain:
                valid = operation.adapter->confirm_render_drain();
                break;
            }
        }
        if (!valid) {
            render_failure_.store(true, std::memory_order_release);
        }
    }

    void finish_success() {
        if (render_failure_.load(std::memory_order_acquire)) {
            fail("a render-thread operation failed");
            return;
        }
        SpatialBudgetCoordinator* coordinator =
            services_->budget_coordinator(device_owner_id_);
        if (coordinator == nullptr) {
            fail("budget coordinator disappeared");
            return;
        }
        const SpatialBudgetSnapshot budget = coordinator->snapshot();
        const bool budget_zero =
            budget.physical_gpu.reserved == 0 &&
            budget.physical_gpu.committed == 0 &&
            budget.physical_gpu.pending_retirement == 0 &&
            budget.staging.reserved == 0 &&
            budget.staging.committed == 0 &&
            budget.staging.pending_retirement == 0 &&
            budget.world_decoded_reserved == 0 &&
            budget.world_decoded_committed == 0 &&
            budget.world_decoded_pending_retirement == 0 &&
            budget.world_transition_reserved == 0 &&
            budget.world_transition_committed == 0 &&
            budget.world_transition_pending_retirement == 0 &&
            budget.active_tickets == 0 &&
            budget.active_loads == 0;
        if (!budget_zero) {
            fail("feature budget tickets did not reconcile to zero");
            return;
        }
        std::uint64_t final_active_work = 0;
        std::uint64_t final_pending_callbacks = 0;
        std::uint64_t final_live_resources = 0;
        std::uint64_t final_pending_render_retirements = 0;
        std::uint64_t final_cesium_tilesets = 0;
        std::uint64_t final_composite_owners = 0;
        for (Record* record : {&add_, &replace_, &cancel_}) {
            const SpatialTilesetInstanceSnapshot snapshot =
                record->instance->snapshot();
            const SpatialFeaturePrepareSnapshot feature =
                record->adapter->snapshot();
            const GodotCompletionIngressSnapshot completion =
                record->adapter->completion_snapshot();
            final_active_work += snapshot.work.active_work;
            final_pending_callbacks += completion.pending_callbacks;
            final_live_resources += feature.live_renderer_resources;
            final_pending_render_retirements +=
                feature.pending_render_retirements;
            final_cesium_tilesets += snapshot.cesium_tileset_live ? 1 : 0;
            final_composite_owners +=
                snapshot.composite_prepare_owner_live ? 1 : 0;
            if (snapshot.work.active_work != 0 ||
                !snapshot.work.safe_to_release ||
                snapshot.composite_prepare_owner_live ||
                snapshot.cesium_tileset_live ||
                snapshot.feature_prepare.context_bound) {
                fail("instance ownership did not reach exact zero");
                return;
            }
            record->instance.reset();
        }
        accessor_.reset();
        if (services_->remove_world(world_owner_id_) !=
                SpatialProcessServicesResult::removed ||
            services_->remove_rendering_device(device_owner_id_) !=
                SpatialProcessServicesResult::removed ||
            services_->finish_shutdown() !=
                SpatialProcessServicesResult::shutdown_complete) {
            fail("process reverse teardown failed");
            return;
        }
        const SpatialProcessServicesSnapshot process =
            services_->snapshot();
        if (process.live_tilesets != 0 ||
            process.world_runtimes != 0 ||
            process.rendering_device_domains != 0) {
            fail("process counters are not zero");
            return;
        }
        if (!processor_->begin_shutdown()) {
            fail("Godot worker admission did not close");
            return;
        }
        processor_->wait_for_idle();
        const GodotWorkerTaskProcessorSnapshot worker =
            processor_->snapshot();
        if (worker.active_tasks != 0 ||
            worker.scheduled_tasks != worker.completed_tasks) {
            fail("Godot worker tasks did not drain");
            return;
        }

        const std::uint64_t composite_load_calls =
            add_.adapter->snapshot().load_thread_calls +
            replace_.adapter->snapshot().load_thread_calls +
            cancel_.adapter->snapshot().load_thread_calls;
        const std::uint64_t composite_main_calls =
            add_.adapter->snapshot().main_thread_calls +
            replace_.adapter->snapshot().main_thread_calls +
            cancel_.adapter->snapshot().main_thread_calls;
        const std::uint64_t composite_free_calls =
            add_.adapter->snapshot().free_calls +
            replace_.adapter->snapshot().free_calls +
            cancel_.adapter->snapshot().free_calls;
        godot::UtilityFunctions::print(
            "[gdspatial-feature-lifecycle] PASS "
            "{\"schema\":\"gdspatial-feature-lifecycle-conformance-v1\","
            "\"real_spatial_tileset_instances\":3,"
            "\"add_selected_content\":2,"
            "\"replace_parent_then_children\":3,"
            "\"accepted_completions\":" +
            godot::String::num_uint64(accepted_completions_) +
            ",\"logical_cancellations\":" +
            godot::String::num_uint64(logical_cancellations_) +
            ",\"suppressed_callbacks\":" +
            godot::String::num_uint64(suppressed_callbacks_) +
            ",\"composite_load_calls\":" +
            godot::String::num_uint64(composite_load_calls) +
            ",\"composite_main_calls\":" +
            godot::String::num_uint64(composite_main_calls) +
            ",\"composite_free_calls\":" +
            godot::String::num_uint64(composite_free_calls) +
            ",\"final_active_work\":" +
            godot::String::num_uint64(final_active_work) +
            ",\"final_active_workers\":" +
            godot::String::num_uint64(worker.active_tasks) +
            ",\"final_pending_completion_callbacks\":" +
            godot::String::num_uint64(final_pending_callbacks) +
            ",\"final_budget_tickets\":" +
            godot::String::num_uint64(budget.active_tickets) +
            ",\"final_live_resources\":" +
            godot::String::num_uint64(final_live_resources) +
            ",\"final_pending_render_retirements\":" +
            godot::String::num_uint64(
                final_pending_render_retirements) +
            ",\"final_cesium_tilesets\":" +
            godot::String::num_uint64(final_cesium_tilesets) +
            ",\"final_composite_owners\":" +
            godot::String::num_uint64(final_composite_owners) +
            ",\"public_classdb_api\":false,"
            "\"production_feature_registration\":false}");
        phase_ = Phase::complete;
        get_tree()->quit(0);
    }

    void fail(std::string_view message) {
        if (failed_) {
            return;
        }
        failed_ = true;
        godot::UtilityFunctions::print(
            godot::String("[gdspatial-feature-lifecycle] FAIL ") +
            godot::String::utf8(
                message.data(),
                static_cast<std::int64_t>(message.size())));
        get_tree()->quit(1);
    }

    Phase phase_ = Phase::roots;
    bool failed_ = false;
    std::uint64_t ticks_ = 0;
    bool replace_parent_committed_ = false;
    std::uint64_t accepted_completions_ = 0;
    std::uint64_t logical_cancellations_ = 0;
    std::uint64_t suppressed_callbacks_ = 0;
    SpatialOwnerId device_owner_id_ = 0;
    SpatialOwnerId world_owner_id_ = 0;
    godot::Ref<godot::World3D> world_;
    std::shared_ptr<GodotWorkerTaskProcessor> processor_;
    std::unique_ptr<SpatialProcessServices> services_;
    std::shared_ptr<CesiumAsync::IAssetAccessor> accessor_;
    Record add_;
    Record replace_;
    Record cancel_;
    std::mutex render_mutex_;
    std::vector<RenderOperation> render_operations_;
    std::atomic<bool> render_failure_{false};
};

void initialize_feature_lifecycle_conformance(
    godot::ModuleInitializationLevel level) {
    if (level == godot::MODULE_INITIALIZATION_LEVEL_SCENE) {
        godot::ClassDB::register_internal_class<
            GodotBufferCompletionIngress>();
        godot::ClassDB::register_class<
            GodotFeatureLifecycleConformanceSmoke>();
    }
}

void uninitialize_feature_lifecycle_conformance(
    godot::ModuleInitializationLevel) {}

} // namespace
} // namespace gdspatial::test

extern "C" {

GDExtensionBool GDE_EXPORT
gdspatial_feature_lifecycle_conformance_library_init(
    GDExtensionInterfaceGetProcAddress get_proc_address,
    GDExtensionClassLibraryPtr library,
    GDExtensionInitialization* initialization) {
    godot::GDExtensionBinding::InitObject init_object(
        get_proc_address,
        library,
        initialization);
    init_object.register_initializer(
        gdspatial::test::initialize_feature_lifecycle_conformance);
    init_object.register_terminator(
        gdspatial::test::uninitialize_feature_lifecycle_conformance);
    init_object.set_minimum_library_initialization_level(
        godot::MODULE_INITIALIZATION_LEVEL_SCENE);
    return init_object.init();
}

}
