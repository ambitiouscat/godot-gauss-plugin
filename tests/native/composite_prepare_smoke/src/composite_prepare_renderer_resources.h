#pragma once

#include <Cesium3DTilesSelection/IPrepareRendererResources.h>
#include <gdspatial/experimental/gaussian_attribute_view.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace gdgs::bridge_spike {

struct GaussianConverterTrace {
  bool valid = false;
  uint64_t sourceBytes = 0;
  uint64_t sourceSpanAcquisitions = 0;
  uint64_t headerBytesRead = 0;
  uint64_t sourcePayloadBytesRead = 0;
  uint64_t scalarReadOperations = 0;
  uint64_t scalarCopyBytes = 0;
  uint64_t wholePayloadCopyCount = 0;
  uint64_t modelOutputBytes = 0;
  uint64_t modelOutputWriteOperations = 0;
  uint64_t modelOutputWriteBytes = 0;
  uint64_t modelOutputAllocationCount = 0;
  uint64_t modelMoveCount = 0;
  uint64_t modelMetadataBytesEstimate = 0;
  uint64_t modelOwnedBytesEstimate = 0;
  uint64_t peakOwnedBytesEstimate = 0;
  uint64_t peakReferencedBytesEstimate = 0;
};

struct GaussianPrepareTelemetry {
  bool valid = false;
  GaussianConverterTrace converter;
  uint64_t factoryOwnerCopyCount = 0;
  uint64_t factoryOwnerCopyBytes = 0;
  uint64_t factoryDescriptorMetadataBytesEstimate = 0;
  uint64_t copyPhaseCount = 0;
  uint64_t observedCopyOperationCount = 0;
  uint64_t observedCopyBytes = 0;
  uint64_t factoryPeakOwnedBytesEstimate = 0;
  uint64_t factoryPeakReferencedBytesEstimate = 0;
  uint64_t endToEndPeakReferencedBytesEstimate = 0;
  bool zeroCopyProven = false;
  bool zeroCopyClaimed = false;
};

struct CompositePrepareOptions {
  uint64_t generation = 0;
  std::string sourceIdentity;
  std::string transformContractId =
      "gdspatial.composed-content-to-world.v1";
  GaussianConverterTrace converterTrace;
  bool claimZeroCopy = false;
};

struct PreparedPayloadSnapshot {
  bool valid = false;
  std::string ownerToken;
  std::string stage;
  uint64_t generation = 0;
  uint64_t primitiveCount = 0;
  uint64_t elementCount = 0;
  uint64_t sourcePayloadBytes = 0;
  uint64_t rendererPayloadBytes = 0;
  bool hasGaussianAttributeView = false;
  uint32_t attributeSchemaVersion = 0;
  uint32_t attributeLayoutVersion = 0;
  std::string attributeSourceIdentity;
  std::string attributeOwnerIdentity;
  uint64_t attributeStorageBytes = 0;
  uint64_t attributeCount = 0;
  std::array<double, 3> attributeAabbMin{};
  std::array<double, 3> attributeAabbMax{};
  GaussianPrepareTelemetry gaussianTelemetry;
};

struct CompositePrepareCounters {
  uint64_t loadCalls = 0;
  uint64_t mainCalls = 0;
  uint64_t renderCalls = 0;
  uint64_t loadFrees = 0;
  uint64_t mainFrees = 0;
  uint64_t renderFrees = 0;
  uint64_t failures = 0;
  uint64_t livePayloads = 0;
};

class CompositePrepareRendererResources final
    : public Cesium3DTilesSelection::IPrepareRendererResources {
public:
  CompositePrepareRendererResources();
  ~CompositePrepareRendererResources() override;

  CesiumAsync::Future<
      Cesium3DTilesSelection::TileLoadResultAndRenderResources>
  prepareInLoadThread(
      const CesiumAsync::AsyncSystem& asyncSystem,
      Cesium3DTilesSelection::TileLoadResult&& tileLoadResult,
      const glm::dmat4& transform,
      const std::any& rendererOptions) override;

  void* prepareInMainThread(
      Cesium3DTilesSelection::Tile& tile,
      void* pLoadThreadResult) override;

  void free(
      Cesium3DTilesSelection::Tile& tile,
      void* pLoadThreadResult,
      void* pMainThreadResult) noexcept override;

  void* prepareRasterInLoadThread(
      CesiumImage::ImageAsset& image,
      const std::any& rendererOptions) override;

  void* prepareRasterInMainThread(
      CesiumRasterOverlays::RasterOverlayTile& rasterTile,
      void* pLoadThreadResult) override;

  void freeRaster(
      const CesiumRasterOverlays::RasterOverlayTile& rasterTile,
      void* pLoadThreadResult,
      void* pMainThreadResult) noexcept override;

  void attachRasterInMainThread(
      const Cesium3DTilesSelection::Tile& tile,
      int32_t overlayTextureCoordinateID,
      const CesiumRasterOverlays::RasterOverlayTile& rasterTile,
      void* pMainThreadRendererResources,
      const glm::dvec2& translation,
      const glm::dvec2& scale) override;

  void detachRasterInMainThread(
      const Cesium3DTilesSelection::Tile& tile,
      int32_t overlayTextureCoordinateID,
      const CesiumRasterOverlays::RasterOverlayTile& rasterTile,
      void* pMainThreadRendererResources) noexcept override;

  // These hooks exercise the exact implementation without constructing a
  // Cesium Tile. The production-shaped virtual entry points delegate to the
  // same internals; full Tileset integration remains a later DG-4 gate.
  void* prepareInMainThreadForTest(void* pLoadThreadResult);
  bool prepareInRenderThreadForTest(void* pMainThreadResult);
  void freeForTest(
      void* pLoadThreadResult,
      void* pMainThreadResult) noexcept;

  PreparedPayloadSnapshot snapshot(void* pPayload) const;
  std::weak_ptr<const gdspatial::experimental::GaussianAttributeView>
  gaussianAttributeViewForTest(void* pPayload) const;
  CompositePrepareCounters counters() const noexcept;
  std::string lastError() const;
  std::string lastErrorOwner() const;
  void beginShutdown() noexcept;
  bool isAcceptingWork() const noexcept;

private:
  struct Factory;
  struct Payload;

  void* prepareInMainThreadInternal(void* pLoadThreadResult);
  void freeInternal(
      void* pLoadThreadResult,
      void* pMainThreadResult) noexcept;
  void setError(std::string error, std::string ownerToken = {});

  std::vector<std::unique_ptr<Factory>> _factories;
  std::atomic<bool> _acceptingWork{true};
  std::atomic<uint64_t> _loadCalls{0};
  std::atomic<uint64_t> _mainCalls{0};
  std::atomic<uint64_t> _renderCalls{0};
  std::atomic<uint64_t> _loadFrees{0};
  std::atomic<uint64_t> _mainFrees{0};
  std::atomic<uint64_t> _renderFrees{0};
  std::atomic<uint64_t> _failures{0};
  std::atomic<uint64_t> _livePayloads{0};
  mutable std::mutex _errorMutex;
  std::string _lastError;
  std::string _lastErrorOwner;
};

} // namespace gdgs::bridge_spike
