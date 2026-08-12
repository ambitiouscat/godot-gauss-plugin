#include "composite_prepare_renderer_resources.h"
#include "graphdeco_ply_to_gltf.h"
#include "render_ready_ticket.h"

#include <Cesium3DTilesContent/GltfConverters.h>
#include <Cesium3DTilesSelection/TileLoadResult.h>
#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/ITaskProcessor.h>
#include <CesiumGeometry/Axis.h>
#include <CesiumGltf/Accessor.h>
#include <CesiumGltf/Buffer.h>
#include <CesiumGltf/BufferView.h>
#include <CesiumGltf/ExtensionKhrGaussianSplatting.h>
#include <CesiumGltf/Mesh.h>
#include <CesiumGltf/MeshPrimitive.h>
#include <CesiumGltf/Model.h>
#include <CesiumGltf/Node.h>
#include <CesiumGltf/Scene.h>
#include <CesiumGltfReader/GltfReader.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

class InlineTaskProcessor final : public CesiumAsync::ITaskProcessor {
public:
  void startTask(std::function<void()> task) override { task(); }
};

struct TestState {
  uint64_t checks = 0;
  uint64_t passed = 0;
  std::vector<std::string> failures;

  void expect(bool condition, std::string name) {
    ++checks;
    if (condition) {
      ++passed;
    } else {
      failures.emplace_back(std::move(name));
    }
  }
};

std::vector<std::byte> readBytes(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input) {
    return {};
  }
  const std::streamsize size = input.tellg();
  if (size <= 0) {
    return {};
  }
  input.seekg(0, std::ios::beg);
  std::vector<std::byte> bytes(static_cast<size_t>(size));
  input.read(reinterpret_cast<char*>(bytes.data()), size);
  if (!input) {
    return {};
  }
  return bytes;
}

void appendUint32(std::vector<std::byte>& bytes, uint32_t value) {
  bytes.emplace_back(static_cast<std::byte>(value & 0xffU));
  bytes.emplace_back(static_cast<std::byte>((value >> 8U) & 0xffU));
  bytes.emplace_back(static_cast<std::byte>((value >> 16U) & 0xffU));
  bytes.emplace_back(static_cast<std::byte>((value >> 24U) & 0xffU));
}

std::vector<std::byte> makeTriangleGlb() {
  std::string json =
      R"({"asset":{"version":"2.0","generator":"gdgs-generated-triangle-glb-control-v1"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":{"POSITION":0},"mode":4}]}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[-0.75,-0.65,0.0],"max":[0.75,0.75,0.0]}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36,"target":34962}],"buffers":[{"byteLength":36}]})";
  while (json.size() % 4 != 0) {
    json.push_back(' ');
  }

  constexpr float positions[] = {
      -0.75F, -0.65F, 0.0F, 0.75F, -0.65F, 0.0F, 0.0F, 0.75F, 0.0F};
  constexpr uint32_t headerBytes = 12;
  constexpr uint32_t chunkHeaderBytes = 8;
  const uint32_t totalBytes = headerBytes + chunkHeaderBytes +
                              static_cast<uint32_t>(json.size()) +
                              chunkHeaderBytes + sizeof(positions);
  std::vector<std::byte> bytes;
  bytes.reserve(totalBytes);
  appendUint32(bytes, 0x46546c67U);
  appendUint32(bytes, 2U);
  appendUint32(bytes, totalBytes);
  appendUint32(bytes, static_cast<uint32_t>(json.size()));
  appendUint32(bytes, 0x4e4f534aU);
  for (const char value : json) {
    bytes.emplace_back(
        static_cast<std::byte>(static_cast<unsigned char>(value)));
  }
  appendUint32(bytes, sizeof(positions));
  appendUint32(bytes, 0x004e4942U);
  const std::byte* positionBytes =
      reinterpret_cast<const std::byte*>(positions);
  bytes.insert(
      bytes.end(), positionBytes, positionBytes + sizeof(positions));
  return bytes;
}

bool writeBytes(
    const std::filesystem::path& path,
    std::span<const std::byte> bytes) {
  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  if (error) {
    return false;
  }
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    return false;
  }
  output.write(
      reinterpret_cast<const char*>(bytes.data()),
      static_cast<std::streamsize>(bytes.size()));
  return output.good();
}

CesiumGltfReader::GltfReaderOptions makeFocusedReaderOptions() {
  CesiumGltfReader::GltfReaderOptions options;
  options.decodeDataUrls = false;
  options.decodeEmbeddedImages = false;
  options.resolveExternalImages = false;
  options.decodeDraco = false;
  options.decodeMeshOptData = false;
  options.decodeSpz = false;
  options.dequantizeMeshData = false;
  options.applyTextureTransform = false;
  options.resolveExternalStructuralMetadata = false;
  return options;
}

