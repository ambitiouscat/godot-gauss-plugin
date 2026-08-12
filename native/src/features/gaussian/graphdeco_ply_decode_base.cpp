#include "features/gaussian/graphdeco_ply_decode_base.h"

#include <CesiumGltf/Accessor.h>
#include <CesiumGltf/Buffer.h>
#include <CesiumGltf/BufferView.h>
#include <CesiumGltf/ExtensionKhrGaussianSplatting.h>
#include <CesiumGltf/Mesh.h>
#include <CesiumGltf/MeshPrimitive.h>
#include <CesiumGltf/Model.h>
#include <CesiumGltf/Node.h>
#include <CesiumGltf/Scene.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gdgs::bridge_spike {
namespace {

constexpr size_t MAX_HEADER_BYTES = 128 * 1024;
constexpr size_t MAX_HEADER_LINE_BYTES = 4096;
constexpr size_t MAX_PROPERTY_COUNT = 64;
constexpr float SH_C0 = 0.28209479177387814F;
constexpr std::string_view KHR_GAUSSIAN = "KHR_gaussian_splatting";

thread_local PlyConversionMetrics g_lastMetrics;
std::mutex g_registrationMutex;

struct Property {
  std::string name;
  size_t scalarIndex = 0;
};

struct ParsedHeader {
  size_t headerBytes = 0;
  uint64_t pointCount = 0;
  std::vector<Property> properties;
  std::unordered_map<std::string, size_t> indices;
  size_t restCount = 0;
  uint32_t shDegree = 0;
};

struct AttributeLayout {
  std::string semantic;
  size_t components = 0;
  size_t byteOffset = 0;
  int32_t accessorIndex = -1;
};

struct ImmediateResult {
  Cesium3DTilesContent::GltfConverterResult result;
  PlyConversionMetrics metrics;
};

std::string primaryDiagnostic(
    const Cesium3DTilesContent::GltfConverterResult& result) {
  return result.errors.errors.empty()
             ? std::string("GDGS_PLY_PREFLIGHT_FAILED")
             : result.errors.errors.front();
}

std::vector<std::string_view> splitTokens(std::string_view line) {
  std::vector<std::string_view> tokens;
  size_t cursor = 0;
  while (cursor < line.size()) {
    while (cursor < line.size() && (line[cursor] == ' ' || line[cursor] == '\t')) {
      ++cursor;
    }
    if (cursor == line.size()) {
      break;
    }
    const size_t start = cursor;
    while (cursor < line.size() && line[cursor] != ' ' && line[cursor] != '\t') {
      ++cursor;
    }
    tokens.emplace_back(line.substr(start, cursor - start));
  }
  return tokens;
}

bool checkedMultiply(size_t left, size_t right, size_t& result) noexcept {
  if (left != 0 && right > std::numeric_limits<size_t>::max() / left) {
    return false;
  }
  result = left * right;
  return true;
}

std::optional<uint64_t> parseCount(
    std::string_view token,
    bool& overflow) noexcept {
  uint64_t value = 0;
  const char* first = token.data();
  const char* last = token.data() + token.size();
  const auto parsed = std::from_chars(first, last, value, 10);
  overflow = parsed.ec == std::errc::result_out_of_range;
  if (parsed.ec != std::errc() || parsed.ptr != last) {
    return std::nullopt;
  }
  return value;
}

void addError(
    Cesium3DTilesContent::GltfConverterResult& result,
    std::string_view code,
    std::string_view detail) {
  result.errors.emplaceError(
      std::string(code) + ": " + std::string(detail));
}

bool beginsWithMagic(const std::span<const std::byte>& content) noexcept {
  if (content.size() < 4) {
    return false;
  }
  const char* bytes = reinterpret_cast<const char*>(content.data());
  return bytes[0] == 'p' && bytes[1] == 'l' && bytes[2] == 'y' &&
         (bytes[3] == '\n' || bytes[3] == '\r');
}

bool parseHeader(
    const std::span<const std::byte>& content,
    ParsedHeader& header,
    Cesium3DTilesContent::GltfConverterResult& result) {
  if (!beginsWithMagic(content)) {
    addError(result, "GDGS_PLY_BAD_MAGIC", "expected exact ply LF or CRLF magic");
    return false;
  }

  const char* bytes = reinterpret_cast<const char*>(content.data());
  size_t cursor = 0;
  size_t lineNumber = 0;
  bool sawPly = false;
  bool sawFormat = false;
  bool sawVertex = false;
  bool sawEndHeader = false;

  while (cursor < content.size()) {
    if (cursor >= MAX_HEADER_BYTES) {
      addError(result, "GDGS_PLY_HEADER_TOO_LARGE", "header exceeds 128 KiB");
      return false;
    }

    const size_t remainingWithinLimit =
        std::min(content.size() - cursor, MAX_HEADER_BYTES - cursor + 1);
    const void* newlinePointer =
        std::memchr(bytes + cursor, '\n', remainingWithinLimit);
    if (newlinePointer == nullptr) {
      addError(result, "GDGS_PLY_HEADER_EOF", "end_header line is incomplete or missing");
      return false;
    }

    const size_t newline =
        static_cast<const char*>(newlinePointer) - bytes;
    size_t lineLength = newline - cursor;
    if (lineLength > 0 && bytes[cursor + lineLength - 1] == '\r') {
      --lineLength;
    }
    if (lineLength > MAX_HEADER_LINE_BYTES) {
      addError(result, "GDGS_PLY_HEADER_LINE_TOO_LONG", "header line exceeds 4096 bytes");
      return false;
    }

    const std::string_view line(bytes + cursor, lineLength);
    cursor = newline + 1;
    ++lineNumber;

    if (!sawPly) {
      if (line != "ply") {
        addError(result, "GDGS_PLY_BAD_MAGIC", "first header line must be ply");
        return false;
      }
      sawPly = true;
      continue;
    }

    const std::vector<std::string_view> tokens = splitTokens(line);
    if (tokens.empty() || tokens[0] == "comment" || tokens[0] == "obj_info") {
      continue;
    }
    if (tokens[0] == "end_header") {
      if (tokens.size() != 1) {
        addError(result, "GDGS_PLY_HEADER_SYNTAX", "end_header must be the only token on its line");
        return false;
      }
      header.headerBytes = cursor;
      sawEndHeader = true;
      break;
    }
    if (tokens[0] == "format") {
      if (sawFormat || tokens.size() != 3 || tokens[2] != "1.0") {
        addError(result, "GDGS_PLY_FORMAT_UNSUPPORTED", "expected one PLY 1.0 format declaration");
        return false;
      }
      sawFormat = true;
      if (tokens[1] == "ascii") {
        addError(result, "GDGS_PLY_FORMAT_ASCII", "ASCII PLY is outside the locked spike profile");
        return false;
      }
      if (tokens[1] == "binary_big_endian") {
        addError(result, "GDGS_PLY_FORMAT_BIG_ENDIAN", "big-endian PLY is outside the locked spike profile");
        return false;
      }
      if (tokens[1] != "binary_little_endian") {
        addError(result, "GDGS_PLY_FORMAT_UNSUPPORTED", "only binary_little_endian 1.0 is supported");
        return false;
      }
      continue;
    }
    if (tokens[0] == "element") {
      if (tokens.size() != 3) {
        addError(result, "GDGS_PLY_HEADER_SYNTAX", "element declaration must have name and count");
        return false;
      }
      if (tokens[1] != "vertex" || sawVertex) {
        addError(result, "GDGS_PLY_ELEMENT_UNSUPPORTED", "the spike accepts exactly one vertex element");
        return false;
      }
      bool countOverflow = false;
      const std::optional<uint64_t> count = parseCount(tokens[2], countOverflow);
      if (!count) {
        addError(
            result,
            countOverflow ? "GDGS_PLY_COUNT_OVERFLOW" : "GDGS_PLY_COUNT_INVALID",
            "vertex count is not a valid uint64");
        return false;
      }
      if (*count == 0) {
        addError(result, "GDGS_PLY_COUNT_INVALID", "vertex count must be positive");
        return false;
      }
      header.pointCount = *count;
      sawVertex = true;
      continue;
    }
    if (tokens[0] == "property") {
      if (!sawVertex) {
        addError(result, "GDGS_PLY_VERTEX_MISSING", "property declared before vertex element");
        return false;
      }
      if (tokens.size() >= 2 && tokens[1] == "list") {
        addError(result, "GDGS_PLY_PROPERTY_LIST", "list properties are not supported");
        return false;
      }
      if (tokens.size() != 3) {
        addError(result, "GDGS_PLY_HEADER_SYNTAX", "scalar property declaration must have type and name");
        return false;
      }
      if (tokens[1] != "float" && tokens[1] != "float32") {
        addError(result, "GDGS_PLY_PROPERTY_TYPE", "GraphDECO vertex properties must be float32");
        return false;
      }
      if (header.properties.size() >= MAX_PROPERTY_COUNT) {
        addError(result, "GDGS_PLY_PROPERTY_LIMIT", "property count exceeds the locked limit of 64");
        return false;
      }
      const std::string name(tokens[2]);
      if (header.indices.contains(name)) {
        addError(result, "GDGS_PLY_PROPERTY_DUPLICATE", "duplicate vertex property name");
        return false;
      }
      const size_t scalarIndex = header.properties.size();
      header.indices.emplace(name, scalarIndex);
      header.properties.push_back(Property{name, scalarIndex});
      continue;
    }

    addError(
        result,
        "GDGS_PLY_HEADER_SYNTAX",
        "unsupported header directive on line " + std::to_string(lineNumber));
    return false;
  }

  if (!sawEndHeader) {
    addError(result, "GDGS_PLY_HEADER_EOF", "end_header was not found");
    return false;
  }
  if (!sawFormat) {
    addError(result, "GDGS_PLY_FORMAT_UNSUPPORTED", "format declaration is missing");
    return false;
  }
  if (!sawVertex) {
    addError(result, "GDGS_PLY_VERTEX_MISSING", "vertex element is missing");
    return false;
  }

  constexpr std::array<std::string_view, 14> required{
      "x",       "y",       "z",       "f_dc_0", "f_dc_1",
      "f_dc_2",  "opacity", "scale_0", "scale_1", "scale_2",
      "rot_0",   "rot_1",   "rot_2",   "rot_3"};
  for (const std::string_view name : required) {
    if (!header.indices.contains(std::string(name))) {
      addError(
          result,
          "GDGS_PLY_PROPERTY_MISSING",
          "required property is missing: " + std::string(name));
      return false;
    }
  }

  std::vector<size_t> restIndices;
  for (const Property& property : header.properties) {
    constexpr std::string_view prefix = "f_rest_";
    if (!std::string_view(property.name).starts_with(prefix)) {
      continue;
    }
    bool suffixOverflow = false;
    const std::optional<uint64_t> suffix =
        parseCount(std::string_view(property.name).substr(prefix.size()), suffixOverflow);
    if (!suffix || suffixOverflow || *suffix >= 45) {
      addError(result, "GDGS_PLY_SH_LAYOUT", "invalid f_rest property suffix");
      return false;
    }
    restIndices.push_back(static_cast<size_t>(*suffix));
  }
  std::sort(restIndices.begin(), restIndices.end());
  for (size_t i = 0; i < restIndices.size(); ++i) {
    if (restIndices[i] != i) {
      addError(result, "GDGS_PLY_SH_LAYOUT", "f_rest properties must be contiguous from zero");
      return false;
    }
  }
  header.restCount = restIndices.size();
  if (header.restCount == 0) {
    header.shDegree = 0;
  } else if (header.restCount == 9) {
    header.shDegree = 1;
  } else if (header.restCount == 24) {
    header.shDegree = 2;
  } else if (header.restCount == 45) {
    header.shDegree = 3;
  } else {
    addError(result, "GDGS_PLY_SH_LAYOUT", "f_rest count must be 0, 9, 24, or 45");
    return false;
  }

  return true;
}

bool validatePayloadShape(
    const std::span<const std::byte>& content,
    const ParsedHeader& header,
    Cesium3DTilesContent::GltfConverterResult& result,
    PlyConversionMetrics& metrics) {
  metrics.headerBytesRead = static_cast<uint64_t>(header.headerBytes);
  metrics.pointCount = header.pointCount;
  metrics.propertyCount =
      static_cast<uint64_t>(header.properties.size());
  metrics.shDegree = header.shDegree;

  size_t recordStride = 0;
  if (!checkedMultiply(header.properties.size(), sizeof(float), recordStride)) {
    addError(result, "GDGS_PLY_SIZE_OVERFLOW", "record stride overflow");
    return false;
  }
  size_t payloadBytes = 0;
  if (header.pointCount > std::numeric_limits<size_t>::max() ||
      !checkedMultiply(
          static_cast<size_t>(header.pointCount), recordStride, payloadBytes)) {
    addError(result, "GDGS_PLY_SIZE_OVERFLOW", "vertex payload size overflow");
    return false;
  }
  if (header.pointCount > MAX_PLY_POINTS) {
    addError(result, "GDGS_PLY_COUNT_EXCESSIVE", "vertex count exceeds 4,000,000");
    return false;
  }
  if (payloadBytes > std::numeric_limits<size_t>::max() - header.headerBytes) {
    addError(result, "GDGS_PLY_SIZE_OVERFLOW", "total input size overflow");
    return false;
  }
  const size_t expectedSize = header.headerBytes + payloadBytes;
  if (content.size() < expectedSize) {
    addError(result, "GDGS_PLY_TRUNCATED", "vertex payload is shorter than declared");
    return false;
  }
  if (content.size() > expectedSize) {
    addError(result, "GDGS_PLY_TRAILING_DATA", "unexpected bytes follow the vertex payload");
    return false;
  }
  metrics.payloadBytesRead = static_cast<uint64_t>(payloadBytes);
  return true;
}

float loadLittleEndianFloat(const std::byte* source) noexcept {
  const uint32_t bits =
      static_cast<uint32_t>(std::to_integer<uint8_t>(source[0])) |
      (static_cast<uint32_t>(std::to_integer<uint8_t>(source[1])) << 8U) |
      (static_cast<uint32_t>(std::to_integer<uint8_t>(source[2])) << 16U) |
      (static_cast<uint32_t>(std::to_integer<uint8_t>(source[3])) << 24U);
  float value = 0.0F;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

float sigmoid(float value) noexcept {
  if (value >= 0.0F) {
    return 1.0F / (1.0F + std::exp(-value));
  }
  const float exponential = std::exp(value);
  return exponential / (1.0F + exponential);
}

float srgbToLinear(float value) noexcept {
  if (value <= 0.04045F) {
    return value / 12.92F;
  }
  return std::pow((value + 0.055F) / 1.055F, 2.4F);
}

void writeFloats(
    std::vector<std::byte>& destination,
    size_t byteOffset,
    const float* values,
    size_t count) {
  std::memcpy(
      destination.data() + byteOffset,
      values,
      count * sizeof(float));
}

AttributeLayout addFloatAttribute(
    CesiumGltf::Model& model,
    CesiumGltf::MeshPrimitive& primitive,
    std::string semantic,
    size_t components,
    uint64_t pointCount,
    size_t& nextByteOffset) {
  nextByteOffset = (nextByteOffset + 3U) & ~size_t(3U);
  const size_t byteLength =
      static_cast<size_t>(pointCount) * components * sizeof(float);

  CesiumGltf::BufferView& view = model.bufferViews.emplace_back();
  view.buffer = 0;
  view.byteOffset = static_cast<int64_t>(nextByteOffset);
  view.byteLength = static_cast<int64_t>(byteLength);
  view.target = CesiumGltf::BufferView::Target::ARRAY_BUFFER;

  CesiumGltf::Accessor& accessor = model.accessors.emplace_back();
  accessor.bufferView = static_cast<int32_t>(model.bufferViews.size() - 1);
  accessor.byteOffset = 0;
  accessor.componentType = CesiumGltf::Accessor::ComponentType::FLOAT;
  accessor.normalized = false;
  accessor.count = static_cast<int64_t>(pointCount);
  if (components == 1) {
    accessor.type = CesiumGltf::Accessor::Type::SCALAR;
  } else if (components == 3) {
    accessor.type = CesiumGltf::Accessor::Type::VEC3;
  } else {
    accessor.type = CesiumGltf::Accessor::Type::VEC4;
  }

  const int32_t accessorIndex = static_cast<int32_t>(model.accessors.size() - 1);
  primitive.attributes.emplace(semantic, accessorIndex);
  AttributeLayout layout{
      std::move(semantic), components, nextByteOffset, accessorIndex};
  nextByteOffset += byteLength;
  return layout;
}

ImmediateResult convertImmediate(const std::span<const std::byte>& content) {
  const auto started = std::chrono::steady_clock::now();
  ImmediateResult immediate;
  immediate.metrics.inputBytes = static_cast<uint64_t>(content.size());
  immediate.metrics.inputSpanAcquisitions = 1;

  const auto finish = [&]() {
    immediate.metrics.conversionMicroseconds = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - started)
            .count());
    immediate.metrics.peakReferencedCpuBytesEstimate =
        immediate.metrics.peakOwnedCpuBytesEstimate + immediate.metrics.inputBytes;
  };

