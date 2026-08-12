#include <gdspatial/core/spatial_process_services.h>

#include <gdspatial/core/godot_res_asset_accessor.h>
#include <gdspatial/core/spatial_asset_accessor_router.h>
#include <gdspatial/core/spatial_cesium_credit_bridge.h>
#include <gdspatial/core/spatial_tileset_instance.h>
#include <gdspatial/core/spatial_view_context.h>

#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/IAssetAccessor.h>
#include <CesiumAsync/ITaskProcessor.h>
#include <CesiumUtility/CreditSystem.h>

#include <algorithm>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <utility>

#ifndef GDSPATIAL_CORE_PROCESS_SERVICE_ID
#error "GDSPATIAL_CORE_PROCESS_SERVICE_ID must come from the checked Core contract"
#endif

namespace gdspatial {
namespace {

[[nodiscard]] bool budgets_equal(
    const SpatialBudgetConfig& left,
    const SpatialBudgetConfig& right) noexcept {
    return left.device_gpu_bytes == right.device_gpu_bytes &&
        left.device_staging_bytes == right.device_staging_bytes &&
        left.world_decoded_bytes == right.world_decoded_bytes &&
        left.world_transition_bytes == right.world_transition_bytes &&
        left.view_workspace_bytes == right.view_workspace_bytes &&
        left.cesium_maximum_cached_bytes == right.cesium_maximum_cached_bytes &&
        left.maximum_simultaneous_tile_loads ==
            right.maximum_simultaneous_tile_loads;
}

[[nodiscard]] SpatialProcessServicesResult map_ownership_failure(
    SpatialOwnershipResult result) noexcept {
    switch (result) {
    case SpatialOwnershipResult::already_registered:
        return SpatialProcessServicesResult::already_registered;
    case SpatialOwnershipResult::invalid_id:
        return SpatialProcessServicesResult::invalid_owner;
    case SpatialOwnershipResult::identity_conflict:
    case SpatialOwnershipResult::parent_kind_mismatch:
        return SpatialProcessServicesResult::identity_conflict;
    case SpatialOwnershipResult::live_children:
    case SpatialOwnershipResult::process_not_empty:
        return SpatialProcessServicesResult::live_children;
    case SpatialOwnershipResult::admission_closed:
        return SpatialProcessServicesResult::admission_closed;
    case SpatialOwnershipResult::not_found:
        return SpatialProcessServicesResult::not_found;
    case SpatialOwnershipResult::missing_parent:
    case SpatialOwnershipResult::process_released:
    case SpatialOwnershipResult::registered:
    case SpatialOwnershipResult::removed:
        return SpatialProcessServicesResult::ownership_failure;
    }
    return SpatialProcessServicesResult::ownership_failure;
}

[[nodiscard]] std::uint64_t saturating_add(
    std::uint64_t left,
    std::uint64_t right) noexcept {
    return right > std::numeric_limits<std::uint64_t>::max() - left
        ? std::numeric_limits<std::uint64_t>::max()
        : left + right;
}

template <typename Enum, std::size_t Size>
void set_metric(
    std::array<std::uint64_t, Size>& values,
    Enum metric,
    std::uint64_t value) noexcept {
    values[static_cast<std::size_t>(metric)] = value;
}

template <typename Enum, std::size_t Size>
void add_metric(
    std::array<std::uint64_t, Size>& values,
    Enum metric,
    std::uint64_t value) noexcept {
    const std::size_t index = static_cast<std::size_t>(metric);
    values[index] = saturating_add(values[index], value);
}

void add_budget_totals(
    SpatialTelemetrySnapshot& snapshot,
    const SpatialBudgetTotals& totals,
    SpatialTelemetryGauge configured,
    SpatialTelemetryGauge reserved,
    SpatialTelemetryGauge committed,
    SpatialTelemetryGauge pending,
    SpatialTelemetryGauge peak) noexcept {
    add_metric(snapshot.gauges, configured, totals.configured);
    add_metric(snapshot.gauges, reserved, totals.reserved);
    add_metric(snapshot.gauges, committed, totals.committed);
    add_metric(snapshot.gauges, pending, totals.pending_retirement);
    add_metric(snapshot.gauges, peak, totals.peak);
}

} // namespace

class SpatialProcessServices::Impl final {
public:
    struct DeviceDomain final {
        SpatialBudgetConfig config;
        std::unique_ptr<SpatialBudgetCoordinator> coordinator;
        std::uint64_t registered_worlds = 0;
    };

    Impl(std::shared_ptr<CesiumAsync::ITaskProcessor> task_processor)
        : task_processor_(std::move(task_processor)),
          credit_system_(std::make_shared<CesiumUtility::CreditSystem>()),
          credit_bridge_(std::make_shared<SpatialCesiumCreditBridge>(
              credit_system_,
              credit_aggregator_)) {
        if (task_processor_) {
            async_system_ = std::make_unique<CesiumAsync::AsyncSystem>(
                task_processor_);
            valid_ = true;
            accepting_registrations_ = true;
        }
    }

