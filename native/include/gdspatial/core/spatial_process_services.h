#pragma once

#include <gdspatial/core/godot_http_asset_accessor.h>
#include <gdspatial/core/spatial_budget_coordinator.h>
#include <gdspatial/core/spatial_cesium_credit_bridge.h>
#include <gdspatial/core/spatial_credit_aggregator.h>
#include <gdspatial/core/spatial_feature_prepare_contract.h>
#include <gdspatial/core/spatial_ownership_registry.h>
#include <gdspatial/core/spatial_telemetry.h>
#include <gdspatial/core/spatial_tileset_lifecycle.h>
#include <gdspatial/core/spatial_view_context.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace CesiumAsync {
class AsyncSystem;
class IAssetAccessor;
class ITaskProcessor;
} // namespace CesiumAsync

namespace CesiumUtility {
class CreditSystem;
} // namespace CesiumUtility

namespace gdspatial {

class ISpatialFeaturePrepareAdapter;
class SpatialTilesetInstance;
enum class SpatialProcessServicesResult : std::uint8_t {
    registered,
    already_registered,
    removed,
    shutdown_started,
    already_stopping,
    shutdown_complete,
    invalid_configuration,
    invalid_owner,
    not_found,
    identity_conflict,
    live_children,
    admission_closed,
    backend_configuration_invalid,
    ownership_failure,
    budget_failure,
    drain_pending,
};

struct SpatialAccessorRouteConfig final {
    bool enable_project_res = false;
    std::string declared_project_root_uri;
    bool enable_remote_https = false;
    GodotHttpAssetAccessorOptions remote_options;
};

struct SpatialDeviceRuntimeSnapshot final {
    SpatialOwnerId rendering_device_owner_id = 0;
    SpatialBudgetConfig budget_config;
    std::uint64_t registered_worlds = 0;
    SpatialBudgetSnapshot budget;
};

struct SpatialWorldRuntimeSnapshot final {
    SpatialOwnerId world_owner_id = 0;
    SpatialOwnerId rendering_device_owner_id = 0;
    std::uint64_t registered_views = 0;
};

struct SpatialViewRuntimeSnapshot final {
    SpatialOwnerId view_owner_id = 0;
    SpatialOwnerId world_owner_id = 0;
    SpatialOwnerId rendering_device_owner_id = 0;
    SpatialViewBudgetSnapshot budget;
};

struct SpatialProcessServicesSnapshot final {
    bool valid = false;
    bool accepting_registrations = false;
    bool stopping = false;
    bool shutdown_complete = false;
    std::uint64_t rendering_device_domains = 0;
    std::uint64_t world_runtimes = 0;
    std::uint64_t live_tilesets = 0;
    std::uint64_t live_views = 0;
    std::uint64_t accessor_routers_created = 0;
    std::uint64_t tileset_instances_created = 0;
    std::uint64_t view_contexts_created = 0;
    std::uint64_t credit_owner_sets = 0;
    std::uint64_t unique_credits = 0;
    std::uint64_t credit_refreshes = 0;
};

struct SpatialProcessServicesIdentity final {
    std::string_view id;
    bool one_per_process;
    bool async_system_shared;
    bool credit_system_shared;
    bool credit_aggregation_shared;
    bool telemetry_shared;
    bool accessor_policy_shared;
    bool one_budget_domain_per_rendering_device;
    bool one_runtime_per_world_and_device;
    bool owns_tileset_selection;
    bool owns_feature_device_allocations;
};

// Internal process owner. It binds process-wide Cesium services to explicit
// device/world identities while leaving feature allocations and per-tileset
// selection with their designated owners. Registration, removal, factory and
// raw-pointer access are main-thread-only; returned coordinator pointers remain
// valid until their device domain is removed on that same thread.
class SpatialProcessServices final {
public:
    explicit SpatialProcessServices(
        std::shared_ptr<CesiumAsync::ITaskProcessor> task_processor);
    ~SpatialProcessServices();

