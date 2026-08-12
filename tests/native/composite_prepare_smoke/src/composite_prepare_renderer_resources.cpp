#include "composite_prepare_renderer_resources.h"

#include <CesiumAsync/AsyncSystem.h>
#include <CesiumGltf/Accessor.h>
#include <CesiumGltf/Buffer.h>
#include <CesiumGltf/BufferView.h>
#include <CesiumGltf/ExtensionKhrGaussianSplatting.h>
#include <CesiumGltf/MeshPrimitive.h>
#include <CesiumGltf/Model.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>

namespace gdgs::bridge_spike {
namespace {

constexpr uint64_t PAYLOAD_MAGIC = 0x47444753504c4431ULL;
constexpr std::string_view KHR_GAUSSIAN = "KHR_gaussian_splatting";

bool checkedAdd(uint64_t left, uint64_t right, uint64_t& result) noexcept {
  if (right > std::numeric_limits<uint64_t>::max() - left) {
    return false;
  }
  result = left + right;
  return true;
}

bool checkedMultiply(
    uint64_t left,
    uint64_t right,
    uint64_t& result) noexcept {
  if (left != 0 && right > std::numeric_limits<uint64_t>::max() / left) {
    return false;
  }
  result = left * right;
  return true;
}

uint64_t saturatingAdd(uint64_t left, uint64_t right) noexcept {
  uint64_t result = 0;
  return checkedAdd(left, right, result)
             ? result
             : std::numeric_limits<uint64_t>::max();
}

uint64_t saturatingMultiply(uint64_t left, uint64_t right) noexcept {
  uint64_t result = 0;
  return checkedMultiply(left, right, result)
             ? result
             : std::numeric_limits<uint64_t>::max();
}

uint64_t modelPayloadBytes(const CesiumGltf::Model& model) {
  uint64_t total = 0;
  for (const CesiumGltf::Buffer& buffer : model.buffers) {
    const uint64_t bytes = static_cast<uint64_t>(buffer.cesium.data.size());
    if (bytes > std::numeric_limits<uint64_t>::max() - total) {
      return std::numeric_limits<uint64_t>::max();
    }
    total += bytes;
  }
  return total;
}

bool hasExtensionName(
    const std::vector<std::string>& extensions,
    std::string_view expected) {
  return std::ranges::find(extensions, expected) != extensions.end();
}

bool hasGaussianMarker(const CesiumGltf::Model& model) {
  if (hasExtensionName(model.extensionsUsed, KHR_GAUSSIAN) ||
      hasExtensionName(model.extensionsRequired, KHR_GAUSSIAN)) {
    return true;
  }
  for (const CesiumGltf::Mesh& mesh : model.meshes) {
    for (const CesiumGltf::MeshPrimitive& primitive : mesh.primitives) {
      if (primitive.hasExtension<
              CesiumGltf::ExtensionKhrGaussianSplatting>()) {
        return true;
      }
      for (const auto& [semantic, accessor] : primitive.attributes) {
        static_cast<void>(accessor);
        if (std::string_view(semantic).starts_with(
                "KHR_gaussian_splatting:")) {
          return true;
        }
      }
    }
  }
  return false;
}

} // namespace

struct CompositePrepareRendererResources::Factory {
  enum class Kind { Gaussian, Mesh };

  struct AttributeViewBuild {
    std::shared_ptr<
        const gdspatial::experimental::GaussianAttributeView>
        view;
    uint64_t ownerCopyCount = 0;
    uint64_t ownerCopyBytes = 0;
    uint64_t descriptorMetadataBytesEstimate = 0;
  };

  struct AccessorSpan {
    size_t bufferIndex = 0;
    uint64_t byteOffset = 0;
    uint64_t byteLength = 0;
    uint64_t byteStride = 0;
    uint32_t componentCount = 0;
    int64_t elementCount = 0;
    const CesiumGltf::Accessor* accessor = nullptr;
  };

  Kind kind;
  std::string token;

  bool matches(const CesiumGltf::Model& model) const {
    const bool gaussian = hasGaussianMarker(model);
    return kind == Kind::Gaussian ? gaussian : !gaussian;
  }