    ~Impl() {
        const SpatialOwnershipSnapshot ownership = ownership_registry_.snapshot();
        if (device_domains_.empty() && world_to_device_.empty() &&
            view_to_world_.empty() &&
            ownership.tilesets == 0 && ownership.views == 0 &&
            ownership.process_alive) {
            if (!stopping_) {
                (void)begin_shutdown();
            }
            (void)finish_shutdown();
        }
    }

    [[nodiscard]] SpatialProcessServicesResult register_rendering_device(
        SpatialOwnerId owner_id,
        SpatialBudgetConfig config) {
        std::scoped_lock lock(mutex_);
        if (!valid_ || !accepting_registrations_) {
            return SpatialProcessServicesResult::admission_closed;
        }
        const auto existing = device_domains_.find(owner_id);
        if (existing != device_domains_.end()) {
            return budgets_equal(existing->second.config, config)
                ? SpatialProcessServicesResult::already_registered
                : SpatialProcessServicesResult::identity_conflict;
        }

        auto coordinator =
            std::make_unique<SpatialBudgetCoordinator>(owner_id, config);
        if (!coordinator->valid()) {
            return SpatialProcessServicesResult::invalid_configuration;
        }
        const SpatialOwnershipResult ownership =
            ownership_registry_.register_rendering_device(owner_id);
        if (ownership != SpatialOwnershipResult::registered) {
            return map_ownership_failure(ownership);
        }
        device_domains_.emplace(
            owner_id,
            DeviceDomain{config, std::move(coordinator), 0});
        return SpatialProcessServicesResult::registered;
    }

    [[nodiscard]] SpatialProcessServicesResult register_world(
        SpatialOwnerId world_id,
        SpatialOwnerId device_id) {
        std::scoped_lock lock(mutex_);
        if (!valid_ || !accepting_registrations_) {
            return SpatialProcessServicesResult::admission_closed;
        }
        const auto known_world = world_to_device_.find(world_id);
        if (known_world != world_to_device_.end()) {
            return known_world->second == device_id
                ? SpatialProcessServicesResult::already_registered
                : SpatialProcessServicesResult::identity_conflict;
        }
        const auto device = device_domains_.find(device_id);
        if (device == device_domains_.end()) {
            return SpatialProcessServicesResult::not_found;
        }

        const SpatialOwnershipResult ownership =
            ownership_registry_.register_world(world_id, device_id);
        if (ownership != SpatialOwnershipResult::registered) {
            return map_ownership_failure(ownership);
        }
        const SpatialBudgetResult budget =
            device->second.coordinator->register_world(world_id);
        if (budget != SpatialBudgetResult::accepted) {
            const SpatialOwnershipResult rollback = ownership_registry_.remove(world_id);
            (void)rollback;
            return SpatialProcessServicesResult::budget_failure;
        }
        world_to_device_.emplace(world_id, device_id);
        ++device->second.registered_worlds;
        return SpatialProcessServicesResult::registered;
    }

    [[nodiscard]] SpatialProcessServicesResult remove_world(SpatialOwnerId world_id) {
        std::scoped_lock lock(mutex_);
        const auto world = world_to_device_.find(world_id);
        if (world == world_to_device_.end()) {
            return SpatialProcessServicesResult::not_found;
        }
        const auto device = device_domains_.find(world->second);
        if (device == device_domains_.end()) {
            return SpatialProcessServicesResult::identity_conflict;
        }

        // Release the budget record first. If ownership still has a live child,
        // restoring a budget record remains possible even after process admission
        // has closed. The inverse order could not safely roll ownership back during
        // shutdown because the registry deliberately rejects new registrations.
        const SpatialBudgetResult budget =
            device->second.coordinator->remove_world(world_id);
        if (budget != SpatialBudgetResult::released) {
            return budget == SpatialBudgetResult::live_allocations
                ? SpatialProcessServicesResult::live_children
                : SpatialProcessServicesResult::budget_failure;
        }
        const SpatialOwnershipResult ownership = ownership_registry_.remove(world_id);
        if (ownership != SpatialOwnershipResult::removed) {
            const SpatialBudgetResult rollback =
                device->second.coordinator->register_world(world_id);
            if (rollback != SpatialBudgetResult::accepted) {
                return SpatialProcessServicesResult::budget_failure;
            }
            return map_ownership_failure(ownership);
        }
        if (device->second.registered_worlds == 0) {
            return SpatialProcessServicesResult::identity_conflict;
        }
        --device->second.registered_worlds;
        world_to_device_.erase(world);
        return SpatialProcessServicesResult::removed;
    }