    SpatialProcessServices(const SpatialProcessServices&) = delete;
    SpatialProcessServices& operator=(const SpatialProcessServices&) = delete;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] CesiumAsync::AsyncSystem& async_system() noexcept;
    [[nodiscard]] const CesiumAsync::AsyncSystem& async_system() const noexcept;
    [[nodiscard]] std::shared_ptr<CesiumUtility::CreditSystem> credit_system() const;
    [[nodiscard]] SpatialCesiumCreditBridgeResult refresh_credits();
    [[nodiscard]] SpatialCreditSnapshot credit_snapshot() const;
    [[nodiscard]] SpatialCesiumCreditBridgeSnapshot credit_bridge_snapshot() const;
    [[nodiscard]] std::vector<SpatialCreditEntry> credit_entries() const;
    [[nodiscard]] std::vector<SpatialCreditEvent> consume_credit_events();
    [[nodiscard]] SpatialTelemetry& telemetry() noexcept;
    [[nodiscard]] const SpatialTelemetry& telemetry() const noexcept;
    [[nodiscard]] SpatialTelemetrySnapshot telemetry_snapshot() const;
    [[nodiscard]] SpatialOwnershipRegistry& ownership_registry() noexcept;

    [[nodiscard]] SpatialProcessServicesResult register_rendering_device(
        SpatialOwnerId rendering_device_owner_id,
        SpatialBudgetConfig budget_config);
    [[nodiscard]] SpatialProcessServicesResult register_world(
        SpatialOwnerId world_owner_id,
        SpatialOwnerId rendering_device_owner_id);
    [[nodiscard]] SpatialProcessServicesResult register_view(
        SpatialOwnerId view_owner_id,
        SpatialOwnerId world_owner_id);
    [[nodiscard]] SpatialProcessServicesResult remove_view(
        SpatialOwnerId view_owner_id);
    [[nodiscard]] SpatialProcessServicesResult remove_world(
        SpatialOwnerId world_owner_id);
    [[nodiscard]] SpatialProcessServicesResult remove_rendering_device(
        SpatialOwnerId rendering_device_owner_id);

    [[nodiscard]] SpatialBudgetCoordinator* budget_coordinator(
        SpatialOwnerId rendering_device_owner_id) noexcept;
    [[nodiscard]] const SpatialBudgetCoordinator* budget_coordinator(
        SpatialOwnerId rendering_device_owner_id) const noexcept;
    [[nodiscard]] std::shared_ptr<CesiumAsync::IAssetAccessor>
    make_asset_accessor(const SpatialAccessorRouteConfig& config);
    [[nodiscard]] std::unique_ptr<SpatialTilesetInstance> make_tileset_instance(
        SpatialOwnerId world_owner_id,
        SpatialTilesetOwnerId tileset_owner_id,
        SpatialAdapterOwnerId composite_owner_id,
        std::shared_ptr<CesiumAsync::IAssetAccessor> asset_accessor,
        std::shared_ptr<ISpatialFeaturePrepareAdapter> feature_adapter = {},
        SpatialFeatureSceneBinding scene_binding = {});
    [[nodiscard]] std::unique_ptr<SpatialViewContext> make_view_context(
        SpatialOwnerId view_owner_id,
        std::string workspace_layout_id,
        std::string pipeline_contract_id);

    [[nodiscard]] SpatialProcessServicesResult begin_shutdown();
    [[nodiscard]] SpatialProcessServicesResult finish_shutdown();
    [[nodiscard]] SpatialProcessServicesSnapshot snapshot() const;
    [[nodiscard]] std::vector<SpatialOwnerId> world_ids() const;
    [[nodiscard]] std::unique_ptr<SpatialDeviceRuntimeSnapshot> device_snapshot(
        SpatialOwnerId rendering_device_owner_id) const;
    [[nodiscard]] std::unique_ptr<SpatialWorldRuntimeSnapshot> world_snapshot(
        SpatialOwnerId world_owner_id) const;
    [[nodiscard]] std::unique_ptr<SpatialViewRuntimeSnapshot> view_snapshot(
        SpatialOwnerId view_owner_id) const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] const SpatialProcessServicesIdentity&
spatial_process_services_identity() noexcept;

[[nodiscard]] std::string_view spatial_process_services_result_name(
    SpatialProcessServicesResult result) noexcept;

} // namespace gdspatial