  ParsedHeader header;
  if (!parseHeader(content, header, immediate.result)) {
    finish();
    return immediate;
  }
  if (!validatePayloadShape(
          content,
          header,
          immediate.result,
          immediate.metrics)) {
    finish();
    return immediate;
  }
  const size_t payloadBytes =
      static_cast<size_t>(immediate.metrics.payloadBytesRead);
  const size_t recordStride =
      header.properties.size() * sizeof(float);

  CesiumGltf::Model model;
  model.asset.version = "2.0";
  model.asset.generator = PLY_BRIDGE_PROFILE;
  model.extensionsUsed.emplace_back(KHR_GAUSSIAN);
  model.extensionsRequired.emplace_back(KHR_GAUSSIAN);
  model.buffers.emplace_back();
  model.bufferViews.reserve(21);
  model.accessors.reserve(21);
  model.meshes.emplace_back();
  CesiumGltf::MeshPrimitive& primitive =
      model.meshes.back().primitives.emplace_back();
  primitive.mode = CesiumGltf::MeshPrimitive::Mode::POINTS;
  CesiumGltf::ExtensionKhrGaussianSplatting& extension =
      primitive.addExtension<CesiumGltf::ExtensionKhrGaussianSplatting>();
  extension.kernel = CesiumGltf::ExtensionKhrGaussianSplatting::Kernel::ellipse;
  extension.colorSpace = CesiumGltf::ExtensionKhrGaussianSplatting::ColorSpace::srgb_rec709_display;
  extension.projection = CesiumGltf::ExtensionKhrGaussianSplatting::Projection::perspective;
  extension.sortingMethod = CesiumGltf::ExtensionKhrGaussianSplatting::SortingMethod::cameraDistance;