  bool validateAccessor(
      const CesiumGltf::Model& model,
      const CesiumGltf::MeshPrimitive& primitive,
      std::string_view semantic,
      std::string_view type,
      std::optional<int64_t>& count,
      std::string& error,
      AccessorSpan* resolved = nullptr,
      bool requireFiniteValues = false) const {
    const auto attribute = primitive.attributes.find(std::string(semantic));
    if (attribute == primitive.attributes.end() || attribute->second < 0 ||
        static_cast<size_t>(attribute->second) >= model.accessors.size()) {
      error = "GDGS_COMPOSITE_ACCESSOR_MISSING: " + std::string(semantic);
      return false;
    }
    const CesiumGltf::Accessor& accessor =
        model.accessors[static_cast<size_t>(attribute->second)];
    if (accessor.type != type ||
        accessor.componentType != CesiumGltf::Accessor::ComponentType::FLOAT ||
        accessor.normalized || accessor.sparse || accessor.count <= 0 ||
        accessor.bufferView < 0 ||
        static_cast<size_t>(accessor.bufferView) >= model.bufferViews.size()) {
      error = "GDGS_COMPOSITE_ACCESSOR_INVALID: " + std::string(semantic);
      return false;
    }
    const CesiumGltf::BufferView& view =
        model.bufferViews[static_cast<size_t>(accessor.bufferView)];
    if (view.buffer < 0 ||
        static_cast<size_t>(view.buffer) >= model.buffers.size() ||
        view.byteOffset < 0 || view.byteLength < 0 ||
        accessor.byteOffset < 0 ||
        view.byteOffset % 4 != 0 || accessor.byteOffset % 4 != 0) {
      error = "GDGS_COMPOSITE_ACCESSOR_BOUNDS: " + std::string(semantic);
      return false;
    }
    const uint64_t components = type == CesiumGltf::Accessor::Type::SCALAR
                                    ? 1
                                    : (type == CesiumGltf::Accessor::Type::VEC3
                                           ? 3
                                           : 4);
    const uint64_t elementBytes = components * sizeof(float);
    uint64_t stride = elementBytes;
    if (view.byteStride) {
      if (*view.byteStride <= 0 || *view.byteStride % 4 != 0 ||
          static_cast<uint64_t>(*view.byteStride) < elementBytes) {
        error = "GDGS_COMPOSITE_ACCESSOR_STRIDE: " + std::string(semantic);
        return false;
      }
      stride = static_cast<uint64_t>(*view.byteStride);
    }

    uint64_t precedingBytes = 0;
    uint64_t accessorSpan = 0;
    uint64_t accessorEndInView = 0;
    uint64_t viewEnd = 0;
    uint64_t start = 0;
    uint64_t end = 0;
    const uint64_t countValue = static_cast<uint64_t>(accessor.count);
    const uint64_t viewOffset = static_cast<uint64_t>(view.byteOffset);
    const uint64_t accessorOffset = static_cast<uint64_t>(accessor.byteOffset);
    const uint64_t viewLength = static_cast<uint64_t>(view.byteLength);
    if (!checkedMultiply(countValue - 1, stride, precedingBytes) ||
        !checkedAdd(precedingBytes, elementBytes, accessorSpan) ||
        !checkedAdd(accessorOffset, accessorSpan, accessorEndInView) ||
        !checkedAdd(viewOffset, viewLength, viewEnd) ||
        !checkedAdd(viewOffset, accessorOffset, start) ||
        !checkedAdd(start, accessorSpan, end)) {
      error = "GDGS_COMPOSITE_ACCESSOR_OVERFLOW: " + std::string(semantic);
      return false;
    }
    const uint64_t bufferSize = static_cast<uint64_t>(
        model.buffers[static_cast<size_t>(view.buffer)].cesium.data.size());
    if (viewEnd > bufferSize || start > bufferSize || end > bufferSize ||
        accessorEndInView > viewLength) {
      error = "GDGS_COMPOSITE_ACCESSOR_BOUNDS: " + std::string(semantic);
      return false;
    }
    if (requireFiniteValues) {
      const std::vector<std::byte>& data =
          model.buffers[static_cast<size_t>(view.buffer)].cesium.data;
      for (uint64_t element = 0; element < countValue; ++element) {
        const uint64_t elementOffset = start + element * stride;
        for (uint64_t component = 0; component < components; ++component) {
          const uint64_t componentOffset =
              elementOffset + component * sizeof(float);
          const uint32_t bits =
              std::to_integer<uint32_t>(data[componentOffset]) |
              (std::to_integer<uint32_t>(data[componentOffset + 1]) << 8U) |
              (std::to_integer<uint32_t>(data[componentOffset + 2]) << 16U) |
              (std::to_integer<uint32_t>(data[componentOffset + 3]) << 24U);
          if (!std::isfinite(std::bit_cast<float>(bits))) {
            error =
                "GDGS_COMPOSITE_ATTRIBUTE_NONFINITE: " +
                std::string(semantic);
            return false;
          }
        }
      }
    }
    if (count && *count != accessor.count) {
      error = "GDGS_COMPOSITE_ACCESSOR_COUNT: " + std::string(semantic);
      return false;
    }
    count = accessor.count;
    if (resolved != nullptr) {
      *resolved = AccessorSpan{
          static_cast<size_t>(view.buffer),
          start,
          accessorSpan,
          stride,
          static_cast<uint32_t>(components),
          accessor.count,
          &accessor};
    }
    return true;
  }