    [[nodiscard]] SpatialProcessServicesResult register_view(
        SpatialOwnerId view_id,
        SpatialOwnerId world_id) {
        std::scoped_lock lock(mutex_);
        if (!valid_ || !accepting_registrations_) {
            return SpatialProcessServicesResult::admission_closed;
        }
        const auto known_view = view_to_world_.find(view_id);
        if (known_view != view_to_world_.end()) {
            return known_view->second == world_id
                ? SpatialProcessServicesResult::already_registered
                : SpatialProcessServicesResult::identity_conflict;
        }
        const auto world = world_to_device_.find(world_id);
        if (world == world_to_device_.end()) {
            return SpatialProcessServicesResult::not_found;
        }
        const auto device = device_domains_.find(world->second);
        if (device == device_domains_.end()) {
            return SpatialProcessServicesResult::identity_conflict;
        }

        const SpatialOwnershipResult ownership =
            ownership_registry_.register_view(view_id, world_id);
        if (ownership != SpatialOwnershipResult::registered) {
            return map_ownership_failure(ownership);
        }
        const SpatialBudgetResult budget =
            device->second.coordinator->register_view(view_id, world_id);
        if (budget != SpatialBudgetResult::accepted) {
            const SpatialOwnershipResult rollback = ownership_registry_.remove(view_id);
            (void)rollback;
            return SpatialProcessServicesResult::budget_failure;
        }
        view_to_world_.emplace(view_id, world_id);
        return SpatialProcessServicesResult::registered;
    }

    [[nodiscard]] SpatialProcessServicesResult remove_view(SpatialOwnerId view_id) {
        std::scoped_lock lock(mutex_);
        const auto view = view_to_world_.find(view_id);
        if (view == view_to_world_.end()) {
            return SpatialProcessServicesResult::not_found;
        }
        const auto world = world_to_device_.find(view->second);
        if (world == world_to_device_.end()) {
            return SpatialProcessServicesResult::identity_conflict;
        }
        const auto device = device_domains_.find(world->second);
        if (device == device_domains_.end()) {
            return SpatialProcessServicesResult::identity_conflict;
        }

        const SpatialBudgetResult budget =
            device->second.coordinator->remove_view(view_id);
        if (budget != SpatialBudgetResult::released) {
            return budget == SpatialBudgetResult::live_allocations
                ? SpatialProcessServicesResult::live_children
                : SpatialProcessServicesResult::budget_failure;
        }
        const SpatialOwnershipResult ownership = ownership_registry_.remove(view_id);
        if (ownership != SpatialOwnershipResult::removed) {
            const SpatialBudgetResult rollback =
                device->second.coordinator->register_view(view_id, view->second);
            if (rollback != SpatialBudgetResult::accepted) {
                return SpatialProcessServicesResult::budget_failure;
            }
            return map_ownership_failure(ownership);
        }
        view_to_world_.erase(view);
        return SpatialProcessServicesResult::removed;
    }

    [[nodiscard]] SpatialProcessServicesResult remove_rendering_device(
        SpatialOwnerId owner_id) {
        std::scoped_lock lock(mutex_);
        const auto device = device_domains_.find(owner_id);
        if (device == device_domains_.end()) {
            return SpatialProcessServicesResult::not_found;
        }
        const SpatialBudgetSnapshot budget = device->second.coordinator->snapshot();
        if (device->second.registered_worlds != 0 || budget.registered_worlds != 0 ||
            budget.registered_views != 0 || budget.active_tickets != 0 ||
            budget.active_loads != 0) {
            return SpatialProcessServicesResult::live_children;
        }
        const SpatialOwnershipResult ownership = ownership_registry_.remove(owner_id);
        if (ownership != SpatialOwnershipResult::removed) {
            return map_ownership_failure(ownership);
        }
        device_domains_.erase(device);
        return SpatialProcessServicesResult::removed;
    }

    [[nodiscard]] SpatialBudgetCoordinator* budget_coordinator(
        SpatialOwnerId owner_id) noexcept {
        std::scoped_lock lock(mutex_);
        const auto device = device_domains_.find(owner_id);
        return device == device_domains_.end()
            ? nullptr
            : device->second.coordinator.get();
    }

    [[nodiscard]] const SpatialBudgetCoordinator* budget_coordinator(
        SpatialOwnerId owner_id) const noexcept {
        std::scoped_lock lock(mutex_);
        const auto device = device_domains_.find(owner_id);
        return device == device_domains_.end()
            ? nullptr
            : device->second.coordinator.get();
    }

    [[nodiscard]] std::shared_ptr<CesiumAsync::IAssetAccessor>
    make_asset_accessor(const SpatialAccessorRouteConfig& config) {
        std::scoped_lock lock(mutex_);
        if (!valid_ || !accepting_registrations_ ||
            (!config.enable_project_res && !config.enable_remote_https) ||
            (config.enable_project_res && config.declared_project_root_uri.empty()) ||
            (config.enable_remote_https && config.remote_options.allowed_origins.empty())) {
            return nullptr;
        }
        std::shared_ptr<CesiumAsync::IAssetAccessor> project;
        std::shared_ptr<CesiumAsync::IAssetAccessor> remote;
        if (config.enable_project_res) {
            project = make_godot_res_asset_accessor(
                config.declared_project_root_uri);
        }
        if (config.enable_remote_https) {
            remote = make_godot_http_asset_accessor(config.remote_options);
        }
        if ((config.enable_project_res && !project) ||
            (config.enable_remote_https && !remote)) {
            return nullptr;
        }
        ++accessor_routers_created_;
        return std::make_shared<SpatialAssetAccessorRouter>(
            std::move(project),
            std::move(remote));
    }