  model.nodes.emplace_back().mesh = 0;
  model.scenes.emplace_back().nodes.emplace_back(0);
  model.scene = 0;

  size_t outputBytes = 0;
  const AttributeLayout position = addFloatAttribute(
      model, primitive, "POSITION", 3, header.pointCount, outputBytes);
  const AttributeLayout color = addFloatAttribute(
      model, primitive, "COLOR_0", 4, header.pointCount, outputBytes);
  const AttributeLayout scale = addFloatAttribute(
      model,
      primitive,
      "KHR_gaussian_splatting:SCALE",
      3,
      header.pointCount,
      outputBytes);
  const AttributeLayout rotation = addFloatAttribute(
      model,
      primitive,
      "KHR_gaussian_splatting:ROTATION",
      4,
      header.pointCount,
      outputBytes);
  const AttributeLayout opacity = addFloatAttribute(
      model,
      primitive,
      "KHR_gaussian_splatting:OPACITY",
      1,
      header.pointCount,
      outputBytes);
  const AttributeLayout sh0 = addFloatAttribute(
      model,
      primitive,
      "KHR_gaussian_splatting:SH_DEGREE_0_COEF_0",
      3,
      header.pointCount,
      outputBytes);

  std::vector<AttributeLayout> restLayouts;
  restLayouts.reserve(header.restCount / 3);
  const size_t coefficientsPerChannel = header.restCount / 3;
  for (size_t coefficient = 0; coefficient < coefficientsPerChannel; ++coefficient) {
    uint32_t degree = 0;
    size_t coefficientWithinDegree = 0;
    if (coefficient < 3) {
      degree = 1;
      coefficientWithinDegree = coefficient;
    } else if (coefficient < 8) {
      degree = 2;
      coefficientWithinDegree = coefficient - 3;
    } else {
      degree = 3;
      coefficientWithinDegree = coefficient - 8;
    }
    restLayouts.emplace_back(addFloatAttribute(
        model,
        primitive,
        "KHR_gaussian_splatting:SH_DEGREE_" + std::to_string(degree) +
            "_COEF_" + std::to_string(coefficientWithinDegree),
        3,
        header.pointCount,
        outputBytes));
  }