  AttributeViewBuild makeGaussianAttributeView(
      const CesiumGltf::Model& model,
      const glm::dmat4& transform,
      const CompositePrepareOptions& options,
      std::string& error) const {
    using namespace gdspatial::experimental;
    if (kind != Kind::Gaussian) {
      error =
          "GDGS_COMPOSITE_ATTRIBUTE_VIEW_OWNER: only the Gaussian factory may create a GaussianAttributeView";
      return {};
    }

    const CesiumGltf::MeshPrimitive* selectedPrimitive = nullptr;
    for (const CesiumGltf::Mesh& mesh : model.meshes) {
      for (const CesiumGltf::MeshPrimitive& primitive : mesh.primitives) {
        if (selectedPrimitive != nullptr) {
          error =
              "GDGS_COMPOSITE_ATTRIBUTE_VIEW_PRIMITIVES: exactly one Gaussian primitive is required";
          return {};
        }
        selectedPrimitive = &primitive;
      }
    }
    if (selectedPrimitive == nullptr) {
      error =
          "GDGS_COMPOSITE_ATTRIBUTE_VIEW_PRIMITIVES: exactly one Gaussian primitive is required";
      return {};
    }
    for (const auto& [semantic, accessor] : selectedPrimitive->attributes) {
      static_cast<void>(accessor);
      if (std::string_view(semantic).starts_with(
              "KHR_gaussian_splatting:SH_DEGREE_1_") ||
          std::string_view(semantic).starts_with(
              "KHR_gaussian_splatting:SH_DEGREE_2_") ||
          std::string_view(semantic).starts_with(
              "KHR_gaussian_splatting:SH_DEGREE_3_")) {
        error =
            "GDGS_COMPOSITE_ATTRIBUTE_VIEW_SH_LAYOUT: Page A spike accepts the pinned DC-only profile";
        return {};
      }
    }

    struct RequiredAttribute {
      std::string_view modelSemantic;
      std::string_view modelType;
      GaussianAttributeSemantic viewSemantic;
    };
    constexpr std::array<RequiredAttribute, 5> required{{
        {"POSITION", "VEC3", GaussianAttributeSemantic::position},
        {"KHR_gaussian_splatting:SCALE",
         "VEC3",
         GaussianAttributeSemantic::scale},
        {"KHR_gaussian_splatting:ROTATION",
         "VEC4",
         GaussianAttributeSemantic::rotation},
        {"KHR_gaussian_splatting:OPACITY",
         "SCALAR",
         GaussianAttributeSemantic::opacity},
        {"KHR_gaussian_splatting:SH_DEGREE_0_COEF_0",
         "VEC3",
         GaussianAttributeSemantic::dc_color},
    }};

    std::array<AccessorSpan, required.size()> resolved{};
    std::optional<int64_t> count;
    for (size_t index = 0; index < required.size(); ++index) {
      if (!validateAccessor(
              model,
              *selectedPrimitive,
              required[index].modelSemantic,
              required[index].modelType,
              count,
              error,
              &resolved[index],
              true)) {
        return {};
      }
    }

    const CesiumGltf::Accessor* positionAccessor = resolved[0].accessor;
    if (positionAccessor == nullptr || positionAccessor->min.size() != 3 ||
        positionAccessor->max.size() != 3) {
      error =
          "GDGS_COMPOSITE_ATTRIBUTE_VIEW_BOUNDS: POSITION min/max must contain three components";
      return {};
    }

    std::string sourceIdentity = options.sourceIdentity;
    if (sourceIdentity.empty() && model.asset.generator) {
      sourceIdentity = "model:" + *model.asset.generator;
    }
    if (sourceIdentity.empty()) {
      error =
          "GDGS_COMPOSITE_ATTRIBUTE_VIEW_SOURCE: stable source identity is required";
      return {};
    }

    std::vector<std::vector<std::byte>> buffers;
    buffers.reserve(model.buffers.size());
    uint64_t ownerCopyCount = 0;
    uint64_t ownerCopyBytes = 0;
    for (const CesiumGltf::Buffer& buffer : model.buffers) {
      if (!buffer.cesium.data.empty()) {
        ownerCopyCount = saturatingAdd(ownerCopyCount, 1);
        ownerCopyBytes = saturatingAdd(
            ownerCopyBytes,
            static_cast<uint64_t>(buffer.cesium.data.size()));
      }
      buffers.emplace_back(
          buffer.cesium.data.begin(), buffer.cesium.data.end());
    }
    const std::string ownerIdentity =
        sourceIdentity + ":dg4-model-attribute-copy";
    auto storage = std::make_shared<const GaussianAttributeStorage>(
        ownerIdentity, std::move(buffers));

    GaussianAttributeViewInput input;
    input.source_identity = std::move(sourceIdentity);
    input.point_count = static_cast<uint64_t>(*count);
    for (size_t axis = 0; axis < 3; ++axis) {
      input.aabb_min[axis] = positionAccessor->min[axis];
      input.aabb_max[axis] = positionAccessor->max[axis];
    }
    input.coordinate_space = GaussianCoordinateSpace::model_local_meters;
    for (size_t column = 0; column < 4; ++column) {
      for (size_t row = 0; row < 4; ++row) {
        input.resolved_content_to_world[column * 4 + row] =
            transform[static_cast<glm::length_t>(column)]
                     [static_cast<glm::length_t>(row)];
      }
    }
    input.transform_contract_id = options.transformContractId;
    input.shape_encoding = GaussianShapeEncoding::scale_rotation;
    input.sh_degree = 0;
    input.sh_representation = GaussianShRepresentation::none;
    input.owner = storage;
    input.attributes.reserve(required.size());
    for (size_t index = 0; index < required.size(); ++index) {
      const AccessorSpan& attribute = resolved[index];
      input.attributes.emplace_back(GaussianAttributeSpanDescriptor{
          required[index].viewSemantic,
          GaussianAttributeComponentType::float32,
          attribute.componentCount,
          static_cast<uint64_t>(attribute.elementCount),
          attribute.bufferIndex,
          attribute.byteOffset,
          attribute.byteLength,
          attribute.byteStride,
          sizeof(float)});
    }

    GaussianAttributeViewBuildResult built =
        make_gaussian_attribute_view(input);
    if (!built.accepted()) {
      error = "GDGS_COMPOSITE_ATTRIBUTE_VIEW_REJECTED: " +
              std::string(gaussian_attribute_view_error_name(built.error));
      return {};
    }
    const uint64_t bufferDescriptorBytes = saturatingMultiply(
        static_cast<uint64_t>(model.buffers.size()),
        sizeof(std::vector<std::byte>));
    const uint64_t attributeDescriptorBytes = saturatingMultiply(
        static_cast<uint64_t>(input.attributes.size()),
        sizeof(GaussianAttributeSpanDescriptor));
    uint64_t metadataBytes =
        sizeof(GaussianAttributeStorage) + sizeof(GaussianAttributeView);
    metadataBytes = saturatingAdd(metadataBytes, bufferDescriptorBytes);
    metadataBytes = saturatingAdd(metadataBytes, attributeDescriptorBytes);
    metadataBytes = saturatingAdd(
        metadataBytes, static_cast<uint64_t>(ownerIdentity.size()));
    metadataBytes = saturatingAdd(
        metadataBytes,
        static_cast<uint64_t>(input.source_identity.size()));
    metadataBytes = saturatingAdd(
        metadataBytes,
        static_cast<uint64_t>(input.transform_contract_id.size()));
    return AttributeViewBuild{
        std::move(built.view),
        ownerCopyCount,
        ownerCopyBytes,
        metadataBytes};
  }