    [[nodiscard]] std::unique_ptr<SpatialTilesetInstance> make_tileset_instance(
        SpatialOwnerId world_id,
        SpatialTilesetOwnerId tileset_id,
        SpatialAdapterOwnerId composite_id,
        std::shared_ptr<CesiumAsync::IAssetAccessor> asset_accessor,
        std::shared_ptr<ISpatialFeaturePrepareAdapter> feature_adapter,
        SpatialFeatureSceneBinding scene_binding) {
        std::scoped_lock lock(mutex_);
        if (!valid_ || !accepting_registrations_ || !asset_accessor ||
            tileset_id == 0 || composite_id == 0) {
            return nullptr;
        }
        const auto world = world_to_device_.find(world_id);
        if (world == world_to_device_.end()) {
            return nullptr;
        }
        const auto device = device_domains_.find(world->second);
        if (device == device_domains_.end()) {
            return nullptr;
        }
        ++tileset_instances_created_;
        return std::make_unique<SpatialTilesetInstance>(
            ownership_registry_,
            tileset_id,
            world_id,
            composite_id,
            *async_system_,
            std::move(asset_accessor),
            credit_system_,
            credit_bridge_,
            device->second.config,
            device->second.coordinator.get(),
            std::move(feature_adapter),
            std::move(scene_binding));
    }

    [[nodiscard]] std::unique_ptr<SpatialViewContext> make_view_context(
        SpatialOwnerId view_id,
        std::string workspace_layout_id,
        std::string pipeline_contract_id) {
        std::scoped_lock lock(mutex_);
        if (!valid_ || !accepting_registrations_) {
            return nullptr;
        }
        const auto view = view_to_world_.find(view_id);
        if (view == view_to_world_.end()) {
            return nullptr;
        }
        const auto world = world_to_device_.find(view->second);
        if (world == world_to_device_.end()) {
            return nullptr;
        }
        const auto device = device_domains_.find(world->second);
        if (device == device_domains_.end()) {
            return nullptr;
        }
        auto context = std::make_unique<SpatialViewContext>(
            view_id,
            view->second,
            world->second,
            *device->second.coordinator,
            std::move(workspace_layout_id),
            std::move(pipeline_contract_id));
        if (!context->valid()) {
            return nullptr;
        }
        ++view_contexts_created_;
        return context;
    }

    [[nodiscard]] SpatialProcessServicesResult begin_shutdown() {
        std::scoped_lock lock(mutex_);
        if (shutdown_complete_) {
            return SpatialProcessServicesResult::shutdown_complete;
        }
        if (stopping_) {
            return SpatialProcessServicesResult::already_stopping;
        }
        accepting_registrations_ = false;
        stopping_ = true;
        if (credit_aggregator_.begin_shutdown() !=
            SpatialCreditResult::shutdown_started) {
            return SpatialProcessServicesResult::drain_pending;
        }
        ownership_registry_.begin_shutdown();
        return SpatialProcessServicesResult::shutdown_started;
    }

    [[nodiscard]] SpatialProcessServicesResult finish_shutdown() {
        std::scoped_lock lock(mutex_);
        if (shutdown_complete_) {
            return SpatialProcessServicesResult::shutdown_complete;
        }
        if (!stopping_) {
            return SpatialProcessServicesResult::drain_pending;
        }
        const SpatialOwnershipSnapshot ownership = ownership_registry_.snapshot();
        if (!device_domains_.empty() || !world_to_device_.empty() ||
            !view_to_world_.empty() ||
            ownership.rendering_devices != 0 || ownership.worlds != 0 ||
            ownership.tilesets != 0 || ownership.views != 0) {
            return SpatialProcessServicesResult::drain_pending;
        }
        if (credit_aggregator_.finish_shutdown() !=
            SpatialCreditResult::shutdown_complete) {
            return SpatialProcessServicesResult::drain_pending;
        }
        if (ownership_registry_.release_process() != SpatialOwnershipResult::removed) {
            return SpatialProcessServicesResult::ownership_failure;
        }
        shutdown_complete_ = true;
        valid_ = false;
        return SpatialProcessServicesResult::shutdown_complete;
    }

