#include "features/feature_factories.h"
#include "features/mesh_3d_tiles/mesh_content_identity.h"
#include "features/mesh_3d_tiles/mesh_godot_resources.h"

#include <gdspatial/core/godot_buffer_completion_ingress.h>
#include <gdspatial/core/spatial_cache_identity.h>
#include <gdspatial/core/spatial_feature_prepare_adapter.h>
#include <gdspatial/mesh/mesh_profile_v1.h>
#include <gdspatial/mesh/mesh_resource_budget.h>

#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/TileLoadResult.h>
#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/IAssetRequest.h>
#include <CesiumAsync/IAssetResponse.h>
#include <CesiumGltf/Model.h>

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/variant/rid.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace gdspatial {
namespace {

constexpr std::string_view mesh_feature_contract_id =
    "gdspatial.mesh_3d_tiles.feature_adapter.v1";
constexpr std::string_view mesh_decoder_version = "cesium-native-0.62.0";
constexpr std::string_view mesh_reader_options_id =
    "mesh-profile-v1-strict-no-optional-codecs";
constexpr std::string_view mesh_decode_options_id =
    "indexed-triangles-flat-normal-fallback-v1";
constexpr std::string_view mesh_coordinate_policy_id =
    "gltf-y-up-rtc-tile-core-georeference-v1";

struct MeshBudgetLease final {
    std::uint64_t ticket_id = 0;
    SpatialBudgetCategory category =
        SpatialBudgetCategory::decoded_cpu;
    std::uint64_t bytes = 0;
    bool shared_physical_allocation = false;
    bool retirement_started = false;
};

struct MeshResource final {
    SpatialContentOwnerTag tag;
    // Core reserves the payload identity on the load thread. The serial is
    // required to claim that exact lease on the main thread; it is never a
    // replacement for Cesium's selected-set identity.
    std::uint64_t ticket_claim_serial = 0;
    bool ticket_claimed = false;
    bool ticket_released = false;
    SpatialTilesetWorkTicket work_ticket;
    std::shared_ptr<const mesh::MeshCpuPayload> payload;
    mesh::MeshGodotResources godot;
    std::vector<MeshBudgetLease> budget_leases;
    mesh::MeshResourceBudgetPlan budget_plan;
    std::string raw_identity;
    std::string decoded_identity;
    std::string gpu_identity;
    std::string tile_id;
    std::chrono::steady_clock::time_point upload_submitted_at;
    std::chrono::steady_clock::time_point retirement_started_at;
    std::uint64_t worker_prepare_us = 0;
    std::uint64_t main_prepare_us = 0;
    bool main_prepared = false;
    bool completion_probe_queued = false;
    bool work_completed = false;
    bool ready_observed = false;
    bool retirement_started = false;
    bool retirement_probe_queued = false;
    bool retirement_failed = false;
};

struct MeshHandle final {
    std::shared_ptr<MeshResource> resource;
};

// Cesium invokes feature preparation through asynchronous callbacks.  Once a
// Core ticket has been reserved every exit from the load callback must either
// publish that exact ownership handle or unwind the same ticket, readiness,
// work, budget, and tracked-resource state.  This small scope guard keeps the
// ownership boundary explicit without creating a second loading lifecycle.
template <typename Callback>
class ScopeRollback final {
public:
    explicit ScopeRollback(Callback callback)
        : callback_(std::move(callback)) {}

    ScopeRollback(const ScopeRollback&) = delete;
    ScopeRollback& operator=(const ScopeRollback&) = delete;

    ~ScopeRollback() noexcept {
        if (active_) {
            callback_();
        }
    }

    void release() noexcept { active_ = false; }

private:
    Callback callback_;
    bool active_ = true;
};

template <typename Callback>
ScopeRollback(Callback) -> ScopeRollback<Callback>;

class Mesh3DTilesFeatureAdapter final
    : public ISpatialFeaturePrepareAdapter {
public:
    explicit Mesh3DTilesFeatureAdapter(SpatialAdapterOwnerId owner_id)
        : owner_id_(owner_id) {}

    SpatialAdapterOwnerId adapter_owner_id() const noexcept override {
        return owner_id_;
    }

    bool bind_context(const SpatialFeaturePrepareContext& context) override {
        std::scoped_lock lock(mutex_);
        if (context_bound_ || !context.valid() ||
            !context.scene_binding.valid() ||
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
#ifdef GDSPATIAL_MESH_TEST_HOOKS
        if (godot::ProjectSettings* settings =
                godot::ProjectSettings::get_singleton();
            settings != nullptr &&
            settings->has_setting(
                "gdspatial/testing/mesh_completion_delay_frames")) {
            const std::int64_t requested =
                static_cast<std::int64_t>(
                    settings->get_setting(
                        "gdspatial/testing/"
                        "mesh_completion_delay_frames"));
            ingress_->set_owned_completion_delay_frames(
                static_cast<std::uint32_t>(
                    std::clamp<std::int64_t>(
                        requested,
                        0,
                        600)));
        }
#endif
        context_ = context;
        context_bound_ = true;
        accepting_work_ = true;
        shutting_down_ = false;
        return true;
    }

    void begin_shutdown(
        SpatialGeneration tileset_generation) noexcept override {
        std::scoped_lock lock(mutex_);
        if (context_bound_ &&
            context_.tileset_generation == tileset_generation) {
            accepting_work_ = false;
            shutting_down_ = true;
            if (ingress_.is_valid()) {
                ingress_->begin_shutdown();
                ingress_->suppress_all_pending();
                ingress_->
                    request_render_thread_drain_confirmation();
            }
        }
    }

    bool release_context() noexcept override {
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
        const glm::dmat4& transform,
        const std::any& renderer_options) override {
        (void)renderer_options;
        const auto worker_started =
            std::chrono::steady_clock::now();
        SpatialFeaturePrepareContext context;
        {
            std::scoped_lock lock(mutex_);
            ++load_thread_calls_;
            if (!context_bound_ || !accepting_work_) {
                return resolved_failure(
                    async_system,
                    std::move(tile_load_result));
            }
            context = context_;
        }

        const CesiumAsync::IAssetResponse* response =
            tile_load_result.pCompletedRequest
                ? tile_load_result.pCompletedRequest->response()
                : nullptr;
        const CesiumGltf::Model* model =
            std::get_if<CesiumGltf::Model>(
                &tile_load_result.contentKind);
        if (!response || !model) {
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        SpatialContentRegistration ticket;
        try {
            ticket = context.selected_set_adapter->reserve_content_ticket(
                context.tileset_generation);
        } catch (...) {
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
        if (ticket.result != SpatialCesiumAdapterResult::accepted) {
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }

        std::shared_ptr<MeshResource> resource;
        bool readiness_admitted = false;
        bool resource_tracked = false;
        const auto rollback_load_prepare = [&]() noexcept {
            if (!resource) {
                release_ticket_safely(context, ticket);
                return;
            }
            if (resource_tracked) {
                remove_resource(resource);
            }
            cancel_and_complete_work(context, *resource);
            if (readiness_admitted) {
                cancel_readiness_safely(context, resource->tag);
            }
            release_budget_immediately(context, *resource);
            release_unclaimed_ticket(context, *resource);
        };
        ScopeRollback rollback{rollback_load_prepare};

        try {
            mesh::MeshProfileBuildResult build =
                mesh::build_mesh_profile_v1_payload(
                    response->data(),
                    *model,
                    owner_id_,
                    context.tileset_generation,
                    transform,
                    tile_load_result.glTFUpAxis);
            if (!build.accepted()) {
                return resolved_failure(
                    async_system,
                    std::move(tile_load_result));
            }

            resource = std::make_shared<MeshResource>();
            resource->tag = ticket.tag;
            resource->ticket_claim_serial = ticket.claim_serial;
            resource->payload = std::move(build.payload);
            resource->raw_identity =
                mesh::make_mesh_immutable_content_identity(
                    context.scene_binding.security_partition_id,
                    tile_load_result.pCompletedRequest->url(),
                    response->data(),
                    *resource->payload);
            if (!make_cache_identities(context, *resource)) {
                return resolved_failure(
                    async_system,
                    std::move(tile_load_result));
            }
            if (context.readiness->admit_content(resource->tag) !=
                SpatialReadinessResult::accepted) {
                return resolved_failure(
                    async_system,
                    std::move(tile_load_result));
            }
            readiness_admitted = true;
            if (!reserve_and_commit_all(context, *resource)) {
                {
                    std::scoped_lock lock(mutex_);
                    ++budget_denials_;
                }
                deny_readiness_by_budget_safely(context, resource->tag);
                readiness_admitted = false;
                return resolved_failure(
                    async_system,
                    std::move(tile_load_result));
            }
            const SpatialTilesetWorkTransition admitted =
                context.work_ledger->admit_worker(resource->tag);
            if (admitted.result != SpatialTilesetWorkResult::admitted) {
                fail_readiness_safely(context, resource->tag);
                readiness_admitted = false;
                return resolved_failure(
                    async_system,
                    std::move(tile_load_result));
            }
            resource->work_ticket = admitted.ticket;
            if (context.readiness->mark_decoded(resource->tag) !=
                SpatialReadinessResult::accepted) {
                fail_readiness_safely(context, resource->tag);
                readiness_admitted = false;
                return resolved_failure(
                    async_system,
                    std::move(tile_load_result));
            }

            bool context_still_accepting = false;
            {
                std::scoped_lock lock(mutex_);
                context_still_accepting =
                    context_bound_ && accepting_work_ &&
                    context_.tileset_generation ==
                        context.tileset_generation;
                if (context_still_accepting) {
                    resources_.push_back(resource);
                    resource->worker_prepare_us = elapsed_us(worker_started);
                    record_timing(
                        resource->worker_prepare_us,
                        last_worker_prepare_us_,
                        max_worker_prepare_us_,
                        total_worker_prepare_us_);
                    resource_tracked = true;
                }
            }
            if (!context_still_accepting) {
                return resolved_failure(
                    async_system,
                    std::move(tile_load_result));
            }

            std::unique_ptr<MeshHandle> handle =
                std::make_unique<MeshHandle>(MeshHandle{resource});
            CesiumAsync::Future<
                Cesium3DTilesSelection::TileLoadResultAndRenderResources>
                future = async_system.createResolvedFuture(
                    Cesium3DTilesSelection::TileLoadResultAndRenderResources{
                        .result = std::move(tile_load_result),
                        .pRenderResources = handle.get(),
                    });
            handle.release();
            rollback.release();
            return future;
        } catch (...) {
            return resolved_failure(
                async_system,
                std::move(tile_load_result));
        }
    }

    void* prepareInMainThread(
        Cesium3DTilesSelection::Tile& tile,
        void* load_thread_result) override {
        std::unique_ptr<MeshHandle> load(
            static_cast<MeshHandle*>(load_thread_result));
        if (!load || !load->resource) {
            return nullptr;
        }
        const std::shared_ptr<MeshResource> resource = load->resource;
        const auto main_started =
            std::chrono::steady_clock::now();
        SpatialFeaturePrepareContext context;
        godot::Ref<GodotBufferCompletionIngress> ingress;
        bool context_valid = false;
        {
            std::scoped_lock lock(mutex_);
            ++main_thread_calls_;
            context = context_;
            ingress = ingress_;
            context_valid =
                context_bound_ && accepting_work_ &&
                resource->tag.tileset_generation ==
                    context_.tileset_generation;
        }
        if (!context_valid) {
            return fail_main_resource(resource, context, &tile);
        }

#ifdef GDSPATIAL_MESH_TEST_HOOKS
        if (ingress.is_valid()) {
            if (godot::ProjectSettings* settings =
                    godot::ProjectSettings::get_singleton();
                settings != nullptr &&
                settings->has_setting(
                    "gdspatial/testing/"
                    "mesh_first_completion_delay_frames")) {
                const bool first_main_resource =
                    main_thread_calls_ == 1;
                const godot::StringName key =
                    first_main_resource
                        ? godot::StringName(
                              "gdspatial/testing/"
                              "mesh_first_completion_delay_frames")
                        : godot::StringName(
                              "gdspatial/testing/"
                              "mesh_completion_delay_frames");
                const std::int64_t requested =
                    static_cast<std::int64_t>(
                        settings->get_setting(key));
                ingress->set_owned_completion_delay_frames(
                    static_cast<std::uint32_t>(
                        std::clamp<std::int64_t>(
                            requested,
                            0,
                            600)));
            }
        }
#endif

        const SpatialTilesetWorkTransition main =
            context.work_ledger->advance(
                resource->work_ticket,
                WorkLane::main);
        if (main.result != SpatialTilesetWorkResult::advanced) {
            return fail_main_resource(resource, context, &tile);
        }
        resource->work_ticket = main.ticket;
        const SpatialContentRegistration bound =
            context.selected_set_adapter->claim_reserved_content(
                tile,
                resource->tag,
                resource->ticket_claim_serial);
        if (bound.result == SpatialCesiumAdapterResult::already_registered) {
            // Core observed an existing binding for this exact tag/tile, but
            // did not transfer a second ownership lease to this callback.
            // Reject the local replay without retiring or failing that
            // existing content.
            return fail_main_resource(
                resource,
                context,
                nullptr,
                MainResourceFailureDisposition::same_tag_replay);
        }
        if (bound.result == SpatialCesiumAdapterResult::duplicate_tile) {
            // This callback still owns a different reserved tag, while Core
            // has already bound another payload to the Tile.  Retire only the
            // local tentative state; never fail the existing owner.
            return fail_main_resource(
                resource,
                context,
                nullptr,
                MainResourceFailureDisposition::local_replay);
        }
        if (bound.result != SpatialCesiumAdapterResult::accepted) {
            return fail_main_resource(resource, context, &tile);
        }
        resource->ticket_claimed = true;
        if (!mesh::create_mesh_godot_resources(
                resource->godot,
                resource->payload,
                resource->tag,
                context.scene_binding.scenario_id,
                resource->gpu_identity,
                *context.scene_binding.georeference)) {
            return fail_main_resource(resource, context, &tile);
        }
        if (context.readiness->mark_main_prepared(resource->tag) !=
            SpatialReadinessResult::accepted) {
            return fail_main_resource(resource, context, &tile);
        }
        const SpatialTilesetWorkTransition render =
            context.work_ledger->advance(
                resource->work_ticket,
                WorkLane::render);
        if (render.result != SpatialTilesetWorkResult::advanced) {
            return fail_main_resource(resource, context, &tile);
        }
        const SpatialTilesetWorkTransition device =
            context.work_ledger->advance(
                render.ticket,
                WorkLane::rendering_device_resource);
        if (device.result != SpatialTilesetWorkResult::advanced ||
            context.readiness->mark_upload_submitted(resource->tag) !=
                SpatialReadinessResult::accepted ||
            ingress.is_null() ||
            ingress->queue_owned_completion_probe(resource->tag) !=
                GodotCompletionIngressResult::queued) {
            resource->work_ticket =
                device.result == SpatialTilesetWorkResult::advanced
                    ? device.ticket
                    : render.ticket;
            return fail_main_resource(resource, context, &tile);
        }
        resource->work_ticket = device.ticket;
        resource->main_prepared = true;
        resource->completion_probe_queued = true;
        resource->upload_submitted_at =
            std::chrono::steady_clock::now();
        resource->main_prepare_us = elapsed_us(main_started);
        {
            std::scoped_lock lock(mutex_);
            record_timing(
                resource->main_prepare_us,
                last_main_prepare_us_,
                max_main_prepare_us_,
                total_main_prepare_us_);
        }
        if (const auto* id =
                std::get_if<std::string>(&tile.getTileID())) {
            resource->tile_id = *id;
        }
        try {
            return new MeshHandle{resource};
        } catch (...) {
            return fail_main_resource(resource, context, &tile);
        }
    }

    void free(
        Cesium3DTilesSelection::Tile& tile,
        void* load_thread_result,
        void* main_thread_result) noexcept override {
        std::unique_ptr<MeshHandle> load(
            static_cast<MeshHandle*>(load_thread_result));
        std::unique_ptr<MeshHandle> main;
        if (main_thread_result != load_thread_result) {
            main.reset(static_cast<MeshHandle*>(main_thread_result));
        }
        const std::shared_ptr<MeshResource> resource =
            main && main->resource
                ? main->resource
                : load ? load->resource : nullptr;
        if (!resource) {
            return;
        }
        SpatialFeaturePrepareContext context;
        godot::Ref<GodotBufferCompletionIngress> ingress;
        bool begin_retirement = false;
        {
            std::scoped_lock lock(mutex_);
            ++free_calls_;
            context = context_;
            ingress = ingress_;
            if (context_bound_ && !resource->retirement_started) {
                resource->retirement_started = true;
                resource->retirement_started_at =
                    std::chrono::steady_clock::now();
                ++pending_render_retirements_;
                begin_retirement = true;
            }
        }
        if (!begin_retirement) {
            release_unclaimed_ticket(context, *resource);
            return;
        }
        release_unclaimed_ticket(context, *resource);

        if (resource->completion_probe_queued && ingress.is_valid()) {
            try {
                (void)ingress->cancel_content(resource->tag);
            } catch (...) {
            }
        }
        if (resource->ticket_claimed) {
            retire_claimed_ticket(context, tile, *resource);
        }
        cancel_readiness_safely(context, resource->tag);
        if (!resource->work_completed) {
            cancel_and_complete_work(context, *resource);
        }
        const bool had_godot_resources =
            resource->godot.shared != nullptr ||
            !resource->godot.instances.empty();
        mesh::destroy_mesh_godot_resources(resource->godot);
        if (!begin_budget_retirement(context, *resource)) {
            resource->retirement_failed = true;
            return;
        }
        if (!had_godot_resources) {
            if (finish_budget_retirement(context, *resource)) {
                remove_resource(resource);
            } else {
                resource->retirement_failed = true;
            }
            return;
        }
        if (ingress.is_null() ||
            ingress->queue_owned_retirement_probe(resource->tag) !=
                GodotCompletionIngressResult::queued) {
            resource->retirement_failed = true;
            return;
        }
        resource->retirement_probe_queued = true;
        ingress->request_render_thread_drain_confirmation();
    }

    bool refresh_scene_binding() noexcept override {
        try {
            return refresh_scene_binding_impl();
        } catch (...) {
            return false;
        }
    }

    bool refresh_scene_binding_impl() {
        SpatialFeaturePrepareContext context;
        godot::Ref<GodotBufferCompletionIngress> ingress;
        std::vector<std::shared_ptr<MeshResource>> resources;
        {
            std::scoped_lock lock(mutex_);
            if (!context_bound_ || !context_.scene_binding.valid()) {
                return !context_bound_;
            }
            context = context_;
            ingress = ingress_;
            resources = resources_;
        }
        if (ingress.is_valid()) {
            if (godot::Engine* engine =
                    godot::Engine::get_singleton()) {
                ingress->advance_frame(
                    engine->get_process_frames());
            }
        }
        bool valid = true;
        std::vector<std::shared_ptr<MeshResource>> retired;
        for (const std::shared_ptr<MeshResource>& resource : resources) {
            if (!resource) {
                continue;
            }
            if (resource->retirement_started) {
                if (resource->retirement_failed) {
                    valid = false;
                    continue;
                }
                if (!resource->retirement_probe_queued) {
                    continue;
                }
                const GodotCompletionIngressResult completion =
                    ingress.is_valid()
                        ? ingress->consume_retirement_completion(
                              resource->tag)
                        : GodotCompletionIngressResult::request_failed;
                if (completion ==
                    GodotCompletionIngressResult::
                        retirement_complete) {
                    if (finish_budget_retirement(
                            context,
                            *resource)) {
                        retired.push_back(resource);
                    } else {
                        resource->retirement_failed = true;
                        valid = false;
                    }
                } else if (
                    completion ==
                    GodotCompletionIngressResult::request_failed) {
                    resource->retirement_failed = true;
                    valid = false;
                }
                continue;
            }
            if (!resource->main_prepared) {
                continue;
            }
            const bool render_ready =
                context.readiness->is_render_ready(resource->tag);
            const bool visible =
                context.readiness->is_displayable(resource->tag);
            if (render_ready && !resource->work_completed) {
                if (context.work_ledger->complete(
                        resource->work_ticket) !=
                    SpatialTilesetWorkResult::completed) {
                    fail_readiness_safely(context, resource->tag);
                    valid = false;
                    continue;
                }
                resource->work_completed = true;
            }
            if (!mesh::refresh_mesh_godot_resources(
                    resource->godot,
                    resource->tag,
                    *context.scene_binding.georeference,
                    visible)) {
                fail_readiness_safely(context, resource->tag);
                valid = false;
            } else if (render_ready && !resource->ready_observed) {
                const std::uint64_t completion_us =
                    elapsed_us(resource->upload_submitted_at);
                std::scoped_lock lock(mutex_);
                if (!resource->ready_observed) {
                    resource->ready_observed = true;
                    ++ready_publications_;
                    record_timing(
                        completion_us,
                        last_upload_completion_us_,
                        max_upload_completion_us_,
                        total_upload_completion_us_);
                }
            }
        }
        for (const std::shared_ptr<MeshResource>& resource : retired) {
            remove_resource(resource);
        }
        if (!retired.empty() && ingress_.is_valid()) {
            ingress_->request_render_thread_drain_confirmation();
        }
        return valid;
    }

    SpatialFeaturePrepareSnapshot snapshot() const noexcept override {
        std::scoped_lock lock(mutex_);
        const GodotCompletionIngressSnapshot ingress =
            ingress_.is_valid()
                ? ingress_->snapshot()
                : GodotCompletionIngressSnapshot{};
        SpatialFeaturePrepareSnapshot result;
        result.feature_adapter_owner_id = owner_id_;
        result.context_bound = context_bound_;
        result.accepting_work = accepting_work_;
        result.safe_to_release = safe_to_release_locked();
        result.load_thread_calls = load_thread_calls_;
        result.main_thread_calls = main_thread_calls_;
        result.free_calls = free_calls_;
        result.live_renderer_resources = resources_.size();
        result.pending_render_retirements =
            pending_render_retirements_ +
            static_cast<std::uint64_t>(ingress.pending_callbacks);
        for (std::size_t index = 0; index < resources_.size(); ++index) {
            const std::shared_ptr<MeshResource>& resource =
                resources_[index];
            if (!resource) {
                continue;
            }
            if (!resource->retirement_started) {
                result.geometry_bytes +=
                    resource->budget_plan.geometry_bytes;
                result.index_bytes +=
                    resource->budget_plan.index_bytes;
                result.material_metadata_bytes +=
                    resource->budget_plan.material_metadata_bytes;
                result.decoded_texture_bytes +=
                    resource->budget_plan.decoded_texture_bytes;
                result.cpu_bytes +=
                    resource->budget_plan.decoded_cpu_bytes;
                result.staging_bytes +=
                    resource->budget_plan.staging_bytes;
                result.transition_bytes +=
                    resource->budget_plan.transition_bytes;
                result.temporary_peak_bytes = std::max(
                    result.temporary_peak_bytes,
                    resource->budget_plan.temporary_peak_bytes);
                if (resource->godot.shared_cache_hit) {
                    result.shared_gpu_bytes +=
                        resource->budget_plan.estimated_device_bytes;
                }
            }
            for (const MeshBudgetLease& lease :
                 resource->budget_leases) {
                if (lease.category !=
                    SpatialBudgetCategory::physical_gpu) {
                    if (lease.retirement_started) {
                        result.pending_retirement_bytes +=
                            lease.bytes;
                    }
                    continue;
                }
                bool earlier_same_state = false;
                bool any_active_owner = false;
                for (std::size_t other = 0;
                     other < resources_.size();
                     ++other) {
                    const std::shared_ptr<MeshResource>& candidate =
                        resources_[other];
                    if (!candidate ||
                        candidate->gpu_identity !=
                            resource->gpu_identity) {
                        continue;
                    }
                    const auto physical = std::find_if(
                        candidate->budget_leases.begin(),
                        candidate->budget_leases.end(),
                        [](const MeshBudgetLease& value) {
                            return value.category ==
                                SpatialBudgetCategory::physical_gpu;
                        });
                    if (physical ==
                        candidate->budget_leases.end()) {
                        continue;
                    }
                    if (!physical->retirement_started) {
                        any_active_owner = true;
                    }
                    if (other < index &&
                        physical->retirement_started ==
                            lease.retirement_started) {
                        earlier_same_state = true;
                    }
                }
                if (!lease.retirement_started &&
                    !earlier_same_state) {
                    result.gpu_bytes += lease.bytes;
                } else if (
                    lease.retirement_started &&
                    !any_active_owner &&
                    !earlier_same_state) {
                    result.pending_retirement_bytes += lease.bytes;
                }
            }
        }
        const mesh::MeshGodotResourceCacheSnapshot cache =
            mesh::mesh_godot_resource_cache_snapshot();
        result.cache_builds = cache.builds;
        result.cache_hits = cache.hits;
        result.cache_live_entries = cache.live_entries;
        result.ready_publications = ready_publications_;
        result.budget_denials = budget_denials_;
        result.last_worker_prepare_us = last_worker_prepare_us_;
        result.max_worker_prepare_us = max_worker_prepare_us_;
        result.total_worker_prepare_us = total_worker_prepare_us_;
        result.last_main_prepare_us = last_main_prepare_us_;
        result.max_main_prepare_us = max_main_prepare_us_;
        result.total_main_prepare_us = total_main_prepare_us_;
        result.last_upload_completion_us =
            last_upload_completion_us_;
        result.max_upload_completion_us =
            max_upload_completion_us_;
        result.total_upload_completion_us =
            total_upload_completion_us_;
        result.last_cleanup_us = last_cleanup_us_;
        result.max_cleanup_us = max_cleanup_us_;
        result.total_cleanup_us = total_cleanup_us_;
        return result;
    }

private:
    [[nodiscard]] static std::uint64_t elapsed_us(
        std::chrono::steady_clock::time_point started) noexcept {
        if (started.time_since_epoch().count() == 0) {
            return 0;
        }
        const auto elapsed =
            std::chrono::steady_clock::now() - started;
        return static_cast<std::uint64_t>(
            std::max<std::int64_t>(
                0,
                std::chrono::duration_cast<
                    std::chrono::microseconds>(elapsed)
                    .count()));
    }

    static void record_timing(
        std::uint64_t value,
        std::uint64_t& last,
        std::uint64_t& maximum,
        std::uint64_t& total) noexcept {
        last = value;
        maximum = std::max(maximum, value);
        if (value <=
            std::numeric_limits<std::uint64_t>::max() - total) {
            total += value;
        } else {
            total =
                std::numeric_limits<std::uint64_t>::max();
        }
    }

    enum class MainResourceFailureDisposition : std::uint8_t {
        // This callback owns the claimed Core ticket and is responsible for
        // retiring it before failing the matching readiness record.
        owning,
        // Core reported that this callback is a replay of an already-bound
        // *same* payload tag. The existing owner remains authoritative, so
        // local cleanup must not touch Core or readiness for that tag.
        same_tag_replay,
        // Core rejected a new reserved tag because another payload already
        // owns the Cesium Tile. Clean only this callback's own reservation,
        // readiness/work/budget state; never fail the existing owner.
        local_replay,
    };

    static void release_ticket_safely(
        const SpatialFeaturePrepareContext& context,
        const SpatialContentRegistration& ticket) noexcept {
        if (!ticket.tag.valid() || ticket.claim_serial == 0 ||
            context.selected_set_adapter == nullptr) {
            return;
        }
        try {
            (void)context.selected_set_adapter->release_reserved_content(
                ticket.tag,
                ticket.claim_serial);
        } catch (...) {
            // Core must not be allowed to unwind through a Cesium worker
            // callback. A later teardown still owns the generation boundary.
        }
    }

    static void cancel_readiness_safely(
        const SpatialFeaturePrepareContext& context,
        const SpatialContentOwnerTag& tag) noexcept {
        if (!tag.valid() || context.readiness == nullptr) {
            return;
        }
        try {
            (void)context.readiness->cancel_content(tag);
        } catch (...) {
        }
    }

    static void fail_readiness_safely(
        const SpatialFeaturePrepareContext& context,
        const SpatialContentOwnerTag& tag) noexcept {
        if (!tag.valid() || context.readiness == nullptr) {
            return;
        }
        try {
            (void)context.readiness->fail_content(tag);
        } catch (...) {
        }
    }

    static void deny_readiness_by_budget_safely(
        const SpatialFeaturePrepareContext& context,
        const SpatialContentOwnerTag& tag) noexcept {
        if (!tag.valid() || context.readiness == nullptr) {
            return;
        }
        try {
            (void)context.readiness->deny_content_by_budget(tag);
        } catch (...) {
        }
    }

    static void retire_claimed_ticket(
        const SpatialFeaturePrepareContext& context,
        const Cesium3DTilesSelection::Tile& tile,
        MeshResource& resource) noexcept {
        if (!resource.ticket_claimed || resource.ticket_released ||
            !resource.tag.valid() ||
            resource.ticket_claim_serial == 0 ||
            context.selected_set_adapter == nullptr) {
            return;
        }
        try {
            // The exact owner tag/serial is mandatory here: a delayed mesh
            // teardown must never retire a newer payload rebound to the same
            // Cesium Tile.
            (void)context.selected_set_adapter->retire_content(
                tile,
                resource.tag,
                resource.ticket_claim_serial);
        } catch (...) {
        }
        resource.ticket_claimed = false;
        resource.ticket_released = true;
    }

    static void cancel_and_complete_work(
        const SpatialFeaturePrepareContext& context,
        MeshResource& resource) noexcept {
        if (resource.work_completed ||
            !resource.work_ticket.valid() ||
            context.work_ledger == nullptr) {
            return;
        }
        try {
            (void)context.work_ledger->cancel_content(resource.tag);
        } catch (...) {
        }
        try {
            const SpatialTilesetWorkResult result =
                context.work_ledger->complete(resource.work_ticket);
            if (result == SpatialTilesetWorkResult::completed ||
                result == SpatialTilesetWorkResult::cancelled ||
                result == SpatialTilesetWorkResult::not_found) {
                resource.work_completed = true;
            }
        } catch (...) {
        }
    }

    static void complete_owned_work(
        const SpatialFeaturePrepareContext& context,
        MeshResource& resource) noexcept {
        if (resource.work_completed ||
            !resource.work_ticket.valid() ||
            context.work_ledger == nullptr) {
            return;
        }
        try {
            const SpatialTilesetWorkResult result =
                context.work_ledger->complete(resource.work_ticket);
            if (result == SpatialTilesetWorkResult::completed ||
                result == SpatialTilesetWorkResult::cancelled ||
                result == SpatialTilesetWorkResult::not_found) {
                resource.work_completed = true;
            }
        } catch (...) {
        }
    }

    static void release_unclaimed_ticket(
        const SpatialFeaturePrepareContext& context,
        MeshResource& resource) noexcept {
        if (resource.ticket_claimed || resource.ticket_released ||
            !resource.tag.valid() ||
            resource.ticket_claim_serial == 0 ||
            context.selected_set_adapter == nullptr) {
            return;
        }
        try {
            const SpatialCesiumAdapterResult result =
                context.selected_set_adapter->release_reserved_content(
                    resource.tag,
                    resource.ticket_claim_serial);
            // A failed release is not a terminal local ownership transition;
            // a later failure/free path may still carry the valid reservation.
            resource.ticket_released =
                result == SpatialCesiumAdapterResult::retired ||
                result == SpatialCesiumAdapterResult::already_registered;
        } catch (...) {
        }
    }

    [[nodiscard]] CesiumAsync::Future<
        Cesium3DTilesSelection::TileLoadResultAndRenderResources>
    resolved_failure(
        const CesiumAsync::AsyncSystem& async_system,
        Cesium3DTilesSelection::TileLoadResult&& result) {
        result.state =
            Cesium3DTilesSelection::TileLoadResultState::Failed;
        return async_system.createResolvedFuture(
            Cesium3DTilesSelection::TileLoadResultAndRenderResources{
                .result = std::move(result),
                .pRenderResources = nullptr,
            });
    }

    [[nodiscard]] bool make_cache_identities(
        const SpatialFeaturePrepareContext& context,
        MeshResource& resource) {
        if (resource.raw_identity.empty()) {
            return false;
        }
        const SpatialCacheIdentityBuildResult decoded =
            make_spatial_decoded_identity({
                resource.raw_identity,
                mesh::mesh_profile_v1_id,
                mesh_feature_contract_id,
                "cesium-native",
                mesh_decoder_version,
                mesh_reader_options_id,
                mesh_decode_options_id,
                mesh_coordinate_policy_id,
            });
        if (!decoded.accepted()) {
            return false;
        }
        const SpatialCacheIdentityBuildResult gpu =
            make_spatial_gpu_accounting_identity({
                decoded.key,
                context.scene_binding.rendering_device_owner_id,
                "gdspatial.mesh.godot_resource_path.v1",
                "position-normal-uv-color-index-v1",
                "gdspatial.mesh.pbr_metallic_roughness.shader.v1",
            });
        if (!gpu.accepted()) {
            return false;
        }
        resource.decoded_identity = decoded.key;
        resource.gpu_identity = gpu.key;
        return true;
    }

    [[nodiscard]] bool reserve_and_commit(
        const SpatialFeaturePrepareContext& context,
        MeshResource& resource,
        SpatialBudgetCategory category,
        std::uint64_t bytes,
        std::string_view accounting_identity = {}) {
        if (bytes == 0) {
            return true;
        }
        SpatialBudgetTicket ticket;
        try {
            ticket = context.budget_coordinator->reserve({
                category,
                context.world_owner_id,
                bytes,
                SpatialBudgetFailureMode::deny_feature,
                accounting_identity,
            });
        } catch (...) {
            return false;
        }
        if (ticket.result != SpatialBudgetResult::accepted &&
            ticket.result != SpatialBudgetResult::shared) {
            return false;
        }
        if (ticket.ticket_id == 0) {
            return false;
        }
        if (ticket.result == SpatialBudgetResult::accepted) {
            try {
                if (context.budget_coordinator->commit(ticket.ticket_id) !=
                    SpatialBudgetResult::committed) {
                    (void)context.budget_coordinator->cancel(ticket.ticket_id);
                    return false;
                }
            } catch (...) {
                try {
                    (void)context.budget_coordinator->cancel(ticket.ticket_id);
                } catch (...) {
                }
                return false;
            }
        }
        try {
            resource.budget_leases.push_back({
                ticket.ticket_id,
                category,
                bytes,
                ticket.shared_physical_allocation,
                false,
            });
        } catch (...) {
            try {
                if (context.budget_coordinator->begin_retire(
                        ticket.ticket_id) ==
                    SpatialBudgetResult::retirement_started) {
                    (void)context.budget_coordinator->finish_retire(
                        ticket.ticket_id);
                }
            } catch (...) {
            }
            return false;
        }
        return true;
    }

    [[nodiscard]] bool reserve_and_commit_all(
        const SpatialFeaturePrepareContext& context,
        MeshResource& resource) {
        resource.budget_plan =
            mesh::make_mesh_resource_budget_plan(
                *resource.payload);
        if (!resource.budget_plan.valid()) {
            return false;
        }
        const mesh::MeshResourceBudgetPlan& plan =
            resource.budget_plan;
        return reserve_and_commit(
                   context,
                   resource,
                   SpatialBudgetCategory::decoded_cpu,
                   plan.decoded_cpu_bytes) &&
               reserve_and_commit(
                   context,
                   resource,
                   SpatialBudgetCategory::transition,
                   plan.transition_bytes) &&
               reserve_and_commit(
                   context,
                   resource,
                   SpatialBudgetCategory::staging_upload,
                   plan.staging_bytes) &&
               reserve_and_commit(
                   context,
                   resource,
                   SpatialBudgetCategory::physical_gpu,
                   plan.estimated_device_bytes,
                   resource.gpu_identity);
    }

    [[nodiscard]] bool begin_budget_retirement(
        const SpatialFeaturePrepareContext& context,
        MeshResource& resource) noexcept {
        bool valid = true;
        for (MeshBudgetLease& lease : resource.budget_leases) {
            if (lease.retirement_started) {
                continue;
            }
            try {
                const SpatialBudgetResult result =
                    context.budget_coordinator->begin_retire(
                        lease.ticket_id);
                if (result == SpatialBudgetResult::retirement_started) {
                    lease.retirement_started = true;
                } else {
                    valid = false;
                }
            } catch (...) {
                valid = false;
            }
        }
        return valid;
    }

    [[nodiscard]] bool finish_budget_retirement(
        const SpatialFeaturePrepareContext& context,
        MeshResource& resource) noexcept {
        if (std::any_of(
                resource.budget_leases.begin(),
                resource.budget_leases.end(),
                [](const MeshBudgetLease& lease) {
                    return !lease.retirement_started;
                })) {
            return false;
        }
        bool valid = true;
        for (const MeshBudgetLease& lease : resource.budget_leases) {
            try {
                if (context.budget_coordinator->finish_retire(
                        lease.ticket_id) !=
                    SpatialBudgetResult::released) {
                    valid = false;
                }
            } catch (...) {
                valid = false;
            }
        }
        if (!valid) {
            return false;
        }
        resource.budget_leases.clear();
        return true;
    }

    void release_budget_immediately(
        const SpatialFeaturePrepareContext& context,
        MeshResource& resource) noexcept {
        if (begin_budget_retirement(context, resource)) {
            (void)finish_budget_retirement(context, resource);
        }
    }

    void* fail_main_resource(
        const std::shared_ptr<MeshResource>& resource,
        const SpatialFeaturePrepareContext& context,
        const Cesium3DTilesSelection::Tile* tile = nullptr,
        MainResourceFailureDisposition disposition =
            MainResourceFailureDisposition::owning) noexcept {
        if (!resource) {
            return nullptr;
        }
        if (disposition !=
            MainResourceFailureDisposition::same_tag_replay) {
            release_unclaimed_ticket(context, *resource);
        }
        if (disposition == MainResourceFailureDisposition::owning &&
            tile != nullptr) {
            retire_claimed_ticket(context, *tile, *resource);
        }
        if (!context.valid()) {
            return nullptr;
        }
        godot::Ref<GodotBufferCompletionIngress> ingress;
        {
            std::scoped_lock lock(mutex_);
            if (!resource->retirement_started) {
                resource->retirement_started = true;
                resource->retirement_started_at =
                    std::chrono::steady_clock::now();
                ++pending_render_retirements_;
            }
            ingress = ingress_;
        }
        if (resource->completion_probe_queued &&
            ingress.is_valid()) {
            try {
                (void)ingress->cancel_content(resource->tag);
            } catch (...) {
            }
        }
        const bool had_godot_resources =
            resource->godot.shared != nullptr ||
            !resource->godot.instances.empty();
        mesh::destroy_mesh_godot_resources(resource->godot);
        switch (disposition) {
            case MainResourceFailureDisposition::owning:
                fail_readiness_safely(context, resource->tag);
                cancel_and_complete_work(context, *resource);
                break;
            case MainResourceFailureDisposition::same_tag_replay:
                // The bound tag belongs to the original owner. Only this
                // callback's independent work/budget/resource state may end.
                complete_owned_work(context, *resource);
                break;
            case MainResourceFailureDisposition::local_replay:
                // This tag was never bound; cancel it without touching the
                // distinct owner that Core reported for the same Tile.
                cancel_readiness_safely(context, resource->tag);
                cancel_and_complete_work(context, *resource);
                break;
        }
        if (!begin_budget_retirement(context, *resource)) {
            resource->retirement_failed = true;
            return nullptr;
        }
        if (!had_godot_resources) {
            if (finish_budget_retirement(context, *resource)) {
                remove_resource(resource);
            } else {
                resource->retirement_failed = true;
            }
            return nullptr;
        }
        if (ingress.is_null() ||
            ingress->queue_owned_retirement_probe(resource->tag) !=
                GodotCompletionIngressResult::queued) {
            resource->retirement_failed = true;
            return nullptr;
        }
        resource->retirement_probe_queued = true;
        ingress->request_render_thread_drain_confirmation();
        return nullptr;
    }

    void remove_resource(
        const std::shared_ptr<MeshResource>& resource) noexcept {
        std::scoped_lock lock(mutex_);
        if (resource->retirement_started) {
            record_timing(
                elapsed_us(resource->retirement_started_at),
                last_cleanup_us_,
                max_cleanup_us_,
                total_cleanup_us_);
        }
        resources_.erase(
            std::remove(resources_.begin(), resources_.end(), resource),
            resources_.end());
        if (resource->retirement_started &&
            pending_render_retirements_ != 0) {
            --pending_render_retirements_;
        }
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
    mutable std::mutex mutex_;
    SpatialFeaturePrepareContext context_;
    godot::Ref<GodotBufferCompletionIngress> ingress_;
    std::vector<std::shared_ptr<MeshResource>> resources_;
    bool context_bound_ = false;
    bool accepting_work_ = false;
    bool shutting_down_ = false;
    std::uint64_t load_thread_calls_ = 0;
    std::uint64_t main_thread_calls_ = 0;
    std::uint64_t free_calls_ = 0;
    std::uint64_t pending_render_retirements_ = 0;
    std::uint64_t ready_publications_ = 0;
    std::uint64_t budget_denials_ = 0;
    std::uint64_t last_worker_prepare_us_ = 0;
    std::uint64_t max_worker_prepare_us_ = 0;
    std::uint64_t total_worker_prepare_us_ = 0;
    std::uint64_t last_main_prepare_us_ = 0;
    std::uint64_t max_main_prepare_us_ = 0;
    std::uint64_t total_main_prepare_us_ = 0;
    std::uint64_t last_upload_completion_us_ = 0;
    std::uint64_t max_upload_completion_us_ = 0;
    std::uint64_t total_upload_completion_us_ = 0;
    std::uint64_t last_cleanup_us_ = 0;
    std::uint64_t max_cleanup_us_ = 0;
    std::uint64_t total_cleanup_us_ = 0;
};

std::atomic<SpatialAdapterOwnerId> next_mesh_adapter_owner_id{1};

} // namespace

std::shared_ptr<ISpatialFeaturePrepareAdapter>
make_mesh_3d_tiles_feature_adapter() noexcept {
    const SpatialAdapterOwnerId owner_id =
        next_mesh_adapter_owner_id.fetch_add(
            1,
            std::memory_order_relaxed);
    if (owner_id == 0) {
        return nullptr;
    }
    try {
        return std::make_shared<Mesh3DTilesFeatureAdapter>(
            owner_id);
    } catch (...) {
        return nullptr;
    }
}

} // namespace gdspatial
