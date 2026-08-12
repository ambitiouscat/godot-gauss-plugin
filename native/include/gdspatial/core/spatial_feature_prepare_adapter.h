#pragma once

#include <gdspatial/core/cesium_selected_set_adapter.h>
#include <gdspatial/core/spatial_budget_coordinator.h>
#include <gdspatial/core/spatial_feature_prepare_contract.h>
#include <gdspatial/core/spatial_tileset_work_ledger.h>

#include <Cesium3DTilesSelection/IPrepareRendererResources.h>

#include <any>
#include <memory>
#include <string_view>

namespace CesiumAsync {
class IAssetAccessor;
}

namespace Cesium3DTilesSelection {
struct TilesetOptions;
class ViewUpdateResult;
}

namespace gdspatial {

// Internal model-content owner injected into the one per-tileset composite.
// Core supplies ownership, generation, readiness, work-ledger and budget
// authorities, while the adapter owns its feature payload and render-thread
// resources. No implementation is registered by the renderer-neutral Core.
class ISpatialFeaturePrepareAdapter {
public:
    virtual ~ISpatialFeaturePrepareAdapter() = default;

    [[nodiscard]] virtual SpatialAdapterOwnerId adapter_owner_id() const noexcept = 0;
    [[nodiscard]] virtual bool bind_context(
        const SpatialFeaturePrepareContext& context) = 0;

    // Optional per-feature source decoration. The adapter may wrap the one
    // Core accessor and attach immutable renderer options, but may not create
    // a scheduler, cache, cancellation domain, or second content pipeline.
    [[nodiscard]] virtual bool configure_tileset_source(
        std::string_view source_uri,
        std::shared_ptr<CesiumAsync::IAssetAccessor>& asset_accessor,
        std::any& renderer_options) {
        (void)source_uri;
        (void)asset_accessor;
        (void)renderer_options;
        return true;
    }
    [[nodiscard]] virtual bool configure_tileset_options(
        Cesium3DTilesSelection::TilesetOptions& options) {
        (void)options;
        return true;
    }

    virtual void begin_shutdown(SpatialGeneration tileset_generation) noexcept = 0;
    [[nodiscard]] virtual bool release_context() noexcept = 0;

    virtual CesiumAsync::Future<
        Cesium3DTilesSelection::TileLoadResultAndRenderResources>
    prepareInLoadThread(
        const CesiumAsync::AsyncSystem& async_system,
        Cesium3DTilesSelection::TileLoadResult&& tile_load_result,
        const glm::dmat4& transform,
        const std::any& renderer_options) = 0;

    virtual void* prepareInMainThread(
        Cesium3DTilesSelection::Tile& tile,
        void* load_thread_result) = 0;

    virtual void free(
        Cesium3DTilesSelection::Tile& tile,
        void* load_thread_result,
        void* main_thread_result) noexcept = 0;

    // Cesium may finish a worker payload after the camera has already moved.
    // The main-thread prepare callback therefore only transfers ownership to
    // Cesium. This hook is the authoritative point where a feature adapter may
    // activate renderer resources for Tiles that Cesium selected in the
    // current ViewUpdateResult. A false result is a content-attempt failure,
    // not a Core/runtime failure; callers must retain the usable ancestor.
    [[nodiscard]] virtual bool synchronize_selected_set(
        const Cesium3DTilesSelection::ViewUpdateResult&
            view_update) noexcept {
        (void)view_update;
        return true;
    }

    // Main-thread hook for visibility publication and georeference/origin
    // refresh. Renderer-neutral adapters may keep the default no-op.
    [[nodiscard]] virtual bool refresh_scene_binding() noexcept {
        return true;
    }

    // Cesium remains the only selection/refinement authority. When one
    // member of its current replacement attempt enters a terminal content
    // failure, Core reports that fact to the feature owner so an atomic
    // renderer can reject the whole attempt instead of publishing the
    // surviving subset. Renderer-neutral adapters may keep the default
    // no-op behavior.
    virtual void fail_current_selected_set(
        SpatialGeneration selection_generation) noexcept {
        (void)selection_generation;
    }

    [[nodiscard]] virtual SpatialFeaturePrepareSnapshot snapshot() const noexcept = 0;
};

} // namespace gdspatial
