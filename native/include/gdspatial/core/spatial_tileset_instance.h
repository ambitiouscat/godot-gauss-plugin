#pragma once

#include <gdspatial/core/cesium_selected_set_adapter.h>
#include <gdspatial/core/spatial_budget_coordinator.h>
#include <gdspatial/core/spatial_feature_prepare_contract.h>
#include <gdspatial/core/spatial_ownership_registry.h>
#include <gdspatial/core/spatial_tileset_lifecycle.h>
#include <gdspatial/core/spatial_tileset_work_ledger.h>

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace CesiumAsync {
class AsyncSystem;
class IAssetAccessor;
} // namespace CesiumAsync

namespace CesiumUtility {
class CreditSystem;
} // namespace CesiumUtility

namespace Cesium3DTilesSelection {
class ViewState;
} // namespace Cesium3DTilesSelection

namespace gdspatial {

class ISpatialFeaturePrepareAdapter;
class SpatialCesiumCreditBridge;

enum class SpatialTilesetSourceKind : std::uint8_t {
    none,
    project_res,
    remote_https,
};

enum class SpatialTilesetInstanceResult : std::uint8_t {
    accepted,
    root_ready,
    unload_started,
    unloaded,
    pending,
    already_in_state,
    invalid_configuration,
    invalid_source,
    invalid_state,
    ownership_denied,
    cesium_failure,
    drain_failure,
};

struct SpatialTilesetInstanceSnapshot final {
    SpatialTilesetOwnerId tileset_owner_id = 0;
    SpatialOwnerId world_owner_id = 0;
    SpatialAdapterOwnerId composite_owner_id = 0;
    SpatialTilesetSourceKind source_kind = SpatialTilesetSourceKind::none;
    SpatialTilesetLifecycleSnapshot lifecycle;
    SpatialTilesetWorkSnapshot work;
    bool ownership_registered = false;
    bool cesium_tileset_live = false;
    bool composite_prepare_owner_live = false;
    bool root_event_observed = false;
    bool root_available = false;
    bool destruction_pending = false;
    bool budget_options_applied = false;
    bool credit_source_registered = false;
    std::uint64_t cesium_tilesets_created = 0;
    std::uint64_t cesium_tilesets_destroyed = 0;
    std::uint64_t composite_load_thread_calls = 0;
    std::uint64_t composite_main_thread_calls = 0;
    std::uint64_t composite_free_calls = 0;
    std::uint64_t missing_feature_failures = 0;
    std::uint64_t load_failures = 0;
    std::uint64_t last_view_frame = 0;
    SpatialCesiumAdapterResult last_view_update_result =
        SpatialCesiumAdapterResult::invalid_view_update;
    std::uint64_t last_view_selected_content = 0;
    std::uint64_t last_view_fading_content = 0;
    std::uint64_t view_update_exceptions = 0;
    std::uint64_t cesium_tree_tile_count = 0;
    std::uint64_t cesium_tree_leaf_count = 0;
    std::uint64_t cesium_tree_maximum_depth = 0;
    std::uint64_t cesium_root_child_count = 0;
    std::uint64_t cesium_loaded_tile_count = 0;
    std::uint64_t cesium_total_data_bytes = 0;
    double cesium_view_position_x = 0.0;
    double cesium_view_position_y = 0.0;
    double cesium_view_position_z = 0.0;
    double cesium_view_direction_x = 0.0;
    double cesium_view_direction_y = 0.0;
    double cesium_view_direction_z = 0.0;
    double cesium_viewport_width = 0.0;
    double cesium_viewport_height = 0.0;
    double cesium_selected_minimum_sse = 0.0;
    double cesium_selected_maximum_sse = 0.0;
    std::uint64_t cesium_tiles_visited = 0;
    SpatialReadinessSnapshot readiness;
    SpatialCesiumAdapterSnapshot selection;
    SpatialFeaturePrepareSnapshot feature_prepare;
    bool gaussian_quality_governor_enabled = false;
    bool gaussian_quality_interactive = false;
    std::uint64_t gaussian_camera_generation = 0;
    double gaussian_effective_maximum_screen_space_error = 0.0;
    double gaussian_effective_render_scale = 0.0;
    double gaussian_settle_elapsed_seconds = 0.0;
    bool gaussian_enhancement_enabled = false;
    bool tile_occlusion_proxy_pool_attached = false;
    bool cesium_enable_occlusion_culling = false;
    bool cesium_delay_refinement_for_occlusion = false;
};

struct SpatialTilesetInstanceIdentity final {
    std::string_view id;
    bool public_classdb_api;
    bool explicit_load_only;
    bool owns_exactly_one_cesium_tileset;
    bool owns_exactly_one_composite_prepare_owner;
    bool owns_process_services;
    bool owns_refinement_algorithm;
    bool owns_decoded_tile_lru;
    bool missing_feature_fails_closed;
};

// Main-thread owner for one production Cesium Tileset. Process-scoped async,
// asset-access and credit services are injected and must outlive the instance.
// Construction performs no I/O; request_load is the only load entry point.
class SpatialTilesetInstance final {
public:
    SpatialTilesetInstance(
        SpatialOwnershipRegistry& ownership_registry,
        SpatialTilesetOwnerId tileset_owner_id,
        SpatialOwnerId world_owner_id,
        SpatialAdapterOwnerId composite_owner_id,
        const CesiumAsync::AsyncSystem& async_system,
        std::shared_ptr<CesiumAsync::IAssetAccessor> asset_accessor,
        std::shared_ptr<CesiumUtility::CreditSystem> credit_system,
        std::shared_ptr<SpatialCesiumCreditBridge> credit_bridge,
        SpatialBudgetConfig budget_config,
        SpatialBudgetCoordinator* budget_coordinator = nullptr,
        std::shared_ptr<ISpatialFeaturePrepareAdapter> feature_adapter = {},
        SpatialFeatureSceneBinding scene_binding = {});
    ~SpatialTilesetInstance();

    SpatialTilesetInstance(const SpatialTilesetInstance&) = delete;
    SpatialTilesetInstance& operator=(const SpatialTilesetInstance&) = delete;

    [[nodiscard]] SpatialTilesetInstanceResult request_load(
        std::string_view source_uri);
    [[nodiscard]] SpatialTilesetInstanceResult pump_main_thread();
    [[nodiscard]] SpatialTilesetInstanceResult pause_streaming();
    [[nodiscard]] SpatialTilesetInstanceResult resume_streaming();
    [[nodiscard]] SpatialCesiumAdapterResult update_view_realtime(
        const Cesium3DTilesSelection::ViewState& view);
    [[nodiscard]] SpatialCesiumAdapterResult update_views_realtime(
        const std::vector<Cesium3DTilesSelection::ViewState>& views);
    [[nodiscard]] SpatialCesiumAdapterResult update_view_offline(
        const Cesium3DTilesSelection::ViewState& view);
    [[nodiscard]] SpatialCesiumAdapterResult update_views_offline(
        const std::vector<Cesium3DTilesSelection::ViewState>& views);
    [[nodiscard]] SpatialReadinessResult commit_readiness_at_frame_boundary();
    [[nodiscard]] SpatialTilesetInstanceResult begin_unload();
    [[nodiscard]] SpatialTilesetInstanceSnapshot snapshot() const;
    [[nodiscard]] std::vector<SpatialTilesetEvent> consume_events();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] const SpatialTilesetInstanceIdentity&
spatial_tileset_instance_identity() noexcept;

[[nodiscard]] std::string_view spatial_tileset_instance_result_name(
    SpatialTilesetInstanceResult result) noexcept;

} // namespace gdspatial