    [[nodiscard]] SpatialProcessServicesSnapshot snapshot() const {
        std::scoped_lock lock(mutex_);
        const SpatialOwnershipSnapshot ownership = ownership_registry_.snapshot();
        const SpatialCreditSnapshot credits = credit_aggregator_.snapshot();
        const SpatialCesiumCreditBridgeSnapshot bridge = credit_bridge_->snapshot();
        return {
            valid_,
            accepting_registrations_,
            stopping_,
            shutdown_complete_,
            device_domains_.size(),
            world_to_device_.size(),
            ownership.tilesets,
            ownership.views,
            accessor_routers_created_,
            tileset_instances_created_,
            view_contexts_created_,
            credits.registered_owner_sets,
            credits.unique_credits,
            bridge.refreshes,
        };
    }

    [[nodiscard]] std::vector<SpatialOwnerId> world_ids() const {
        std::scoped_lock lock(mutex_);
        std::vector<SpatialOwnerId> result;
        result.reserve(world_to_device_.size());
        for (const auto& [world_id, device_id] : world_to_device_) {
            (void)device_id;
            result.push_back(world_id);
        }
        std::sort(result.begin(), result.end());
        return result;
    }

    [[nodiscard]] SpatialTelemetrySnapshot telemetry_snapshot() const {
        std::scoped_lock lock(mutex_);
        SpatialTelemetrySnapshot result = telemetry_.snapshot();
        const SpatialOwnershipSnapshot ownership = ownership_registry_.snapshot();
        set_metric(
            result.gauges,
            SpatialTelemetryGauge::owner_process,
            ownership.process_alive ? 1 : 0);
        set_metric(
            result.gauges,
            SpatialTelemetryGauge::owner_rendering_device,
            ownership.rendering_devices);
        set_metric(
            result.gauges,
            SpatialTelemetryGauge::owner_world,
            ownership.worlds);
        set_metric(
            result.gauges,
            SpatialTelemetryGauge::owner_tileset,
            ownership.tilesets);
        set_metric(
            result.gauges,
            SpatialTelemetryGauge::owner_view,
            ownership.views);

        const GodotResAssetAccessorSnapshot project =
            godot_res_asset_accessor_snapshot();
        const GodotHttpAssetAccessorSnapshot remote =
            godot_http_asset_accessor_snapshot();
        set_metric(
            result.counters,
            SpatialTelemetryCounter::request_started,
            saturating_add(project.requests, remote.requests));
        set_metric(
            result.counters,
            SpatialTelemetryCounter::request_succeeded,
            saturating_add(
                project.successful_requests,
                remote.successful_requests));
        set_metric(
            result.counters,
            SpatialTelemetryCounter::request_failed,
            saturating_add(project.rejected_requests, remote.rejected_requests));
        set_metric(
            result.counters,
            SpatialTelemetryCounter::bytes_served,
            saturating_add(project.bytes_served, remote.bytes_served));
        set_metric(
            result.counters,
            SpatialTelemetryCounter::cache_hit,
            remote.raw_cache_hits);
        set_metric(
            result.counters,
            SpatialTelemetryCounter::cache_miss,
            remote.raw_cache_misses);
        set_metric(
            result.counters,
            SpatialTelemetryCounter::cache_coalesced,
            remote.coalesced_requests);
        set_metric(
            result.counters,
            SpatialTelemetryCounter::retry,
            remote.retries);
        set_metric(
            result.counters,
            SpatialTelemetryCounter::redirect,
            remote.redirects);
        set_metric(
            result.gauges,
            SpatialTelemetryGauge::cache_entries,
            remote.raw_cache_entries);
        set_metric(
            result.gauges,
            SpatialTelemetryGauge::cache_raw_bytes,
            remote.raw_cache_bytes);
        set_metric(
            result.gauges,
            SpatialTelemetryGauge::raw_inflight_bytes,
            std::max(project.inflight_raw_bytes, remote.inflight_raw_bytes));

        for (const auto& [device_id, domain] : device_domains_) {
            (void)device_id;
            const SpatialBudgetSnapshot budget = domain.coordinator->snapshot();
            set_metric(
                result.gauges,
                SpatialTelemetryGauge::process_raw_configured_bytes,
                std::max(
                    result.gauges[static_cast<std::size_t>(
                        SpatialTelemetryGauge::process_raw_configured_bytes)],
                    budget.process_raw_configured));
            set_metric(
                result.gauges,
                SpatialTelemetryGauge::process_raw_reserved_bytes,
                std::max(
                    result.gauges[static_cast<std::size_t>(
                        SpatialTelemetryGauge::process_raw_reserved_bytes)],
                    budget.process_raw_inflight));
            set_metric(
                result.gauges,
                SpatialTelemetryGauge::process_raw_peak_bytes,
                std::max(
                    result.gauges[static_cast<std::size_t>(
                        SpatialTelemetryGauge::process_raw_peak_bytes)],
                    budget.process_raw_peak));
            add_budget_totals(
                result,
                budget.physical_gpu,
                SpatialTelemetryGauge::physical_gpu_configured_bytes,
                SpatialTelemetryGauge::physical_gpu_reserved_bytes,
                SpatialTelemetryGauge::physical_gpu_committed_bytes,
                SpatialTelemetryGauge::physical_gpu_pending_retirement_bytes,
                SpatialTelemetryGauge::physical_gpu_peak_bytes);
            add_budget_totals(
                result,
                budget.staging,
                SpatialTelemetryGauge::staging_upload_configured_bytes,
                SpatialTelemetryGauge::staging_upload_reserved_bytes,
                SpatialTelemetryGauge::staging_upload_committed_bytes,
                SpatialTelemetryGauge::staging_upload_pending_retirement_bytes,
                SpatialTelemetryGauge::staging_upload_peak_bytes);
        }
        for (const auto& [world_id, device_id] : world_to_device_) {
            const auto device = device_domains_.find(device_id);
            if (device == device_domains_.end()) {
                continue;
            }
            const std::optional<SpatialWorldBudgetSnapshot> world =
                device->second.coordinator->world_snapshot(world_id);
            if (!world) {
                continue;
            }
            add_budget_totals(
                result,
                world->decoded,
                SpatialTelemetryGauge::decoded_cpu_configured_bytes,
                SpatialTelemetryGauge::decoded_cpu_reserved_bytes,
                SpatialTelemetryGauge::decoded_cpu_committed_bytes,
                SpatialTelemetryGauge::decoded_cpu_pending_retirement_bytes,
                SpatialTelemetryGauge::decoded_cpu_peak_bytes);
            add_budget_totals(
                result,
                world->transition,
                SpatialTelemetryGauge::transition_configured_bytes,
                SpatialTelemetryGauge::transition_reserved_bytes,
                SpatialTelemetryGauge::transition_committed_bytes,
                SpatialTelemetryGauge::transition_pending_retirement_bytes,
                SpatialTelemetryGauge::transition_peak_bytes);
        }
        for (const auto& [view_id, world_id] : view_to_world_) {
            const auto world = world_to_device_.find(world_id);
            if (world == world_to_device_.end()) {
                continue;
            }
            const auto device = device_domains_.find(world->second);
            if (device == device_domains_.end()) {
                continue;
            }
            const std::optional<SpatialViewBudgetSnapshot> view =
                device->second.coordinator->view_snapshot(view_id);
            if (!view) {
                continue;
            }
            add_budget_totals(
                result,
                view->workspace,
                SpatialTelemetryGauge::view_workspace_configured_bytes,
                SpatialTelemetryGauge::view_workspace_reserved_bytes,
                SpatialTelemetryGauge::view_workspace_committed_bytes,
                SpatialTelemetryGauge::view_workspace_pending_retirement_bytes,
                SpatialTelemetryGauge::view_workspace_peak_bytes);
        }
        return result;
    }