CesiumGltf::Model makeTriangleModel() {
  CesiumGltf::Model model;
  model.asset.version = "2.0";
  model.asset.generator = "gdgs-generated-triangle-control-v1";
  model.buffers.emplace_back();
  const float positions[] = {
      -0.5F, -0.5F, 0.0F, 0.5F, -0.5F, 0.0F, 0.0F, 0.5F, 0.0F};
  CesiumGltf::Buffer& buffer = model.buffers.back();
  buffer.cesium.data.resize(sizeof(positions));
  std::memcpy(buffer.cesium.data.data(), positions, sizeof(positions));
  buffer.byteLength = static_cast<int64_t>(sizeof(positions));

  CesiumGltf::BufferView& view = model.bufferViews.emplace_back();
  view.buffer = 0;
  view.byteOffset = 0;
  view.byteLength = static_cast<int64_t>(sizeof(positions));
  view.target = CesiumGltf::BufferView::Target::ARRAY_BUFFER;

  CesiumGltf::Accessor& accessor = model.accessors.emplace_back();
  accessor.bufferView = 0;
  accessor.byteOffset = 0;
  accessor.componentType = CesiumGltf::Accessor::ComponentType::FLOAT;
  accessor.count = 3;
  accessor.type = CesiumGltf::Accessor::Type::VEC3;
  accessor.min = {-0.5, -0.5, 0.0};
  accessor.max = {0.5, 0.5, 0.0};

  CesiumGltf::MeshPrimitive& primitive =
      model.meshes.emplace_back().primitives.emplace_back();
  primitive.mode = CesiumGltf::MeshPrimitive::Mode::TRIANGLES;
  primitive.attributes.emplace("POSITION", 0);
  model.nodes.emplace_back().mesh = 0;
  model.scenes.emplace_back().nodes.emplace_back(0);
  model.scene = 0;
  return model;
}

bool overwriteFirstAttributeFloat(
    CesiumGltf::Model& model,
    std::string_view semantic,
    float value) {
  if (model.meshes.empty() || model.meshes[0].primitives.empty()) {
    return false;
  }
  const auto attribute =
      model.meshes[0].primitives[0].attributes.find(std::string(semantic));
  if (attribute == model.meshes[0].primitives[0].attributes.end() ||
      attribute->second < 0 ||
      static_cast<size_t>(attribute->second) >= model.accessors.size()) {
    return false;
  }
  const CesiumGltf::Accessor& accessor =
      model.accessors[static_cast<size_t>(attribute->second)];
  if (accessor.bufferView < 0 ||
      static_cast<size_t>(accessor.bufferView) >= model.bufferViews.size()) {
    return false;
  }
  const CesiumGltf::BufferView& view =
      model.bufferViews[static_cast<size_t>(accessor.bufferView)];
  if (view.buffer < 0 ||
      static_cast<size_t>(view.buffer) >= model.buffers.size() ||
      view.byteOffset < 0 || accessor.byteOffset < 0) {
    return false;
  }
  const uint64_t offset =
      static_cast<uint64_t>(view.byteOffset) +
      static_cast<uint64_t>(accessor.byteOffset);
  std::vector<std::byte>& data =
      model.buffers[static_cast<size_t>(view.buffer)].cesium.data;
  if (offset > data.size() || data.size() - offset < sizeof(float)) {
    return false;
  }
  const uint32_t bits = std::bit_cast<uint32_t>(value);
  data[static_cast<size_t>(offset)] =
      static_cast<std::byte>(bits & 0xffU);
  data[static_cast<size_t>(offset + 1)] =
      static_cast<std::byte>((bits >> 8U) & 0xffU);
  data[static_cast<size_t>(offset + 2)] =
      static_cast<std::byte>((bits >> 16U) & 0xffU);
  data[static_cast<size_t>(offset + 3)] =
      static_cast<std::byte>((bits >> 24U) & 0xffU);
  return true;
}

Cesium3DTilesSelection::TileLoadResult makeTileResult(
    CesiumGltf::Model&& model) {
  Cesium3DTilesSelection::TileLoadResult result;
  result.contentKind = std::move(model);
  result.state = Cesium3DTilesSelection::TileLoadResultState::Success;
  return result;
}

gdgs::bridge_spike::GaussianConverterTrace makeConverterTrace(
    const gdgs::bridge_spike::PlyConversionMetrics& metrics) {
  return gdgs::bridge_spike::GaussianConverterTrace{
      metrics.success,
      metrics.inputBytes,
      metrics.inputSpanAcquisitions,
      metrics.headerBytesRead,
      metrics.payloadBytesRead,
      metrics.scalarReads,
      metrics.scalarCopyBytes,
      metrics.wholePayloadCopies,
      metrics.outputPayloadBytes,
      metrics.outputWriteOperations,
      metrics.outputWriteBytes,
      metrics.outputAllocations,
      metrics.converterLocalModelMoves,
      metrics.modelMetadataBytesEstimate,
      metrics.modelBytes,
      metrics.peakOwnedCpuBytesEstimate,
      metrics.peakReferencedCpuBytesEstimate};
}

Cesium3DTilesSelection::TileLoadResultAndRenderResources prepare(
    gdgs::bridge_spike::CompositePrepareRendererResources& composite,
    const CesiumAsync::AsyncSystem& asyncSystem,
    CesiumGltf::Model&& model,
    std::any options) {
  return composite
      .prepareInLoadThread(
          asyncSystem,
          makeTileResult(std::move(model)),
          glm::dmat4(1.0),
          options)
      .wait();
}

Cesium3DTilesSelection::TileLoadResultAndRenderResources prepare(
    gdgs::bridge_spike::CompositePrepareRendererResources& composite,
    const CesiumAsync::AsyncSystem& asyncSystem,
    CesiumGltf::Model&& model,
    uint64_t generation) {
  return prepare(
      composite,
      asyncSystem,
      std::move(model),
      gdgs::bridge_spike::CompositePrepareOptions{
          generation,
          "model:legacy-generation-" + std::to_string(generation),
          "gdspatial.composed-content-to-world.v1"});
}

} // namespace