  CesiumGltf::Buffer& outputBuffer = model.buffers.front();
  outputBuffer.cesium.data.resize(outputBytes);
  outputBuffer.byteLength = static_cast<int64_t>(outputBytes);
  immediate.metrics.outputAllocations = outputBytes == 0 ? 0 : 1;
  immediate.metrics.outputPayloadBytes = static_cast<uint64_t>(outputBytes);

  const auto propertyIndex = [&header](std::string_view name) {
    return header.indices.at(std::string(name));
  };
  const std::array<size_t, 3> positionIndices{
      propertyIndex("x"), propertyIndex("y"), propertyIndex("z")};
  const std::array<size_t, 3> dcIndices{
      propertyIndex("f_dc_0"),
      propertyIndex("f_dc_1"),
      propertyIndex("f_dc_2")};
  const size_t opacityIndex = propertyIndex("opacity");
  const std::array<size_t, 3> scaleIndices{
      propertyIndex("scale_0"),
      propertyIndex("scale_1"),
      propertyIndex("scale_2")};
  const std::array<size_t, 4> rotationIndices{
      propertyIndex("rot_0"),
      propertyIndex("rot_1"),
      propertyIndex("rot_2"),
      propertyIndex("rot_3")};
  std::array<size_t, 45> restIndices{};
  for (size_t i = 0; i < header.restCount; ++i) {
    restIndices[i] = propertyIndex("f_rest_" + std::to_string(i));
  }