  bool validate(
      const CesiumGltf::Model& model,
      uint64_t& primitiveCount,
      uint64_t& elementCount,
      std::string& error) const {
    if (model.meshes.empty()) {
      error = "GDGS_COMPOSITE_EMPTY_MODEL: model has no meshes";
      return false;
    }
    for (const std::string& required : model.extensionsRequired) {
      if (kind == Kind::Gaussian && required == KHR_GAUSSIAN) {
        continue;
      }
      error = "GDGS_COMPOSITE_UNSUPPORTED_REQUIRED_EXTENSION: " + required;
      return false;
    }

    constexpr std::array<std::pair<std::string_view, std::string_view>, 5>
        gaussianAttributes{{
            {"POSITION", "VEC3"},
            {"KHR_gaussian_splatting:SCALE", "VEC3"},
            {"KHR_gaussian_splatting:ROTATION", "VEC4"},
            {"KHR_gaussian_splatting:OPACITY", "SCALAR"},
            {"KHR_gaussian_splatting:SH_DEGREE_0_COEF_0", "VEC3"},
        }};

    for (const CesiumGltf::Mesh& mesh : model.meshes) {
      for (const CesiumGltf::MeshPrimitive& primitive : mesh.primitives) {
        ++primitiveCount;
        std::optional<int64_t> count;
        if (kind == Kind::Gaussian) {
          if (primitive.mode != CesiumGltf::MeshPrimitive::Mode::POINTS ||
              !primitive.hasExtension<
                  CesiumGltf::ExtensionKhrGaussianSplatting>()) {
            error = "GDGS_COMPOSITE_MIXED_PRIMITIVES: Gaussian model contains a non-Gaussian primitive";
            return false;
          }
          for (const auto& [semantic, type] : gaussianAttributes) {
            if (!validateAccessor(
                    model, primitive, semantic, type, count, error)) {
              return false;
            }
          }
        } else {
          if (primitive.mode != CesiumGltf::MeshPrimitive::Mode::TRIANGLES ||
              primitive.hasExtension<
                  CesiumGltf::ExtensionKhrGaussianSplatting>()) {
            error = "GDGS_COMPOSITE_UNSUPPORTED_PRIMITIVE: mesh factory accepts ordinary triangles only";
            return false;
          }
          if (!validateAccessor(
                  model,
                  primitive,
                  "POSITION",
                  CesiumGltf::Accessor::Type::VEC3,
                  count,
                  error)) {
            return false;
          }
        }
        elementCount += static_cast<uint64_t>(*count);
      }
    }
    if (primitiveCount == 0) {
      error = "GDGS_COMPOSITE_EMPTY_MODEL: model has no primitives";
      return false;
    }
    return true;
  }
};

struct CompositePrepareRendererResources::Payload {
  enum class Stage { Load, Main, Render };