    [[nodiscard]] std::unique_ptr<SpatialDeviceRuntimeSnapshot> device_snapshot(
        SpatialOwnerId owner_id) const {
        std::scoped_lock lock(mutex_);
        const auto device = device_domains_.find(owner_id);
        if (device == device_domains_.end()) {
            return nullptr;
        }
        return std::make_unique<SpatialDeviceRuntimeSnapshot>(
            SpatialDeviceRuntimeSnapshot{
                owner_id,
                device->second.config,
                device->second.registered_worlds,
                device->second.coordinator->snapshot(),
            });
    }

    [[nodiscard]] std::unique_ptr<SpatialWorldRuntimeSnapshot> world_snapshot(
        SpatialOwnerId owner_id) const {
        std::scoped_lock lock(mutex_);
        const auto world = world_to_device_.find(owner_id);
        if (world == world_to_device_.end()) {
            return nullptr;
        }
        const auto device = device_domains_.find(world->second);
        if (device == device_domains_.end()) {
            return nullptr;
        }
        const std::optional<SpatialWorldBudgetSnapshot> budget =
            device->second.coordinator->world_snapshot(owner_id);
        if (!budget) {
            return nullptr;
        }
        return std::make_unique<SpatialWorldRuntimeSnapshot>(
            SpatialWorldRuntimeSnapshot{
                owner_id,
                world->second,
                budget->view_count,
            });
    }

    [[nodiscard]] std::unique_ptr<SpatialViewRuntimeSnapshot> view_snapshot(
        SpatialOwnerId owner_id) const {
        std::scoped_lock lock(mutex_);
        const auto view = view_to_world_.find(owner_id);
        if (view == view_to_world_.end()) {
            return nullptr;
        }
        const auto world = world_to_device_.find(view->second);
        if (world == world_to_device_.end()) {
            return nullptr;
        }
        const auto device = device_domains_.find(world->second);
        if (device == device_domains_.end()) {
            return nullptr;
        }
        const std::optional<SpatialViewBudgetSnapshot> budget =
            device->second.coordinator->view_snapshot(owner_id);
        if (!budget) {
            return nullptr;
        }
        return std::make_unique<SpatialViewRuntimeSnapshot>(
            SpatialViewRuntimeSnapshot{
                owner_id,
                view->second,
                world->second,
                *budget,
            });
    }

