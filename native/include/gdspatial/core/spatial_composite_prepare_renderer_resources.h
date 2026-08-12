#pragma once

#include <gdspatial/core/spatial_feature_prepare_adapter.h>
#include <gdspatial/core/spatial_tileset_lifecycle.h>

#include <Cesium3DTilesSelection/IPrepareRendererResources.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

namespace gdspatial {

struct SpatialCompositePrepareSnapshot final {
    SpatialTilesetOwnerId tileset_owner_id = 0;
    SpatialAdapterOwnerId composite_owner_id = 0;
    std::uint64_t load_thread_calls = 0;
    std::uint64_t main_thread_calls = 0;
    std::uint64_t free_calls = 0;
    std::uint64_t missing_feature_failures = 0;
    std::uint64_t deferred_raster_rejections = 0;
    std::uint64_t live_renderer_resources = 0;
};

struct SpatialCompositePrepareIdentity final {
    std::string_view id;
    bool one_owner_per_tileset;
    bool owns_feature_payloads;
    bool missing_feature_fails_closed;
    bool raster_overlays_supported;
};

// This is the sole Cesium prepare owner for one tileset instance. Concrete
// Gaussian and Mesh prepare owners are registered by downstream feature
// changes; until then, model content fails closed instead of becoming ready.
class SpatialCompositePrepareRendererResources final
    : public Cesium3DTilesSelection::IPrepareRendererResources {
public:
    SpatialCompositePrepareRendererResources(
        SpatialTilesetOwnerId tileset_owner_id,
        SpatialAdapterOwnerId composite_owner_id,
        std::shared_ptr<ISpatialFeaturePrepareAdapter> feature_adapter = {});

    CesiumAsync::Future<Cesium3DTilesSelection::TileLoadResultAndRenderResources>
    prepareInLoadThread(
        const CesiumAsync::AsyncSystem& async_system,
        Cesium3DTilesSelection::TileLoadResult&& tile_load_result,
        const glm::dmat4& transform,
        const std::any& renderer_options) override;

    void* prepareInMainThread(
        Cesium3DTilesSelection::Tile& tile,
        void* load_thread_result) override;

    void free(
        Cesium3DTilesSelection::Tile& tile,
        void* load_thread_result,
        void* main_thread_result) noexcept override;

    void* prepareRasterInLoadThread(
        CesiumImage::ImageAsset& image,
        const std::any& renderer_options) override;

    void* prepareRasterInMainThread(
        CesiumRasterOverlays::RasterOverlayTile& raster_tile,
        void* load_thread_result) override;

    void freeRaster(
        const CesiumRasterOverlays::RasterOverlayTile& raster_tile,
        void* load_thread_result,
        void* main_thread_result) noexcept override;

    void attachRasterInMainThread(
        const Cesium3DTilesSelection::Tile& tile,
        std::int32_t overlay_texture_coordinate_id,
        const CesiumRasterOverlays::RasterOverlayTile& raster_tile,
        void* main_thread_renderer_resources,
        const glm::dvec2& translation,
        const glm::dvec2& scale) override;

    void detachRasterInMainThread(
        const Cesium3DTilesSelection::Tile& tile,
        std::int32_t overlay_texture_coordinate_id,
        const CesiumRasterOverlays::RasterOverlayTile& raster_tile,
        void* main_thread_renderer_resources) noexcept override;

    [[nodiscard]] SpatialCompositePrepareSnapshot snapshot() const noexcept;

private:
    SpatialTilesetOwnerId tileset_owner_id_ = 0;
    SpatialAdapterOwnerId composite_owner_id_ = 0;
    std::atomic<std::uint64_t> load_thread_calls_{0};
    std::atomic<std::uint64_t> main_thread_calls_{0};
    std::atomic<std::uint64_t> free_calls_{0};
    std::atomic<std::uint64_t> missing_feature_failures_{0};
    std::atomic<std::uint64_t> deferred_raster_rejections_{0};
    std::shared_ptr<ISpatialFeaturePrepareAdapter> feature_adapter_;
};

[[nodiscard]] const SpatialCompositePrepareIdentity&
spatial_composite_prepare_identity() noexcept;

} // namespace gdspatial