int main(int argc, char** argv) {
  TestState state;
  if (argc != 3 && argc != 5) {
    std::cerr
        << "usage: gdgs_composite_prepare_smoke <generated-ply-fixture> "
           "<generated-glb-output> [<page-a-ply> <page-a-source-identity>]\n";
    return 2;
  }
  const std::filesystem::path plyPath(argv[1]);
  const std::filesystem::path glbPath(argv[2]);
  const bool hasPageA = argc == 5;
  const std::filesystem::path pageAPath =
      hasPageA ? std::filesystem::path(argv[3]) : std::filesystem::path();
  const std::string pageASourceIdentity = hasPageA ? argv[4] : "";
  const std::vector<std::byte> plyBytes = readBytes(plyPath);
  state.expect(!plyBytes.empty(), "read generated PLY fixture");

  const gdgs::bridge_spike::RegistrationResult registration =
      gdgs::bridge_spike::registerGraphdecoPlyConverters();
  state.expect(
      registration.status ==
          gdgs::bridge_spike::RegistrationStatus::Registered,
      "register PLY converter in fresh process");

  auto taskProcessor = std::make_shared<InlineTaskProcessor>();
  CesiumAsync::AsyncSystem asyncSystem(taskProcessor);
  Cesium3DTilesContent::AssetFetcher fetcher(
      asyncSystem,
      nullptr,
      "",
      glm::dmat4(1.0),
      {},
      CesiumGeometry::Axis::Y);
  CesiumGltfReader::GltfReaderOptions readerOptions;
  Cesium3DTilesContent::GltfConverterResult plyResult =
      Cesium3DTilesContent::GltfConverters::convert(
          "tile.ply", plyBytes, readerOptions, fetcher)
          .wait();
  state.expect(
      plyResult.model.has_value() && plyResult.errors.errors.empty(),
      "upstream registry returns Gaussian Model");

  gdgs::bridge_spike::CompositePrepareRendererResources composite;
  state.expect(composite.isAcceptingWork(), "composite initially accepts work");

  if (plyResult.model) {
    auto gaussianPair =
        prepare(composite, asyncSystem, std::move(*plyResult.model), 7);
    state.expect(
        gaussianPair.result.state ==
                Cesium3DTilesSelection::TileLoadResultState::Success &&
            gaussianPair.pRenderResources != nullptr,
        "Gaussian load-thread payload succeeds");
    const gdgs::bridge_spike::PreparedPayloadSnapshot loadSnapshot =
        composite.snapshot(gaussianPair.pRenderResources);
    state.expect(
        loadSnapshot.valid &&
            loadSnapshot.ownerToken == "gdgs.gaussian.factory.v1" &&
            loadSnapshot.stage == "load" && loadSnapshot.generation == 7 &&
            loadSnapshot.primitiveCount == 1 &&
            loadSnapshot.elementCount == 2 &&
            loadSnapshot.sourcePayloadBytes == 144 &&
            loadSnapshot.hasGaussianAttributeView &&
            loadSnapshot.attributeSchemaVersion == 1 &&
            loadSnapshot.attributeLayoutVersion == 1 &&
            loadSnapshot.attributeSourceIdentity ==
                "model:legacy-generation-7" &&
            loadSnapshot.attributeCount == 5 &&
            loadSnapshot.attributeStorageBytes == 144,
        "Gaussian factory owns exact load payload and logical view");
    const std::weak_ptr<
        const gdspatial::experimental::GaussianAttributeView>
        generatedViewLifetime =
            composite.gaussianAttributeViewForTest(
                gaussianPair.pRenderResources);
    state.expect(
        !generatedViewLifetime.expired(),
        "Gaussian logical view owner is live in load stage");
    void* gaussianMain =
        composite.prepareInMainThreadForTest(gaussianPair.pRenderResources);
    gaussianPair.pRenderResources = nullptr;
    const gdgs::bridge_spike::PreparedPayloadSnapshot mainSnapshot =
        composite.snapshot(gaussianMain);
    state.expect(
        mainSnapshot.valid &&
            mainSnapshot.ownerToken == "gdgs.gaussian.factory.v1" &&
            mainSnapshot.stage == "main" && mainSnapshot.generation == 7,
        "Gaussian owner survives main-thread handoff");
    state.expect(
        composite.prepareInRenderThreadForTest(gaussianMain) &&
            composite.snapshot(gaussianMain).stage == "render" &&
            composite.snapshot(gaussianMain).ownerToken ==
                "gdgs.gaussian.factory.v1" &&
            !generatedViewLifetime.expired(),
        "Gaussian owner survives render-upload dispatch");
    composite.freeForTest(nullptr, gaussianMain);
    state.expect(
        generatedViewLifetime.expired(),
        "Gaussian logical view owner expires after factory free");
  }

  uint64_t pageAPointCount = 0;
  uint64_t pageAModelPayloadBytes = 0;
  uint64_t pageARendererPayloadBytes = 0;
  bool pageAViewExpiredAfterFree = false;
  gdgs::bridge_spike::GaussianPrepareTelemetry pageATelemetry;
  if (hasPageA) {
    const std::vector<std::byte> pageABytes = readBytes(pageAPath);
    state.expect(
        pageABytes.size() == 3'465'151,
        "read exact controlled Page A source bytes");
    Cesium3DTilesContent::GltfConverterResult pageAResult =
        Cesium3DTilesContent::GltfConverters::convert(
            "14_13479_4529.ply", pageABytes, readerOptions, fetcher)
            .wait();
    const gdgs::bridge_spike::PlyConversionMetrics pageAMetrics =
        gdgs::bridge_spike::getLastPlyConversionMetrics();
    state.expect(
        pageAResult.model.has_value() &&
            pageAResult.errors.errors.empty() &&
            pageAMetrics.success &&
            pageAMetrics.inputBytes == 3'465'151 &&
            pageAMetrics.pointCount == 50'952 &&
            pageAMetrics.outputPayloadBytes == 3'668'544,
        "registered converter returns exact pinned-profile Page A Model");

    if (pageAResult.model) {
      auto pageAPair = prepare(
          composite,
          asyncSystem,
          std::move(*pageAResult.model),
          gdgs::bridge_spike::CompositePrepareOptions{
              29,
              pageASourceIdentity,
              "gdspatial.composed-content-to-world.v1",
              makeConverterTrace(pageAMetrics),
              false});
      state.expect(
          pageAPair.result.state ==
                  Cesium3DTilesSelection::TileLoadResultState::Success &&
              pageAPair.pRenderResources != nullptr,
          "Page A enters the single CompositePrepare owner: " +
              composite.lastError());
      const gdgs::bridge_spike::PreparedPayloadSnapshot pageALoad =
          composite.snapshot(pageAPair.pRenderResources);
      pageAPointCount = pageALoad.elementCount;
      pageAModelPayloadBytes = pageALoad.sourcePayloadBytes;
      pageARendererPayloadBytes = pageALoad.rendererPayloadBytes;
      pageATelemetry = pageALoad.gaussianTelemetry;
      state.expect(
          pageALoad.valid &&
              pageALoad.ownerToken == "gdgs.gaussian.factory.v1" &&
              pageALoad.stage == "load" &&
              pageALoad.generation == 29 &&
              pageALoad.primitiveCount == 1 &&
              pageALoad.elementCount == 50'952 &&
              pageALoad.sourcePayloadBytes == 3'668'544 &&
              pageALoad.hasGaussianAttributeView &&
              pageALoad.attributeSchemaVersion == 1 &&
              pageALoad.attributeLayoutVersion == 1 &&
              pageALoad.attributeSourceIdentity == pageASourceIdentity &&
              pageALoad.attributeOwnerIdentity ==
                  pageASourceIdentity + ":dg4-model-attribute-copy" &&
              pageALoad.attributeStorageBytes == 3'668'544 &&
              pageALoad.attributeCount == 5 &&
              pageALoad.attributeAabbMin ==
                  std::array<double, 3>{
                      -251.04931640625,
                      -207.24444580078125,
                      46.284908294677734} &&
              pageALoad.attributeAabbMax ==
                  std::array<double, 3>{
                      89.85379028320312,
                      415.3600769042969,
                      118.75928497314453},
          "Gaussian factory produces the exact immutable Page A descriptor");
      state.expect(
          pageATelemetry.valid &&
              pageATelemetry.converter.valid &&
              pageATelemetry.converter.sourceBytes == 3'465'151 &&
              pageATelemetry.converter.sourceSpanAcquisitions == 1 &&
              pageATelemetry.converter.headerBytesRead == 415 &&
              pageATelemetry.converter.sourcePayloadBytesRead ==
                  3'464'736 &&
              pageATelemetry.converter.scalarReadOperations == 866'184 &&
              pageATelemetry.converter.scalarCopyBytes == 3'464'736 &&
              pageATelemetry.converter.wholePayloadCopyCount == 0 &&
              pageATelemetry.converter.modelOutputBytes == 3'668'544 &&
              pageATelemetry.converter.modelOutputWriteOperations ==
                  305'712 &&
              pageATelemetry.converter.modelOutputWriteBytes ==
                  3'668'544 &&
              pageATelemetry.converter.modelOutputAllocationCount == 1 &&
              pageATelemetry.converter.modelMoveCount == 1 &&
              pageATelemetry.converter.modelMetadataBytesEstimate > 0 &&
              pageATelemetry.converter.modelOwnedBytesEstimate >=
                  3'668'544 &&
              pageATelemetry.converter.peakOwnedBytesEstimate >=
                  pageATelemetry.converter.modelOwnedBytesEstimate &&
              pageATelemetry.converter.peakReferencedBytesEstimate >=
                  pageATelemetry.converter.peakOwnedBytesEstimate,
          "Page A converter source, payload, copy and peak trace reconciles");
      state.expect(
          pageATelemetry.factoryOwnerCopyCount == 1 &&
              pageATelemetry.factoryOwnerCopyBytes == 3'668'544 &&
              pageATelemetry.factoryDescriptorMetadataBytesEstimate > 0 &&
              pageATelemetry.copyPhaseCount == 3 &&
              pageATelemetry.observedCopyOperationCount == 1'171'897 &&
              pageATelemetry.observedCopyBytes == 10'801'824 &&
              pageATelemetry.factoryPeakOwnedBytesEstimate >
                  pageATelemetry.factoryOwnerCopyBytes &&
              pageATelemetry.factoryPeakReferencedBytesEstimate >
                  pageATelemetry.factoryPeakOwnedBytesEstimate &&
              pageATelemetry.endToEndPeakReferencedBytesEstimate >=
                  pageATelemetry.factoryPeakReferencedBytesEstimate &&
              !pageATelemetry.zeroCopyProven &&
              !pageATelemetry.zeroCopyClaimed,
          "Page A factory copy and temporary peak trace rejects zero-copy");

      std::weak_ptr<const gdspatial::experimental::GaussianAttributeView>
          pageAViewLifetime =
              composite.gaussianAttributeViewForTest(
                  pageAPair.pRenderResources);
      std::shared_ptr<const gdspatial::experimental::GaussianAttributeView>
          pageAView = pageAViewLifetime.lock();
      const auto* position =
          pageAView
              ? pageAView->find_attribute(
                    gdspatial::experimental::GaussianAttributeSemantic::
                        position)
              : nullptr;
      const auto* scale =
          pageAView
              ? pageAView->find_attribute(
                    gdspatial::experimental::GaussianAttributeSemantic::scale)
              : nullptr;
      const auto* rotation =
          pageAView
              ? pageAView->find_attribute(
                    gdspatial::experimental::GaussianAttributeSemantic::
                        rotation)
              : nullptr;
      const auto* opacity =
          pageAView
              ? pageAView->find_attribute(
                    gdspatial::experimental::GaussianAttributeSemantic::
                        opacity)
              : nullptr;
      const auto* dcColor =
          pageAView
              ? pageAView->find_attribute(
                    gdspatial::experimental::GaussianAttributeSemantic::
                        dc_color)
              : nullptr;
      state.expect(
          pageAView && position && scale && rotation && opacity && dcColor &&
              position->byte_length == 611'424 &&
              scale->byte_length == 611'424 &&
              rotation->byte_length == 815'232 &&
              opacity->byte_length == 203'808 &&
              dcColor->byte_length == 611'424 &&
              pageAView->attribute_bytes(
                  gdspatial::experimental::GaussianAttributeSemantic::
                      position)
                      .size() == 611'424,
          "Page A logical spans retain exact accessor byte ranges");
      pageAView.reset();

      void* pageAMain =
          composite.prepareInMainThreadForTest(pageAPair.pRenderResources);
      pageAPair.pRenderResources = nullptr;
      state.expect(
          pageAMain != nullptr &&
              composite.snapshot(pageAMain).stage == "main" &&
              !pageAViewLifetime.expired(),
          "Page A descriptor survives the main-thread handoff");
      state.expect(
          composite.prepareInRenderThreadForTest(pageAMain) &&
              composite.snapshot(pageAMain).stage == "render" &&
              !pageAViewLifetime.expired(),
          "Page A descriptor survives render dispatch");
      composite.freeForTest(nullptr, pageAMain);
      pageAViewExpiredAfterFree = pageAViewLifetime.expired();
      state.expect(
          pageAViewExpiredAfterFree,
          "Page A descriptor and copied storage expire after owner free");
    }
  }

  Cesium3DTilesContent::GltfConverterResult zeroCopyClaimModel =
      Cesium3DTilesContent::GltfConverters::convert(
          "zero-copy-claim.ply", plyBytes, readerOptions, fetcher)
          .wait();
  const gdgs::bridge_spike::PlyConversionMetrics zeroCopyClaimMetrics =
      gdgs::bridge_spike::getLastPlyConversionMetrics();
  state.expect(
      zeroCopyClaimModel.model.has_value() &&
          zeroCopyClaimMetrics.success,
      "zero-copy claim control Model is available");
  if (zeroCopyClaimModel.model) {
    auto zeroCopyClaimPair = prepare(
        composite,
        asyncSystem,
        std::move(*zeroCopyClaimModel.model),
        gdgs::bridge_spike::CompositePrepareOptions{
            31,
            "fixture:unproven-zero-copy-claim",
            "gdspatial.composed-content-to-world.v1",
            makeConverterTrace(zeroCopyClaimMetrics),
            true});
    state.expect(
        zeroCopyClaimPair.result.state ==
                Cesium3DTilesSelection::TileLoadResultState::Failed &&
            zeroCopyClaimPair.pRenderResources == nullptr &&
            composite.lastError().starts_with(
                "GDGS_COMPOSITE_ZERO_COPY_UNPROVEN") &&
            composite.lastErrorOwner() == "gdgs.gaussian.factory.v1",
        "observed copy trace rejects an unproven zero-copy claim");
  }

  uint64_t gaussianRejectionCases = 0;
  uint64_t gaussianRejectionCasesPassed = 0;
  const auto runGaussianModelRejection =
      [&](std::string name,
          std::string_view expectedCode,
          uint64_t generation,
          const std::function<bool(CesiumGltf::Model&)>& mutate) {
        ++gaussianRejectionCases;
        Cesium3DTilesContent::GltfConverterResult converted =
            Cesium3DTilesContent::GltfConverters::convert(
                "gaussian-rejection.ply",
                plyBytes,
                readerOptions,
                fetcher)
                .wait();
        const bool fixtureReady =
            converted.model.has_value() &&
            converted.errors.errors.empty();
        state.expect(fixtureReady, name + " fixture is available");
        if (!fixtureReady) {
          return;
        }
        const bool mutationApplied = mutate(*converted.model);
        state.expect(mutationApplied, name + " mutation is applied");
        if (!mutationApplied) {
          return;
        }
        auto rejected = prepare(
            composite,
            asyncSystem,
            std::move(*converted.model),
            generation);
        const bool passed =
            rejected.result.state ==
                Cesium3DTilesSelection::TileLoadResultState::Failed &&
            rejected.pRenderResources == nullptr &&
            composite.lastError().starts_with(expectedCode) &&
            composite.lastErrorOwner() == "gdgs.gaussian.factory.v1";
        state.expect(passed, name + " fails the whole Gaussian tile");
        if (passed) {
          ++gaussianRejectionCasesPassed;
        }
      };

  runGaussianModelRejection(
      "missing required OPACITY accessor",
      "GDGS_COMPOSITE_ACCESSOR_MISSING",
      40,
      [](CesiumGltf::Model& model) {
        return model.meshes[0].primitives[0].attributes.erase(
                   "KHR_gaussian_splatting:OPACITY") == 1;
      });
  runGaussianModelRejection(
      "truncated Gaussian buffer span",
      "GDGS_COMPOSITE_ACCESSOR_BOUNDS",
      41,
      [](CesiumGltf::Model& model) {
        if (model.buffers.empty() ||
            model.buffers[0].cesium.data.empty()) {
          return false;
        }
        model.buffers[0].cesium.data.pop_back();
        return true;
      });
  runGaussianModelRejection(
      "Gaussian accessor count overflow",
      "GDGS_COMPOSITE_ACCESSOR_OVERFLOW",
      42,
      [](CesiumGltf::Model& model) {
        const int32_t accessorIndex =
            model.meshes[0].primitives[0].attributes.at("POSITION");
        model.accessors[static_cast<size_t>(accessorIndex)].count =
            std::numeric_limits<int64_t>::max();
        return true;
      });
  runGaussianModelRejection(
      "NaN Gaussian POSITION payload",
      "GDGS_COMPOSITE_ATTRIBUTE_NONFINITE",
      43,
      [](CesiumGltf::Model& model) {
        return overwriteFirstAttributeFloat(
            model,
            "POSITION",
            std::numeric_limits<float>::quiet_NaN());
      });
  runGaussianModelRejection(
      "infinite Gaussian OPACITY payload",
      "GDGS_COMPOSITE_ATTRIBUTE_NONFINITE",
      44,
      [](CesiumGltf::Model& model) {
        return overwriteFirstAttributeFloat(
            model,
            "KHR_gaussian_splatting:OPACITY",
            std::numeric_limits<float>::infinity());
      });

  const std::vector<std::byte> glbBytes = makeTriangleGlb();
  state.expect(
      glbBytes.size() >= 28 && writeBytes(glbPath, glbBytes),
      "generated GLB control is persisted");
  CesiumGltfReader::GltfReader gltfReader;
  CesiumGltfReader::GltfReaderResult glbResult =
      gltfReader.readGltf(glbBytes, makeFocusedReaderOptions());
  state.expect(
      glbResult.model.has_value() && glbResult.errors.empty() &&
          glbResult.warnings.empty(),
      "exact pinned GltfReader decodes generated GLB");
  state.expect(
      glbResult.model && glbResult.model->asset.generator &&
          *glbResult.model->asset.generator ==
              "gdgs-generated-triangle-glb-control-v1" &&
          glbResult.model->meshes.size() == 1 &&
          glbResult.model->buffers.size() == 1 &&
          glbResult.model->buffers[0].cesium.data.size() == 36,
      "decoded GLB retains generated model identity and payload");

  auto meshPair = prepare(
      composite,
      asyncSystem,
      glbResult.model ? std::move(*glbResult.model) : makeTriangleModel(),
      11);
  state.expect(
      meshPair.result.state ==
              Cesium3DTilesSelection::TileLoadResultState::Success &&
          meshPair.pRenderResources != nullptr,
      "ordinary mesh load-thread payload succeeds");
  const gdgs::bridge_spike::PreparedPayloadSnapshot meshLoad =
      composite.snapshot(meshPair.pRenderResources);
  state.expect(
      meshLoad.valid && meshLoad.ownerToken == "gdgs.mesh.factory.v1" &&
          meshLoad.stage == "load" && meshLoad.generation == 11 &&
          meshLoad.primitiveCount == 1 && meshLoad.elementCount == 3 &&
          meshLoad.sourcePayloadBytes == 36 &&
          !meshLoad.hasGaussianAttributeView &&
          composite.gaussianAttributeViewForTest(meshPair.pRenderResources)
              .expired(),
      "mesh factory owns exact load payload without a Gaussian view");
  void* meshMain =
      composite.prepareInMainThreadForTest(meshPair.pRenderResources);
  meshPair.pRenderResources = nullptr;
  const gdgs::bridge_spike::PreparedPayloadSnapshot meshMainSnapshot =
      composite.snapshot(meshMain);
  state.expect(
      meshMainSnapshot.valid &&
          meshMainSnapshot.ownerToken == "gdgs.mesh.factory.v1" &&
          meshMainSnapshot.stage == "main",
      "mesh owner survives main-thread handoff");
  state.expect(
      composite.prepareInRenderThreadForTest(meshMain) &&
          composite.snapshot(meshMain).stage == "render" &&
          composite.snapshot(meshMain).ownerToken ==
              "gdgs.mesh.factory.v1",
      "mesh owner survives render-upload dispatch");
  composite.freeForTest(nullptr, meshMain);

  CesiumGltf::Model unsupportedRequired = makeTriangleModel();
  unsupportedRequired.extensionsRequired.emplace_back("EXT_unknown_required");
  auto unsupportedPair =
      prepare(composite, asyncSystem, std::move(unsupportedRequired), 13);
  state.expect(
      unsupportedPair.result.state ==
              Cesium3DTilesSelection::TileLoadResultState::Failed &&
          unsupportedPair.pRenderResources == nullptr &&
          composite.lastError().starts_with(
              "GDGS_COMPOSITE_UNSUPPORTED_REQUIRED_EXTENSION") &&
          composite.lastErrorOwner() == "gdgs.mesh.factory.v1",
      "unsupported required extension fails whole tile");

  CesiumGltf::Model mixed = makeTriangleModel();
  mixed.extensionsUsed.emplace_back("KHR_gaussian_splatting");
  mixed.extensionsRequired.emplace_back("KHR_gaussian_splatting");
  mixed.meshes[0].primitives[0]
      .addExtension<CesiumGltf::ExtensionKhrGaussianSplatting>();
  auto mixedPair = prepare(composite, asyncSystem, std::move(mixed), 17);
  state.expect(
      mixedPair.result.state ==
              Cesium3DTilesSelection::TileLoadResultState::Failed &&
          mixedPair.pRenderResources == nullptr &&
          composite.lastError().starts_with(
              "GDGS_COMPOSITE_MIXED_PRIMITIVES") &&
          composite.lastErrorOwner() == "gdgs.gaussian.factory.v1",
      "mixed unsupported primitive fails whole tile");

  CesiumGltf::Model negativeViewLength = makeTriangleModel();
  negativeViewLength.bufferViews[0].byteLength = -1;
  auto negativeViewPair =
      prepare(composite, asyncSystem, std::move(negativeViewLength), 18);
  state.expect(
      negativeViewPair.result.state ==
              Cesium3DTilesSelection::TileLoadResultState::Failed &&
          negativeViewPair.pRenderResources == nullptr &&
          composite.lastError().starts_with(
              "GDGS_COMPOSITE_ACCESSOR_BOUNDS"),
      "negative bufferView length fails closed");

  CesiumGltf::Model overflowingStride = makeTriangleModel();
  overflowingStride.accessors[0].count =
      std::numeric_limits<int64_t>::max();
  overflowingStride.bufferViews[0].byteStride =
      std::numeric_limits<int64_t>::max() - 3;
  auto overflowingStridePair =
      prepare(composite, asyncSystem, std::move(overflowingStride), 18);
  state.expect(
      overflowingStridePair.result.state ==
              Cesium3DTilesSelection::TileLoadResultState::Failed &&
          overflowingStridePair.pRenderResources == nullptr &&
          composite.lastError().starts_with(
              "GDGS_COMPOSITE_ACCESSOR_OVERFLOW"),
      "strided accessor arithmetic overflow fails closed");

  auto earlyFreePair =
      prepare(composite, asyncSystem, makeTriangleModel(), 19);
  state.expect(
      earlyFreePair.pRenderResources != nullptr,
      "load payload exists for pre-main free path");
  composite.freeForTest(earlyFreePair.pRenderResources, nullptr);
  earlyFreePair.pRenderResources = nullptr;

  gdgs::bridge_spike::RenderReadyTicket readiness;
  readiness.reset(101, true);
  state.expect(
      readiness.markDecoded(101) && readiness.markMainPrepared(101) &&
          readiness.markUploadSubmitted(101, 12),
      "current generation reaches upload submission");
  state.expect(
      !readiness.markGpuCompletion(100, 15, true) &&
          readiness.snapshot().ignoredCompletions == 1 &&
          readiness.snapshot().completionCallback == 0 &&
          readiness.snapshot().ancestorDisplayable &&
          !readiness.snapshot().renderReady,
      "stale completion cannot withdraw ancestor");
  state.expect(
      readiness.markGpuCompletion(101, 16, true) &&
          readiness.snapshot().renderReady &&
          readiness.snapshot().ancestorDisplayable &&
          !readiness.snapshot().childDisplayable,
      "current completion makes ticket ready without early replacement");
  state.expect(
      readiness.commitReplacementAtFrameBoundary(101, 17) &&
          readiness.snapshot().replacementCommitted &&
          !readiness.snapshot().ancestorDisplayable &&
          readiness.snapshot().childDisplayable,
      "frame-boundary commit atomically replaces ancestor");
  readiness.reset(102, true);
  state.expect(
      readiness.markDecoded(102) && readiness.markMainPrepared(102) &&
          readiness.markUploadSubmitted(102, 21) &&
          readiness.terminate(102, "cancel") &&
          !readiness.markGpuCompletion(102, 24, true) &&
          readiness.snapshot().cancelled &&
          readiness.snapshot().ignoredCompletions == 1 &&
          readiness.snapshot().completionCallback == 24 &&
          readiness.snapshot().ancestorDisplayable &&
          !readiness.snapshot().childDisplayable,
      "cancelled generation ignores late GPU completion");
  state.expect(
      readiness.retire(102) && readiness.snapshot().retired &&
          readiness.snapshot().ancestorDisplayable,
      "retirement preserves fallback selection state");

  composite.beginShutdown();
  state.expect(!composite.isAcceptingWork(), "shutdown closes admission");
  auto shutdownPair =
      prepare(composite, asyncSystem, makeTriangleModel(), 23);
  state.expect(
      shutdownPair.result.state ==
              Cesium3DTilesSelection::TileLoadResultState::Failed &&
          shutdownPair.pRenderResources == nullptr &&
          composite.lastError().starts_with("GDGS_COMPOSITE_SHUTTING_DOWN"),
      "shutdown rejects new work deterministically");

  state.expect(
      gaussianRejectionCases == 5 &&
          gaussianRejectionCasesPassed == gaussianRejectionCases,
      "all Gaussian Model rejection cases pass");

  const gdgs::bridge_spike::CompositePrepareCounters counters =
      composite.counters();
  state.expect(
      counters.loadCalls == (hasPageA ? 15 : 14),
      "all load-thread calls recorded");
  state.expect(
      counters.mainCalls == (hasPageA ? 3 : 2),
      "all main-thread handoffs recorded");
  state.expect(
      counters.renderCalls == (hasPageA ? 3 : 2),
      "all render-upload dispatches recorded");
  state.expect(
      counters.loadFrees == (hasPageA ? 4 : 3),
      "load payloads freed by handoff or early free");
  state.expect(counters.mainFrees == 0, "no payload stops before render dispatch");
  state.expect(
      counters.renderFrees == (hasPageA ? 3 : 2),
      "render payloads routed to owner free");
  state.expect(
      counters.failures == 11,
      "eleven deterministic failures recorded");
  state.expect(counters.livePayloads == 0, "no live payload remains at shutdown");

  const bool ok = state.failures.empty();
  for (const std::string& failure : state.failures) {
    std::cerr << "[gdgs-composite] FAILED: " << failure << '\n';
  }
  std::cout << std::boolalpha
            << "{\"schema\":\"gdgs-composite-prepare-smoke-result-v1\","
            << "\"ok\":" << ok << ','
            << "\"checks\":" << state.checks << ','
            << "\"checks_passed\":" << state.passed << ','
            << "\"load_calls\":" << counters.loadCalls << ','
            << "\"main_calls\":" << counters.mainCalls << ','
            << "\"render_calls\":" << counters.renderCalls << ','
            << "\"load_frees\":" << counters.loadFrees << ','
            << "\"main_frees\":" << counters.mainFrees << ','
            << "\"render_frees\":" << counters.renderFrees << ','
            << "\"failures\":" << counters.failures << ','
            << "\"live_payloads\":" << counters.livePayloads << ','
            << "\"gaussian_owner\":\"gdgs.gaussian.factory.v1\","
            << "\"mesh_owner\":\"gdgs.mesh.factory.v1\","
            << "\"shutdown_accepting\":" << composite.isAcceptingWork()
            << ",\"generated_glb_bytes\":" << glbBytes.size()
            << ",\"page_a_exercised\":" << hasPageA
            << ",\"page_a_source_identity\":\""
            << pageASourceIdentity << "\""
            << ",\"page_a_points\":" << pageAPointCount
            << ",\"page_a_model_payload_bytes\":"
            << pageAModelPayloadBytes
            << ",\"page_a_renderer_payload_bytes\":"
            << pageARendererPayloadBytes
            << ",\"page_a_view_expired_after_free\":"
            << pageAViewExpiredAfterFree
            << ",\"page_a_trace_valid\":" << pageATelemetry.valid
            << ",\"page_a_source_bytes\":"
            << pageATelemetry.converter.sourceBytes
            << ",\"page_a_source_span_acquisitions\":"
            << pageATelemetry.converter.sourceSpanAcquisitions
            << ",\"page_a_header_bytes_read\":"
            << pageATelemetry.converter.headerBytesRead
            << ",\"page_a_source_payload_bytes_read\":"
            << pageATelemetry.converter.sourcePayloadBytesRead
            << ",\"page_a_scalar_read_operations\":"
            << pageATelemetry.converter.scalarReadOperations
            << ",\"page_a_scalar_copy_bytes\":"
            << pageATelemetry.converter.scalarCopyBytes
            << ",\"page_a_whole_payload_copy_count\":"
            << pageATelemetry.converter.wholePayloadCopyCount
            << ",\"page_a_model_output_write_operations\":"
            << pageATelemetry.converter.modelOutputWriteOperations
            << ",\"page_a_model_output_write_bytes\":"
            << pageATelemetry.converter.modelOutputWriteBytes
            << ",\"page_a_model_owned_bytes_estimate\":"
            << pageATelemetry.converter.modelOwnedBytesEstimate
            << ",\"page_a_model_metadata_bytes_estimate\":"
            << pageATelemetry.converter.modelMetadataBytesEstimate
            << ",\"page_a_converter_peak_owned_bytes_estimate\":"
            << pageATelemetry.converter.peakOwnedBytesEstimate
            << ",\"page_a_converter_peak_referenced_bytes_estimate\":"
            << pageATelemetry.converter.peakReferencedBytesEstimate
            << ",\"page_a_factory_owner_copy_count\":"
            << pageATelemetry.factoryOwnerCopyCount
            << ",\"page_a_factory_owner_copy_bytes\":"
            << pageATelemetry.factoryOwnerCopyBytes
            << ",\"page_a_factory_metadata_bytes_estimate\":"
            << pageATelemetry.factoryDescriptorMetadataBytesEstimate
            << ",\"page_a_copy_phase_count\":"
            << pageATelemetry.copyPhaseCount
            << ",\"page_a_observed_copy_operation_count\":"
            << pageATelemetry.observedCopyOperationCount
            << ",\"page_a_observed_copy_bytes\":"
            << pageATelemetry.observedCopyBytes
            << ",\"page_a_factory_peak_owned_bytes_estimate\":"
            << pageATelemetry.factoryPeakOwnedBytesEstimate
            << ",\"page_a_factory_peak_referenced_bytes_estimate\":"
            << pageATelemetry.factoryPeakReferencedBytesEstimate
            << ",\"page_a_end_to_end_peak_referenced_bytes_estimate\":"
            << pageATelemetry.endToEndPeakReferencedBytesEstimate
            << ",\"page_a_zero_copy_proven\":"
            << pageATelemetry.zeroCopyProven
            << ",\"page_a_zero_copy_claimed\":"
            << pageATelemetry.zeroCopyClaimed
            << ",\"gaussian_rejection_cases\":"
            << gaussianRejectionCases
            << ",\"gaussian_rejection_cases_passed\":"
            << gaussianRejectionCasesPassed
            << "}\n";
  return ok ? 0 : 1;
}