  std::array<float, MAX_PROPERTY_COUNT> record{};
  std::array<double, 3> boundsMin{
      std::numeric_limits<double>::infinity(),
      std::numeric_limits<double>::infinity(),
      std::numeric_limits<double>::infinity()};
  std::array<double, 3> boundsMax{
      -std::numeric_limits<double>::infinity(),
      -std::numeric_limits<double>::infinity(),
      -std::numeric_limits<double>::infinity()};

  const std::byte* payload = content.data() + header.headerBytes;
  for (size_t point = 0; point < static_cast<size_t>(header.pointCount); ++point) {
    const std::byte* sourceRecord = payload + point * recordStride;
    for (size_t property = 0; property < header.properties.size(); ++property) {
      const float value =
          loadLittleEndianFloat(sourceRecord + property * sizeof(float));
      ++immediate.metrics.scalarReads;
      immediate.metrics.scalarCopyBytes += sizeof(float);
      if (!std::isfinite(value)) {
        addError(immediate.result, "GDGS_PLY_NONFINITE", "all vertex float values must be finite");
        finish();
        return immediate;
      }
      record[property] = value;
    }

    const std::array<float, 3> pointPosition{
        record[positionIndices[0]],
        record[positionIndices[1]],
        record[positionIndices[2]]};
    for (size_t component = 0; component < 3; ++component) {
      boundsMin[component] = std::min(
          boundsMin[component], static_cast<double>(pointPosition[component]));
      boundsMax[component] = std::max(
          boundsMax[component], static_cast<double>(pointPosition[component]));
    }

    const std::array<float, 3> dc{
        record[dcIndices[0]], record[dcIndices[1]], record[dcIndices[2]]};
    const float linearOpacity = sigmoid(record[opacityIndex]);
    std::array<float, 4> fallbackColor{};
    for (size_t component = 0; component < 3; ++component) {
      const float reconstructed =
          std::clamp(0.5F + SH_C0 * dc[component], 0.0F, 1.0F);
      fallbackColor[component] = srgbToLinear(reconstructed);
    }
    fallbackColor[3] = linearOpacity;

    std::array<float, 3> linearScale{};
    for (size_t component = 0; component < 3; ++component) {
      linearScale[component] = std::exp(record[scaleIndices[component]]);
      if (!std::isfinite(linearScale[component]) || linearScale[component] <= 0.0F) {
        addError(immediate.result, "GDGS_PLY_SCALE_RANGE", "activated scale must be finite and positive");
        finish();
        return immediate;
      }
    }

    const double rotationNormSquared =
        static_cast<double>(record[rotationIndices[0]]) * record[rotationIndices[0]] +
        static_cast<double>(record[rotationIndices[1]]) * record[rotationIndices[1]] +
        static_cast<double>(record[rotationIndices[2]]) * record[rotationIndices[2]] +
        static_cast<double>(record[rotationIndices[3]]) * record[rotationIndices[3]];
    if (!std::isfinite(rotationNormSquared) || rotationNormSquared <= 1.0e-20) {
      addError(immediate.result, "GDGS_PLY_ROTATION_ZERO", "rotation quaternion has zero length");
      finish();
      return immediate;
    }
    const float inverseNorm =
        static_cast<float>(1.0 / std::sqrt(rotationNormSquared));
    const std::array<float, 4> gltfRotation{
        record[rotationIndices[1]] * inverseNorm,
        record[rotationIndices[2]] * inverseNorm,
        record[rotationIndices[3]] * inverseNorm,
        record[rotationIndices[0]] * inverseNorm};

    writeFloats(
        outputBuffer.cesium.data,
        position.byteOffset + point * 3 * sizeof(float),
        pointPosition.data(),
        pointPosition.size());
    writeFloats(
        outputBuffer.cesium.data,
        color.byteOffset + point * 4 * sizeof(float),
        fallbackColor.data(),
        fallbackColor.size());
    writeFloats(
        outputBuffer.cesium.data,
        scale.byteOffset + point * 3 * sizeof(float),
        linearScale.data(),
        linearScale.size());
    writeFloats(
        outputBuffer.cesium.data,
        rotation.byteOffset + point * 4 * sizeof(float),
        gltfRotation.data(),
        gltfRotation.size());
    writeFloats(
        outputBuffer.cesium.data,
        opacity.byteOffset + point * sizeof(float),
        &linearOpacity,
        1);
    writeFloats(
        outputBuffer.cesium.data,
        sh0.byteOffset + point * 3 * sizeof(float),
        dc.data(),
        dc.size());

    for (size_t coefficient = 0; coefficient < coefficientsPerChannel; ++coefficient) {
      const std::array<float, 3> coefficientRgb{
          record[restIndices[coefficient]],
          record[restIndices[coefficient + coefficientsPerChannel]],
          record[restIndices[coefficient + coefficientsPerChannel * 2]]};
      const AttributeLayout& layout = restLayouts[coefficient];
      writeFloats(
          outputBuffer.cesium.data,
          layout.byteOffset + point * 3 * sizeof(float),
          coefficientRgb.data(),
          coefficientRgb.size());
    }
  }