    [[nodiscard]] SpatialCesiumCreditBridgeResult refresh_credits() {
        std::scoped_lock lock(mutex_);
        return credit_bridge_->refresh();
    }

    [[nodiscard]] SpatialCreditSnapshot credit_snapshot() const {
        std::scoped_lock lock(mutex_);
        return credit_aggregator_.snapshot();
    }

    [[nodiscard]] SpatialCesiumCreditBridgeSnapshot credit_bridge_snapshot()
        const {
        std::scoped_lock lock(mutex_);
        return credit_bridge_->snapshot();
    }

    [[nodiscard]] std::vector<SpatialCreditEntry> credit_entries() const {
        std::scoped_lock lock(mutex_);
        return credit_aggregator_.entries();
    }

    [[nodiscard]] std::vector<SpatialCreditEvent> consume_credit_events() {
        std::scoped_lock lock(mutex_);
        return credit_aggregator_.consume_events();
    }

    mutable std::mutex mutex_;
    std::shared_ptr<CesiumAsync::ITaskProcessor> task_processor_;
    std::unique_ptr<CesiumAsync::AsyncSystem> async_system_;
    std::shared_ptr<CesiumUtility::CreditSystem> credit_system_;
    SpatialCreditAggregator credit_aggregator_;
    std::shared_ptr<SpatialCesiumCreditBridge> credit_bridge_;
    SpatialTelemetry telemetry_;
    SpatialOwnershipRegistry ownership_registry_;
    std::unordered_map<SpatialOwnerId, DeviceDomain> device_domains_;
    std::unordered_map<SpatialOwnerId, SpatialOwnerId> world_to_device_;
    std::unordered_map<SpatialOwnerId, SpatialOwnerId> view_to_world_;
    bool valid_ = false;
    bool accepting_registrations_ = false;
    bool stopping_ = false;
    bool shutdown_complete_ = false;
    std::uint64_t accessor_routers_created_ = 0;
    std::uint64_t tileset_instances_created_ = 0;
    std::uint64_t view_contexts_created_ = 0;
};

SpatialProcessServices::SpatialProcessServices(
    std::shared_ptr<CesiumAsync::ITaskProcessor> task_processor)
    : impl_(std::make_unique<Impl>(std::move(task_processor))) {}

SpatialProcessServices::~SpatialProcessServices() = default;

bool SpatialProcessServices::valid() const noexcept {
    return impl_->snapshot().valid;
}

CesiumAsync::AsyncSystem& SpatialProcessServices::async_system() noexcept {
    return *impl_->async_system_;
}

const CesiumAsync::AsyncSystem& SpatialProcessServices::async_system() const noexcept {
    return *impl_->async_system_;
}

std::shared_ptr<CesiumUtility::CreditSystem>
SpatialProcessServices::credit_system() const {
    return impl_->credit_system_;
}

SpatialCesiumCreditBridgeResult SpatialProcessServices::refresh_credits() {
    return impl_->refresh_credits();
}

SpatialCreditSnapshot SpatialProcessServices::credit_snapshot() const {
    return impl_->credit_snapshot();
}

SpatialCesiumCreditBridgeSnapshot
SpatialProcessServices::credit_bridge_snapshot() const {
    return impl_->credit_bridge_snapshot();
}

std::vector<SpatialCreditEntry> SpatialProcessServices::credit_entries() const {
    return impl_->credit_entries();
}

std::vector<SpatialCreditEvent>
SpatialProcessServices::consume_credit_events() {
    return impl_->consume_credit_events();
}

SpatialTelemetry& SpatialProcessServices::telemetry() noexcept {
    return impl_->telemetry_;
}

const SpatialTelemetry& SpatialProcessServices::telemetry() const noexcept {
    return impl_->telemetry_;
}

SpatialTelemetrySnapshot SpatialProcessServices::telemetry_snapshot() const {
    return impl_->telemetry_snapshot();
}

SpatialOwnershipRegistry& SpatialProcessServices::ownership_registry() noexcept {
    return impl_->ownership_registry_;
}

SpatialProcessServicesResult SpatialProcessServices::register_rendering_device(
    SpatialOwnerId owner_id,
    SpatialBudgetConfig config) {
    return impl_->register_rendering_device(owner_id, config);
}

SpatialProcessServicesResult SpatialProcessServices::register_world(
    SpatialOwnerId world_id,
    SpatialOwnerId device_id) {
    return impl_->register_world(world_id, device_id);
}

SpatialProcessServicesResult SpatialProcessServices::register_view(
    SpatialOwnerId view_id,
    SpatialOwnerId world_id) {
    return impl_->register_view(view_id, world_id);
}

SpatialProcessServicesResult SpatialProcessServices::remove_view(
    SpatialOwnerId view_id) {
    return impl_->remove_view(view_id);
}

SpatialProcessServicesResult SpatialProcessServices::remove_world(
    SpatialOwnerId world_id) {
    return impl_->remove_world(world_id);
}

SpatialProcessServicesResult SpatialProcessServices::remove_rendering_device(
    SpatialOwnerId owner_id) {
    return impl_->remove_rendering_device(owner_id);
}

SpatialBudgetCoordinator* SpatialProcessServices::budget_coordinator(
    SpatialOwnerId owner_id) noexcept {
    return impl_->budget_coordinator(owner_id);
}

const SpatialBudgetCoordinator* SpatialProcessServices::budget_coordinator(
    SpatialOwnerId owner_id) const noexcept {
    return impl_->budget_coordinator(owner_id);
}

std::shared_ptr<CesiumAsync::IAssetAccessor>
SpatialProcessServices::make_asset_accessor(
    const SpatialAccessorRouteConfig& config) {
    return impl_->make_asset_accessor(config);
}

std::unique_ptr<SpatialTilesetInstance>
SpatialProcessServices::make_tileset_instance(
    SpatialOwnerId world_id,
    SpatialTilesetOwnerId tileset_id,
    SpatialAdapterOwnerId composite_id,
    std::shared_ptr<CesiumAsync::IAssetAccessor> asset_accessor,
    std::shared_ptr<ISpatialFeaturePrepareAdapter> feature_adapter,
    SpatialFeatureSceneBinding scene_binding) {
    return impl_->make_tileset_instance(
        world_id,
        tileset_id,
        composite_id,
        std::move(asset_accessor),
        std::move(feature_adapter),
        std::move(scene_binding));
}

std::unique_ptr<SpatialViewContext> SpatialProcessServices::make_view_context(
    SpatialOwnerId view_id,
    std::string workspace_layout_id,
    std::string pipeline_contract_id) {
    return impl_->make_view_context(
        view_id,
        std::move(workspace_layout_id),
        std::move(pipeline_contract_id));
}

SpatialProcessServicesResult SpatialProcessServices::begin_shutdown() {
    return impl_->begin_shutdown();
}

SpatialProcessServicesResult SpatialProcessServices::finish_shutdown() {
    return impl_->finish_shutdown();
}

SpatialProcessServicesSnapshot SpatialProcessServices::snapshot() const {
    return impl_->snapshot();
}

std::vector<SpatialOwnerId> SpatialProcessServices::world_ids() const {
    return impl_->world_ids();
}

std::unique_ptr<SpatialDeviceRuntimeSnapshot>
SpatialProcessServices::device_snapshot(SpatialOwnerId owner_id) const {
    return impl_->device_snapshot(owner_id);
}

std::unique_ptr<SpatialWorldRuntimeSnapshot>
SpatialProcessServices::world_snapshot(SpatialOwnerId owner_id) const {
    return impl_->world_snapshot(owner_id);
}

std::unique_ptr<SpatialViewRuntimeSnapshot>
SpatialProcessServices::view_snapshot(SpatialOwnerId owner_id) const {
    return impl_->view_snapshot(owner_id);
}

const SpatialProcessServicesIdentity&
spatial_process_services_identity() noexcept {
    static constexpr SpatialProcessServicesIdentity identity{
        GDSPATIAL_CORE_PROCESS_SERVICE_ID,
        true,
        true,
        true,
        true,
        true,
        true,
        true,
        true,
        false,
        false,
    };
    return identity;
}

std::string_view spatial_process_services_result_name(
    SpatialProcessServicesResult result) noexcept {
    switch (result) {
    case SpatialProcessServicesResult::registered:
        return "REGISTERED";
    case SpatialProcessServicesResult::already_registered:
        return "ALREADY_REGISTERED";
    case SpatialProcessServicesResult::removed:
        return "REMOVED";
    case SpatialProcessServicesResult::shutdown_started:
        return "SHUTDOWN_STARTED";
    case SpatialProcessServicesResult::already_stopping:
        return "ALREADY_STOPPING";
    case SpatialProcessServicesResult::shutdown_complete:
        return "SHUTDOWN_COMPLETE";
    case SpatialProcessServicesResult::invalid_configuration:
        return "INVALID_CONFIGURATION";
    case SpatialProcessServicesResult::invalid_owner:
        return "INVALID_OWNER";
    case SpatialProcessServicesResult::not_found:
        return "NOT_FOUND";
    case SpatialProcessServicesResult::identity_conflict:
        return "IDENTITY_CONFLICT";
    case SpatialProcessServicesResult::live_children:
        return "LIVE_CHILDREN";
    case SpatialProcessServicesResult::admission_closed:
        return "ADMISSION_CLOSED";
    case SpatialProcessServicesResult::backend_configuration_invalid:
        return "BACKEND_CONFIGURATION_INVALID";
    case SpatialProcessServicesResult::ownership_failure:
        return "OWNERSHIP_FAILURE";
    case SpatialProcessServicesResult::budget_failure:
        return "BUDGET_FAILURE";
    case SpatialProcessServicesResult::drain_pending:
        return "DRAIN_PENDING";
    }
    return "INVALID_PROCESS_SERVICES_RESULT";
}

} // namespace gdspatial