  uint64_t magic = PAYLOAD_MAGIC;
  const Factory* owner = nullptr;
  std::string ownerToken;
  Stage stage = Stage::Load;
  uint64_t generation = 0;
  uint64_t primitiveCount = 0;
  uint64_t elementCount = 0;
  uint64_t sourcePayloadBytes = 0;
  std::shared_ptr<const gdspatial::experimental::GaussianAttributeView>
      gaussianAttributeView;
  GaussianPrepareTelemetry gaussianTelemetry;
};

CompositePrepareRendererResources::CompositePrepareRendererResources() {
  _factories.emplace_back(std::make_unique<Factory>(
      Factory{Factory::Kind::Gaussian, "gdgs.gaussian.factory.v1"}));
  _factories.emplace_back(std::make_unique<Factory>(
      Factory{Factory::Kind::Mesh, "gdgs.mesh.factory.v1"}));
}

CompositePrepareRendererResources::~CompositePrepareRendererResources() {
  beginShutdown();
}

CesiumAsync::Future<
    Cesium3DTilesSelection::TileLoadResultAndRenderResources>
CompositePrepareRendererResources::prepareInLoadThread(
    const CesiumAsync::AsyncSystem& asyncSystem,
    Cesium3DTilesSelection::TileLoadResult&& tileLoadResult,
    const glm::dmat4& transform,
    const std::any& rendererOptions) {
  ++_loadCalls;
  if (!_acceptingWork.load()) {
    ++_failures;
    setError("GDGS_COMPOSITE_SHUTTING_DOWN: new prepare work is rejected");
    tileLoadResult.state =
        Cesium3DTilesSelection::TileLoadResultState::Failed;
    return asyncSystem.createResolvedFuture(
        Cesium3DTilesSelection::TileLoadResultAndRenderResources{
            std::move(tileLoadResult), nullptr});
  }

  CesiumGltf::Model* model =
      std::get_if<CesiumGltf::Model>(&tileLoadResult.contentKind);
  if (tileLoadResult.state !=
          Cesium3DTilesSelection::TileLoadResultState::Success ||
      model == nullptr) {
    ++_failures;
    setError("GDGS_COMPOSITE_CONTENT_KIND: successful CesiumGltf::Model required");
    tileLoadResult.state =
        Cesium3DTilesSelection::TileLoadResultState::Failed;
    return asyncSystem.createResolvedFuture(
        Cesium3DTilesSelection::TileLoadResultAndRenderResources{
            std::move(tileLoadResult), nullptr});
  }

  const Factory* selected = nullptr;
  for (const std::unique_ptr<Factory>& factory : _factories) {
    if (factory->matches(*model)) {
      if (selected != nullptr) {
        ++_failures;
        setError("GDGS_COMPOSITE_AMBIGUOUS_FACTORY: multiple factories matched");
        tileLoadResult.state =
            Cesium3DTilesSelection::TileLoadResultState::Failed;
        return asyncSystem.createResolvedFuture(
            Cesium3DTilesSelection::TileLoadResultAndRenderResources{
                std::move(tileLoadResult), nullptr});
      }
      selected = factory.get();
    }
  }
  if (selected == nullptr) {
    ++_failures;
    setError("GDGS_COMPOSITE_NO_FACTORY: no payload factory matched");
    tileLoadResult.state =
        Cesium3DTilesSelection::TileLoadResultState::Failed;
    return asyncSystem.createResolvedFuture(
        Cesium3DTilesSelection::TileLoadResultAndRenderResources{
            std::move(tileLoadResult), nullptr});
  }

  uint64_t primitiveCount = 0;
  uint64_t elementCount = 0;
  std::string validationError;
  if (!selected->validate(
          *model, primitiveCount, elementCount, validationError)) {
    ++_failures;
    setError(std::move(validationError), selected->token);
    tileLoadResult.state =
        Cesium3DTilesSelection::TileLoadResultState::Failed;
    return asyncSystem.createResolvedFuture(
        Cesium3DTilesSelection::TileLoadResultAndRenderResources{
            std::move(tileLoadResult), nullptr});
  }

  CompositePrepareOptions options;
  if (const CompositePrepareOptions* suppliedOptions =
          std::any_cast<CompositePrepareOptions>(&rendererOptions)) {
    options = *suppliedOptions;
  } else if (const uint64_t* suppliedGeneration =
                 std::any_cast<uint64_t>(&rendererOptions)) {
    options.generation = *suppliedGeneration;
  }

  const uint64_t modelBytes = modelPayloadBytes(*model);
  std::shared_ptr<
      const gdspatial::experimental::GaussianAttributeView>
      gaussianAttributeView;
  GaussianPrepareTelemetry gaussianTelemetry;
  if (selected->kind == Factory::Kind::Gaussian) {
    std::string attributeViewError;
    Factory::AttributeViewBuild attributeView =
        selected->makeGaussianAttributeView(
            *model, transform, options, attributeViewError);
    if (!attributeView.view) {
      ++_failures;
      setError(std::move(attributeViewError), selected->token);
      tileLoadResult.state =
          Cesium3DTilesSelection::TileLoadResultState::Failed;
      return asyncSystem.createResolvedFuture(
          Cesium3DTilesSelection::TileLoadResultAndRenderResources{
              std::move(tileLoadResult), nullptr});
    }
    gaussianAttributeView = std::move(attributeView.view);
    gaussianTelemetry.converter = options.converterTrace;
    gaussianTelemetry.factoryOwnerCopyCount =
        attributeView.ownerCopyCount;
    gaussianTelemetry.factoryOwnerCopyBytes =
        attributeView.ownerCopyBytes;
    gaussianTelemetry.factoryDescriptorMetadataBytesEstimate =
        attributeView.descriptorMetadataBytesEstimate;
    gaussianTelemetry.zeroCopyClaimed = options.claimZeroCopy;

    const GaussianConverterTrace& trace = options.converterTrace;
    const bool traceSumsMatch =
        trace.headerBytesRead <= trace.sourceBytes &&
        trace.sourcePayloadBytesRead ==
            trace.sourceBytes - trace.headerBytesRead;
    const bool traceModelMatches =
        trace.modelOutputBytes == modelBytes &&
        trace.modelOutputWriteBytes == modelBytes &&
        trace.modelMetadataBytesEstimate <=
            trace.modelOwnedBytesEstimate &&
        trace.modelOutputBytes ==
            trace.modelOwnedBytesEstimate -
                trace.modelMetadataBytesEstimate;
    const bool tracePeaksOrdered =
        trace.peakOwnedBytesEstimate >= trace.modelOwnedBytesEstimate &&
        trace.peakReferencedBytesEstimate >=
            trace.peakOwnedBytesEstimate &&
        trace.peakReferencedBytesEstimate >= trace.sourceBytes;
    const bool traceCopiesMatch =
        trace.scalarCopyBytes == trace.sourcePayloadBytesRead &&
        trace.scalarCopyBytes % sizeof(float) == 0 &&
        trace.scalarReadOperations ==
            trace.scalarCopyBytes / sizeof(float) &&
        trace.modelOutputWriteOperations > 0 &&
        trace.modelOutputAllocationCount > 0 &&
        trace.modelMoveCount > 0;
    gaussianTelemetry.valid =
        trace.valid && trace.sourceBytes > 0 &&
        trace.sourceSpanAcquisitions > 0 && traceSumsMatch &&
        traceModelMatches && tracePeaksOrdered && traceCopiesMatch;

    gaussianTelemetry.copyPhaseCount =
        (trace.scalarCopyBytes > 0 ? 1 : 0) +
        (trace.modelOutputWriteBytes > 0 ? 1 : 0) +
        (attributeView.ownerCopyBytes > 0 ? 1 : 0);
    gaussianTelemetry.observedCopyOperationCount =
        saturatingAdd(
            saturatingAdd(
                trace.scalarReadOperations,
                trace.modelOutputWriteOperations),
            attributeView.ownerCopyCount);
    gaussianTelemetry.observedCopyBytes =
        saturatingAdd(
            saturatingAdd(
                trace.scalarCopyBytes,
                trace.modelOutputWriteBytes),
            attributeView.ownerCopyBytes);

    const uint64_t liveModelOwnedBytes =
        trace.valid ? trace.modelOwnedBytesEstimate : modelBytes;
    gaussianTelemetry.factoryPeakOwnedBytesEstimate =
        saturatingAdd(
            saturatingAdd(
                liveModelOwnedBytes, attributeView.ownerCopyBytes),
            attributeView.descriptorMetadataBytesEstimate);
    gaussianTelemetry.factoryPeakReferencedBytesEstimate =
        saturatingAdd(
            trace.valid ? trace.sourceBytes : 0,
            gaussianTelemetry.factoryPeakOwnedBytesEstimate);
    gaussianTelemetry.endToEndPeakReferencedBytesEstimate =
        std::max(
            trace.peakReferencedBytesEstimate,
            gaussianTelemetry.factoryPeakReferencedBytesEstimate);
    gaussianTelemetry.zeroCopyProven =
        gaussianTelemetry.valid &&
        gaussianTelemetry.observedCopyOperationCount == 0 &&
        gaussianTelemetry.observedCopyBytes == 0 &&
        trace.wholePayloadCopyCount == 0;

    if (trace.valid && !gaussianTelemetry.valid) {
      const std::string mismatch =
          !traceSumsMatch
              ? "source_bytes"
              : (!traceModelMatches
                     ? "model_bytes(output=" +
                           std::to_string(trace.modelOutputBytes) +
                           ",write=" +
                           std::to_string(trace.modelOutputWriteBytes) +
                           ",metadata=" +
                           std::to_string(
                               trace.modelMetadataBytesEstimate) +
                           ",owned=" +
                           std::to_string(trace.modelOwnedBytesEstimate) +
                           ",selected=" + std::to_string(modelBytes) + ")"
                     : (!tracePeaksOrdered ? "peak_bytes"
                                           : "copy_counters"));
      ++_failures;
      setError(
          "GDGS_COMPOSITE_PREPARE_TRACE_INVALID: " + mismatch,
          selected->token);
      tileLoadResult.state =
          Cesium3DTilesSelection::TileLoadResultState::Failed;
      return asyncSystem.createResolvedFuture(
          Cesium3DTilesSelection::TileLoadResultAndRenderResources{
              std::move(tileLoadResult), nullptr});
    }
    if (options.claimZeroCopy && !gaussianTelemetry.zeroCopyProven) {
      ++_failures;
      setError(
          "GDGS_COMPOSITE_ZERO_COPY_UNPROVEN: observed copies prohibit a zero-copy claim",
          selected->token);
      tileLoadResult.state =
          Cesium3DTilesSelection::TileLoadResultState::Failed;
      return asyncSystem.createResolvedFuture(
          Cesium3DTilesSelection::TileLoadResultAndRenderResources{
              std::move(tileLoadResult), nullptr});
    }
  }
  Payload* payload = new Payload{
      PAYLOAD_MAGIC,
      selected,
      selected->token,
      Payload::Stage::Load,
      options.generation,
      primitiveCount,
      elementCount,
      modelBytes,
      std::move(gaussianAttributeView),
      std::move(gaussianTelemetry)};
  ++_livePayloads;
  setError({});
  return asyncSystem.createResolvedFuture(
      Cesium3DTilesSelection::TileLoadResultAndRenderResources{
          std::move(tileLoadResult), payload});
}

void* CompositePrepareRendererResources::prepareInMainThread(
    Cesium3DTilesSelection::Tile&,
    void* pLoadThreadResult) {
  return prepareInMainThreadInternal(pLoadThreadResult);
}

void* CompositePrepareRendererResources::prepareInMainThreadForTest(
    void* pLoadThreadResult) {
  return prepareInMainThreadInternal(pLoadThreadResult);
}

void* CompositePrepareRendererResources::prepareInMainThreadInternal(
    void* pLoadThreadResult) {
  ++_mainCalls;
  Payload* load = static_cast<Payload*>(pLoadThreadResult);
  if (load == nullptr || load->magic != PAYLOAD_MAGIC ||
      load->stage != Payload::Stage::Load || load->owner == nullptr) {
    ++_failures;
    setError("GDGS_COMPOSITE_LOAD_PAYLOAD: invalid load-thread payload");
    return nullptr;
  }
  const bool ownerIsRegistered = std::ranges::any_of(
      _factories,
      [load](const std::unique_ptr<Factory>& candidate) {
        return candidate.get() == load->owner &&
               candidate->token == load->ownerToken;
      });
  if (!ownerIsRegistered) {
    ++_failures;
    setError(
        "GDGS_COMPOSITE_OWNER_LOST: factory owner is no longer registered",
        load->ownerToken);
    return nullptr;
  }

  Payload* main = new Payload(*load);
  main->stage = Payload::Stage::Main;
  ++_livePayloads;
  load->magic = 0;
  delete load;
  --_livePayloads;
  ++_loadFrees;
  setError({});
  return main;
}

bool CompositePrepareRendererResources::prepareInRenderThreadForTest(
    void* pMainThreadResult) {
  ++_renderCalls;
  Payload* payload = static_cast<Payload*>(pMainThreadResult);
  if (payload == nullptr || payload->magic != PAYLOAD_MAGIC ||
      payload->stage != Payload::Stage::Main || payload->owner == nullptr) {
    ++_failures;
    setError("GDGS_COMPOSITE_MAIN_PAYLOAD: invalid main-thread payload");
    return false;
  }
  const bool ownerIsRegistered = std::ranges::any_of(
      _factories,
      [payload](const std::unique_ptr<Factory>& candidate) {
        return candidate.get() == payload->owner &&
               candidate->token == payload->ownerToken;
      });
  if (!ownerIsRegistered) {
    ++_failures;
    setError(
        "GDGS_COMPOSITE_OWNER_LOST: render upload owner is unavailable",
        payload->ownerToken);
    return false;
  }
  payload->stage = Payload::Stage::Render;
  setError({});
  return true;
}

void CompositePrepareRendererResources::free(
    Cesium3DTilesSelection::Tile&,
    void* pLoadThreadResult,
    void* pMainThreadResult) noexcept {
  freeInternal(pLoadThreadResult, pMainThreadResult);
}

void CompositePrepareRendererResources::freeForTest(
    void* pLoadThreadResult,
    void* pMainThreadResult) noexcept {
  freeInternal(pLoadThreadResult, pMainThreadResult);
}

void CompositePrepareRendererResources::freeInternal(
    void* pLoadThreadResult,
    void* pMainThreadResult) noexcept {
  const auto destroy = [this](void* raw, Payload::Stage expected) {
    Payload* payload = static_cast<Payload*>(raw);
    if (payload == nullptr) {
      return;
    }
    const bool stageMatches =
        payload->stage == expected ||
        (expected == Payload::Stage::Main &&
         payload->stage == Payload::Stage::Render);
    if (payload->magic != PAYLOAD_MAGIC || !stageMatches) {
      ++_failures;
      return;
    }
    const Payload::Stage actualStage = payload->stage;
    payload->magic = 0;
    delete payload;
    --_livePayloads;
    if (actualStage == Payload::Stage::Load) {
      ++_loadFrees;
    } else if (actualStage == Payload::Stage::Render) {
      ++_renderFrees;
    } else {
      ++_mainFrees;
    }
  };
  destroy(pLoadThreadResult, Payload::Stage::Load);
  destroy(pMainThreadResult, Payload::Stage::Main);
}

PreparedPayloadSnapshot
CompositePrepareRendererResources::snapshot(void* pPayload) const {
  const Payload* payload = static_cast<const Payload*>(pPayload);
  if (payload == nullptr || payload->magic != PAYLOAD_MAGIC) {
    return {};
  }
  PreparedPayloadSnapshot result;
  result.valid = true;
  result.ownerToken = payload->ownerToken;
  result.stage =
      payload->stage == Payload::Stage::Load
          ? "load"
          : (payload->stage == Payload::Stage::Main ? "main" : "render");
  result.generation = payload->generation;
  result.primitiveCount = payload->primitiveCount;
  result.elementCount = payload->elementCount;
  result.sourcePayloadBytes = payload->sourcePayloadBytes;
  result.rendererPayloadBytes = sizeof(Payload);
  if (payload->gaussianAttributeView) {
    const gdspatial::experimental::GaussianAttributeView& view =
        *payload->gaussianAttributeView;
    result.hasGaussianAttributeView = true;
    result.attributeSchemaVersion = view.schema_version();
    result.attributeLayoutVersion = view.layout_version();
    result.attributeSourceIdentity = std::string(view.source_identity());
    result.attributeOwnerIdentity = std::string(view.owner_identity());
    result.attributeCount =
        static_cast<uint64_t>(view.attributes().size());
    result.attributeAabbMin = view.aabb_min();
    result.attributeAabbMax = view.aabb_max();
    // The logical descriptor intentionally does not expose mutable storage.
    // Source payload bytes are the exact copied model-buffer total for this
    // spike's copied-buffer profile.
    result.attributeStorageBytes = payload->sourcePayloadBytes;
    result.gaussianTelemetry = payload->gaussianTelemetry;
  }
  return result;
}

std::weak_ptr<const gdspatial::experimental::GaussianAttributeView>
CompositePrepareRendererResources::gaussianAttributeViewForTest(
    void* pPayload) const {
  const Payload* payload = static_cast<const Payload*>(pPayload);
  if (payload == nullptr || payload->magic != PAYLOAD_MAGIC) {
    return {};
  }
  return payload->gaussianAttributeView;
}

CompositePrepareCounters
CompositePrepareRendererResources::counters() const noexcept {
  return CompositePrepareCounters{
      _loadCalls.load(),
      _mainCalls.load(),
      _renderCalls.load(),
      _loadFrees.load(),
      _mainFrees.load(),
      _renderFrees.load(),
      _failures.load(),
      _livePayloads.load()};
}

void CompositePrepareRendererResources::setError(
    std::string error,
    std::string ownerToken) {
  std::scoped_lock lock(_errorMutex);
  _lastError = std::move(error);
  _lastErrorOwner = std::move(ownerToken);
}

std::string CompositePrepareRendererResources::lastError() const {
  std::scoped_lock lock(_errorMutex);
  return _lastError;
}

std::string CompositePrepareRendererResources::lastErrorOwner() const {
  std::scoped_lock lock(_errorMutex);
  return _lastErrorOwner;
}

void CompositePrepareRendererResources::beginShutdown() noexcept {
  _acceptingWork.store(false);
}

bool CompositePrepareRendererResources::isAcceptingWork() const noexcept {
  return _acceptingWork.load();
}

void* CompositePrepareRendererResources::prepareRasterInLoadThread(
    CesiumImage::ImageAsset&,
    const std::any&) {
  return nullptr;
}

void* CompositePrepareRendererResources::prepareRasterInMainThread(
    CesiumRasterOverlays::RasterOverlayTile&,
    void*) {
  return nullptr;
}

void CompositePrepareRendererResources::freeRaster(
    const CesiumRasterOverlays::RasterOverlayTile&,
    void*,
    void*) noexcept {}

void CompositePrepareRendererResources::attachRasterInMainThread(
    const Cesium3DTilesSelection::Tile&,
    int32_t,
    const CesiumRasterOverlays::RasterOverlayTile&,
    void*,
    const glm::dvec2&,
    const glm::dvec2&) {}

void CompositePrepareRendererResources::detachRasterInMainThread(
    const Cesium3DTilesSelection::Tile&,
    int32_t,
    const CesiumRasterOverlays::RasterOverlayTile&,
    void*) noexcept {}

} // namespace gdgs::bridge_spike