  immediate.metrics.payloadBytesRead = static_cast<uint64_t>(payloadBytes);
  immediate.metrics.outputWriteOperations =
      header.pointCount * static_cast<uint64_t>(6 + restLayouts.size());
  immediate.metrics.outputWriteBytes = static_cast<uint64_t>(outputBytes);
  immediate.metrics.wholePayloadCopies = 0;
  CesiumGltf::Accessor& positionAccessor =
      model.accessors[static_cast<size_t>(position.accessorIndex)];
  positionAccessor.min.assign(boundsMin.begin(), boundsMin.end());
  positionAccessor.max.assign(boundsMax.begin(), boundsMax.end());

  immediate.metrics.modelMetadataBytesEstimate = static_cast<uint64_t>(
      model.getSizeBytes() + extension.getSizeBytes());
  immediate.metrics.modelBytes =
      immediate.metrics.modelMetadataBytesEstimate +
      immediate.metrics.outputPayloadBytes;
  uint64_t headerWorkingBytes = sizeof(ParsedHeader);
  for (const Property& property : header.properties) {
    headerWorkingBytes += sizeof(Property) + property.name.capacity();
  }
  immediate.metrics.peakOwnedCpuBytesEstimate =
      immediate.metrics.modelBytes + headerWorkingBytes + sizeof(record);
  immediate.metrics.converterLocalModelMoves = 1;
  immediate.result.model.emplace(std::move(model));
  immediate.metrics.success = true;
  finish();
  return immediate;
}

