#include <gdspatial/core/spatial_composite_prepare_renderer_resources.h>

#include <Cesium3DTilesSelection/TileLoadResult.h>
#include <CesiumAsync/AsyncSystem.h>
#include <CesiumGltf/Model.h>

#include <utility>

namespace gdspatial {

SpatialCompositePrepareRendererResources::
    SpatialCompositePrepareRendererResources(
        SpatialTilesetOwnerId tileset_owner_id,
        SpatialAdapterOwnerId composite_owner_id,
        std::shared_ptr<ISpatialFeaturePrepareAdapter> feature_adapter)
    : tileset_owner_id_(tileset_owner_id),
      composite_owner_id_(composite_owner_id),
      feature_adapter_(std::move(feature_adapter)) {}

CesiumAsync::Future<Cesium3DTilesSelection::TileLoadResultAndRenderResources>
SpatialCompositePrepareRendererResources::prepareInLoadThread(
    const CesiumAsync::AsyncSystem& async_system,
    Cesium3DTilesSelection::TileLoadResult&& tile_load_result,
    const glm::dmat4& transform,
    const std::any& renderer_options) {
    load_thread_calls_.fetch_add(1, std::memory_order_relaxed);

    if (std::holds_alternative<CesiumGltf::Model>(
            tile_load_result.contentKind)) {
        if (feature_adapter_) {
            return feature_adapter_->prepareInLoadThread(
                async_system,
                std::move(tile_load_result),
                transform,
                renderer_options);
        }
        // A model is not render-ready until an edition-owned feature adapter
        // has converted and uploaded it. No such owner is registered in the
        // renderer-neutral Core batch, so fail the Cesium load result closed.
        tile_load_result.state =
            Cesium3DTilesSelection::TileLoadResultState::Failed;
        missing_feature_failures_.fetch_add(1, std::memory_order_relaxed);
    }

    return async_system.createResolvedFuture(
        Cesium3DTilesSelection::TileLoadResultAndRenderResources{
            .result = std::move(tile_load_result),
            .pRenderResources = nullptr,
        });
}

void* SpatialCompositePrepareRendererResources::prepareInMainThread(
    Cesium3DTilesSelection::Tile& tile,
    void* load_thread_result) {
    (void)tile;
    (void)load_thread_result;
    main_thread_calls_.fetch_add(1, std::memory_order_relaxed);
    return feature_adapter_
        ? feature_adapter_->prepareInMainThread(tile, load_thread_result)
        : nullptr;
}

void SpatialCompositePrepareRendererResources::free(
    Cesium3DTilesSelection::Tile& tile,
    void* load_thread_result,
    void* main_thread_result) noexcept {
    (void)tile;
    (void)load_thread_result;
    (void)main_thread_result;
    free_calls_.fetch_add(1, std::memory_order_relaxed);
    if (feature_adapter_) {
        feature_adapter_->free(
            tile,
            load_thread_result,
            main_thread_result);
    }
}

void* SpatialCompositePrepareRendererResources::prepareRasterInLoadThread(
    CesiumImage::ImageAsset& image,
    const std::any& renderer_options) {
    (void)image;
    (void)renderer_options;
    deferred_raster_rejections_.fetch_add(1, std::memory_order_relaxed);
    return nullptr;
}

void* SpatialCompositePrepareRendererResources::prepareRasterInMainThread(
    CesiumRasterOverlays::RasterOverlayTile& raster_tile,
    void* load_thread_result) {
    (void)raster_tile;
    (void)load_thread_result;
    return nullptr;
}

void SpatialCompositePrepareRendererResources::freeRaster(
    const CesiumRasterOverlays::RasterOverlayTile& raster_tile,
    void* load_thread_result,
    void* main_thread_result) noexcept {
    (void)raster_tile;
    (void)load_thread_result;
    (void)main_thread_result;
}

void SpatialCompositePrepareRendererResources::attachRasterInMainThread(
    const Cesium3DTilesSelection::Tile& tile,
    std::int32_t overlay_texture_coordinate_id,
    const CesiumRasterOverlays::RasterOverlayTile& raster_tile,
    void* main_thread_renderer_resources,
    const glm::dvec2& translation,
    const glm::dvec2& scale) {
    (void)tile;
    (void)overlay_texture_coordinate_id;
    (void)raster_tile;
    (void)main_thread_renderer_resources;
    (void)translation;
    (void)scale;
    deferred_raster_rejections_.fetch_add(1, std::memory_order_relaxed);
}

void SpatialCompositePrepareRendererResources::detachRasterInMainThread(
    const Cesium3DTilesSelection::Tile& tile,
    std::int32_t overlay_texture_coordinate_id,
    const CesiumRasterOverlays::RasterOverlayTile& raster_tile,
    void* main_thread_renderer_resources) noexcept {
    (void)tile;
    (void)overlay_texture_coordinate_id;
    (void)raster_tile;
    (void)main_thread_renderer_resources;
}

SpatialCompositePrepareSnapshot
SpatialCompositePrepareRendererResources::snapshot() const noexcept {
    const SpatialFeaturePrepareSnapshot feature_snapshot =
        feature_adapter_ ? feature_adapter_->snapshot()
                         : SpatialFeaturePrepareSnapshot{};
    return {
        tileset_owner_id_,
        composite_owner_id_,
        load_thread_calls_.load(std::memory_order_relaxed),
        main_thread_calls_.load(std::memory_order_relaxed),
        free_calls_.load(std::memory_order_relaxed),
        missing_feature_failures_.load(std::memory_order_relaxed),
        deferred_raster_rejections_.load(std::memory_order_relaxed),
        feature_snapshot.live_renderer_resources,
    };
}

const SpatialCompositePrepareIdentity&
spatial_composite_prepare_identity() noexcept {
    static constexpr SpatialCompositePrepareIdentity identity{
        "gdspatial.core.composite_prepare_renderer_resources.internal.v1",
        true,
        false,
        true,
        false,
    };
    return identity;
}

} // namespace gdspatial