std::array<std::byte, 4> magicBytes(char fourth) {
  return {
      std::byte{'p'},
      std::byte{'l'},
      std::byte{'y'},
      static_cast<std::byte>(static_cast<unsigned char>(fourth))};
}

} // namespace

PlyPreflightResult
preflightGraphdecoPly(const std::span<const std::byte>& content) {
  PlyPreflightResult result;
  result.inputBytes = static_cast<uint64_t>(content.size());
  Cesium3DTilesContent::GltfConverterResult diagnostics;
  ParsedHeader header;
  PlyConversionMetrics metrics;
  metrics.inputBytes = result.inputBytes;
  if (!parseHeader(content, header, diagnostics) ||
      !validatePayloadShape(content, header, diagnostics, metrics)) {
    result.diagnostic = primaryDiagnostic(diagnostics);
    return result;
  }
  result.success = true;
  result.headerBytes = metrics.headerBytesRead;
  result.payloadBytes = metrics.payloadBytesRead;
  result.pointCount = metrics.pointCount;
  result.propertyCount = metrics.propertyCount;
  result.shDegree = metrics.shDegree;
  return result;
}

RegistrationResult registerGraphdecoPlyConverters() {
  std::scoped_lock lock(g_registrationMutex);
  using Cesium3DTilesContent::GltfConverters;
  const auto lf = magicBytes('\n');
  const auto cr = magicBytes('\r');
  const GltfConverters::ConverterFunction lfCurrent =
      GltfConverters::getConverterByMagic(lf);
  const GltfConverters::ConverterFunction crCurrent =
      GltfConverters::getConverterByMagic(cr);
  const GltfConverters::ConverterFunction extensionCurrent =
      GltfConverters::getConverterByFileExtension("probe.ply");

  const auto conflicts = [](GltfConverters::ConverterFunction current) {
    return current != nullptr && current != &convertGraphdecoPly;
  };
  if (conflicts(lfCurrent) || conflicts(crCurrent) || conflicts(extensionCurrent)) {
    return {
        RegistrationStatus::Conflict,
        "GDGS_PLY_REGISTRATION_CONFLICT: an exact PLY key already belongs to another converter"};
  }

  const bool complete = lfCurrent == &convertGraphdecoPly &&
                        crCurrent == &convertGraphdecoPly &&
                        extensionCurrent == &convertGraphdecoPly;
  if (complete) {
    return {
        RegistrationStatus::AlreadyRegistered,
        "GDGS_PLY_REGISTRATION_IDEMPOTENT: exact registrations already match"};
  }

  if (lfCurrent == nullptr) {
    GltfConverters::registerMagic("ply\n", &convertGraphdecoPly);
  }
  if (crCurrent == nullptr) {
    GltfConverters::registerMagic("ply\r", &convertGraphdecoPly);
  }
  if (extensionCurrent == nullptr) {
    GltfConverters::registerFileExtension(".ply", &convertGraphdecoPly);
  }
  return {
      RegistrationStatus::Registered,
      "GDGS_PLY_REGISTRATION_OK: LF, CRLF, and .ply fallback registered"};
}

CesiumAsync::Future<Cesium3DTilesContent::GltfConverterResult>
convertGraphdecoPly(
    const std::span<const std::byte>& content,
    const CesiumGltfReader::GltfReaderOptions&,
    const Cesium3DTilesContent::AssetFetcher& assetFetcher) {
  ImmediateResult immediate = convertImmediate(content);
  g_lastMetrics = immediate.metrics;
  return assetFetcher.asyncSystem.createResolvedFuture(
      std::move(immediate.result));
}

const PlyConversionMetrics& getLastPlyConversionMetrics() noexcept {
  return g_lastMetrics;
}

const char* registrationStatusName(RegistrationStatus status) noexcept {
  switch (status) {
  case RegistrationStatus::Registered:
    return "registered";
  case RegistrationStatus::AlreadyRegistered:
    return "already_registered";
  case RegistrationStatus::Conflict:
    return "conflict";
  }
  return "unknown";
}

} // namespace gdgs::bridge_spike
