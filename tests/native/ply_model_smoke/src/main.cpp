#include "graphdeco_ply_to_gltf.h"

#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/ITaskProcessor.h>
#include <CesiumGeometry/Axis.h>
#include <CesiumGltf/ExtensionKhrGaussianSplatting.h>
#include <CesiumGltf/Model.h>
#include <CesiumGltfReader/GltfReader.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

constexpr float SH_C0 = 0.28209479177387814F;

class InlineTaskProcessor final : public CesiumAsync::ITaskProcessor {
public:
  void startTask(std::function<void()> task) override { task(); }
};

CesiumAsync::Future<Cesium3DTilesContent::GltfConverterResult>
conflictingPlyConverter(
    const std::span<const std::byte>& content,
    const CesiumGltfReader::GltfReaderOptions& options,
    const Cesium3DTilesContent::AssetFetcher& assetFetcher) {
  return gdgs::bridge_spike::convertGraphdecoPly(
      content, options, assetFetcher);
}

struct TestState {
  uint64_t checks = 0;
  uint64_t passed = 0;
  std::vector<std::string> failures;

  void expect(bool condition, std::string name) {
    ++checks;
    if (condition) {
      ++passed;
      return;
    }
    failures.emplace_back(std::move(name));
  }
};

struct FixtureOptions {
  std::string newline = "\n";
  std::string format = "binary_little_endian";
  size_t restCount = 0;
  std::string omitProperty;
  bool addListProperty = false;
  std::string countText = "2";
  std::unordered_map<std::string, float> overrides;
};

void appendLittleEndianFloat(std::vector<std::byte>& bytes, float value) {
  const uint32_t bits = std::bit_cast<uint32_t>(value);
  bytes.emplace_back(static_cast<std::byte>(bits & 0xffU));
  bytes.emplace_back(static_cast<std::byte>((bits >> 8U) & 0xffU));
  bytes.emplace_back(static_cast<std::byte>((bits >> 16U) & 0xffU));
  bytes.emplace_back(static_cast<std::byte>((bits >> 24U) & 0xffU));
}

size_t parseRestIndex(std::string_view name) {
  constexpr std::string_view prefix = "f_rest_";
  size_t result = 0;
  for (const char digit : name.substr(prefix.size())) {
    result = result * 10 + static_cast<size_t>(digit - '0');
  }
  return result;
}

float fixtureValue(
    std::string_view property,
    size_t point,
    const FixtureOptions& options) {
  const auto override = options.overrides.find(std::string(property));
  if (override != options.overrides.end()) {
    return override->second;
  }

  if (property == "x") {
    return point == 0 ? 1.0F : -4.0F;
  }
  if (property == "y") {
    return point == 0 ? 2.0F : 5.0F;
  }
  if (property == "z") {
    return point == 0 ? 3.0F : -6.0F;
  }
  if (property == "nx" || property == "ny" || property == "nz") {
    return 0.0F;
  }
  if (property == "f_dc_0") {
    return point == 0 ? 0.0F : 0.5F;
  }
  if (property == "f_dc_1") {
    return point == 0 ? 1.0F : -0.5F;
  }
  if (property == "f_dc_2") {
    return point == 0 ? -1.0F : 2.0F;
  }
  if (property.starts_with("f_rest_")) {
    return static_cast<float>(parseRestIndex(property) + 1) +
           static_cast<float>(point) * 0.25F;
  }
  if (property == "opacity") {
    return point == 0 ? 0.0F : std::log(3.0F);
  }
  if (property == "scale_0") {
    return point == 0 ? std::log(2.0F) : std::log(0.5F);
  }
  if (property == "scale_1") {
    return point == 0 ? std::log(3.0F) : 0.0F;
  }
  if (property == "scale_2") {
    return point == 0 ? std::log(4.0F) : std::log(8.0F);
  }
  if (property == "rot_0") {
    return point == 0 ? 2.0F : 1.0F;
  }
  if (property == "rot_1") {
    return point == 0 ? 0.0F : 2.0F;
  }
  if (property == "rot_2") {
    return point == 0 ? 0.0F : 3.0F;
  }
  if (property == "rot_3") {
    return point == 0 ? 0.0F : 4.0F;
  }
  return 0.0F;
}

std::vector<std::string> fixtureProperties(size_t restCount) {
  std::vector<std::string> properties{
      "x",      "y",      "z",      "nx",      "ny",      "nz",
      "f_dc_0", "f_dc_1", "f_dc_2"};
  for (size_t i = 0; i < restCount; ++i) {
    properties.emplace_back("f_rest_" + std::to_string(i));
  }
  properties.insert(
      properties.end(),
      {"opacity",
       "scale_0",
       "scale_1",
       "scale_2",
       "rot_0",
       "rot_1",
       "rot_2",
       "rot_3"});
  return properties;
}

std::vector<std::byte> makeFixture(const FixtureOptions& options) {
  std::vector<std::string> properties = fixtureProperties(options.restCount);
  if (!options.omitProperty.empty()) {
    std::erase(properties, options.omitProperty);
  }

  std::string header;
  const auto addLine = [&header, &options](const std::string& line) {
    header += line;
    header += options.newline;
  };
  addLine("ply");
  addLine("format " + options.format + " 1.0");
  addLine("comment self-generated MIT fixture for gdgs native smoke");
  addLine("element vertex " + options.countText);
  for (const std::string& property : properties) {
    addLine("property float " + property);
  }
  if (options.addListProperty) {
    addLine("property list uchar int vertex_indices");
  }
  addLine("end_header");

  std::vector<std::byte> bytes;
  bytes.reserve(header.size() + properties.size() * 2 * sizeof(float));
  for (const char value : header) {
    bytes.emplace_back(static_cast<std::byte>(value));
  }
  for (size_t point = 0; point < 2; ++point) {
    for (const std::string& property : properties) {
      appendLittleEndianFloat(
          bytes, fixtureValue(property, point, options));
    }
  }
  return bytes;
}

bool writeFixture(
    const std::filesystem::path& path,
    const std::vector<std::byte>& bytes) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    return false;
  }
  output.write(
      reinterpret_cast<const char*>(bytes.data()),
      static_cast<std::streamsize>(bytes.size()));
  return output.good();
}

bool nearlyEqual(float left, float right, float tolerance = 1.0e-5F) {
  return std::abs(left - right) <= tolerance;
}

float srgbToLinear(float value) {
  if (value <= 0.04045F) {
    return value / 12.92F;
  }
  return std::pow((value + 0.055F) / 1.055F, 2.4F);
}

bool containsString(
    const std::vector<std::string>& values,
    std::string_view expected) {
  return std::ranges::find(values, expected) != values.end();
}

std::optional<std::vector<float>> readAttribute(
    const CesiumGltf::Model& model,
    std::string_view semantic) {
  if (model.meshes.size() != 1 || model.meshes[0].primitives.size() != 1) {
    return std::nullopt;
  }
  const CesiumGltf::MeshPrimitive& primitive = model.meshes[0].primitives[0];
  const auto attribute = primitive.attributes.find(std::string(semantic));
  if (attribute == primitive.attributes.end() || attribute->second < 0 ||
      static_cast<size_t>(attribute->second) >= model.accessors.size()) {
    return std::nullopt;
  }
  const CesiumGltf::Accessor& accessor =
      model.accessors[static_cast<size_t>(attribute->second)];
  if (accessor.componentType != CesiumGltf::Accessor::ComponentType::FLOAT ||
      accessor.bufferView < 0 ||
      static_cast<size_t>(accessor.bufferView) >= model.bufferViews.size()) {
    return std::nullopt;
  }
  const CesiumGltf::BufferView& view =
      model.bufferViews[static_cast<size_t>(accessor.bufferView)];
  if (view.buffer < 0 || static_cast<size_t>(view.buffer) >= model.buffers.size()) {
    return std::nullopt;
  }
  size_t components = 0;
  if (accessor.type == CesiumGltf::Accessor::Type::SCALAR) {
    components = 1;
  } else if (accessor.type == CesiumGltf::Accessor::Type::VEC3) {
    components = 3;
  } else if (accessor.type == CesiumGltf::Accessor::Type::VEC4) {
    components = 4;
  } else {
    return std::nullopt;
  }
  if (accessor.count < 0) {
    return std::nullopt;
  }
  const size_t count = static_cast<size_t>(accessor.count) * components;
  const size_t offset =
      static_cast<size_t>(view.byteOffset + accessor.byteOffset);
  const size_t byteLength = count * sizeof(float);
  const std::vector<std::byte>& data =
      model.buffers[static_cast<size_t>(view.buffer)].cesium.data;
  if (offset > data.size() || byteLength > data.size() - offset) {
    return std::nullopt;
  }
  std::vector<float> values(count);
  std::memcpy(values.data(), data.data() + offset, byteLength);
  return values;
}

void validateModel(
    const CesiumGltf::Model& model,
    uint32_t expectedShDegree,
    TestState& state) {
  const size_t expectedRestAccessors =
      expectedShDegree == 0 ? 0 : (expectedShDegree == 1 ? 3 : (expectedShDegree == 2 ? 8 : 15));
  state.expect(model.asset.version == "2.0", "model asset version");
  state.expect(
      model.asset.generator &&
          *model.asset.generator == gdgs::bridge_spike::PLY_BRIDGE_PROFILE,
      "model generator profile");
  state.expect(model.meshes.size() == 1, "one mesh");
  state.expect(model.nodes.size() == 1 && model.nodes[0].mesh == 0, "one mesh node");
  state.expect(
      model.scenes.size() == 1 && model.scene == 0 &&
          model.scenes[0].nodes == std::vector<int32_t>{0},
      "one default scene");
  state.expect(
      containsString(model.extensionsUsed, "KHR_gaussian_splatting"),
      "KHR extension used");
  state.expect(
      containsString(model.extensionsRequired, "KHR_gaussian_splatting"),
      "KHR extension required");
  state.expect(
      !containsString(model.extensionsUsed, "ply") &&
          !containsString(model.extensionsRequired, "ply"),
      "no fake ply extension");

  if (model.meshes.empty() || model.meshes[0].primitives.empty()) {
    return;
  }
  const CesiumGltf::MeshPrimitive& primitive = model.meshes[0].primitives[0];
  state.expect(
      primitive.mode == CesiumGltf::MeshPrimitive::Mode::POINTS,
      "primitive mode points");
  state.expect(
      primitive.attributes.size() == 6 + expectedRestAccessors,
      "expected attribute count");
  const CesiumGltf::ExtensionKhrGaussianSplatting* extension =
      primitive.getExtension<CesiumGltf::ExtensionKhrGaussianSplatting>();
  state.expect(extension != nullptr, "typed KHR primitive extension");
  if (extension) {
    state.expect(extension->kernel == "ellipse", "ellipse kernel");
    state.expect(
        extension->colorSpace == "srgb_rec709_display",
        "GraphDECO SH color space");
    state.expect(extension->projection == "perspective", "perspective projection");
    state.expect(extension->sortingMethod == "cameraDistance", "camera distance sorting");
  }

  bool allAligned = true;
  bool allCountsTwo = true;
  for (const CesiumGltf::Accessor& accessor : model.accessors) {
    allCountsTwo = allCountsTwo && accessor.count == 2;
    if (accessor.bufferView < 0 ||
        static_cast<size_t>(accessor.bufferView) >= model.bufferViews.size()) {
      allAligned = false;
      continue;
    }
    const CesiumGltf::BufferView& view =
        model.bufferViews[static_cast<size_t>(accessor.bufferView)];
    allAligned = allAligned && view.byteOffset % 4 == 0 &&
                 accessor.byteOffset % 4 == 0;
  }
  state.expect(allAligned, "all float accessors four-byte aligned");
  state.expect(allCountsTwo, "all accessor counts equal point count");

  const auto positions = readAttribute(model, "POSITION");
  state.expect(positions && positions->size() == 6, "position accessor readable");
  if (positions && positions->size() == 6) {
    state.expect(
        (*positions)[0] == 1.0F && (*positions)[1] == 2.0F &&
            (*positions)[2] == 3.0F && (*positions)[3] == -4.0F &&
            (*positions)[4] == 5.0F && (*positions)[5] == -6.0F,
        "identity coordinate convention");
  }

  const auto positionAttribute = primitive.attributes.find("POSITION");
  if (positionAttribute != primitive.attributes.end()) {
    const CesiumGltf::Accessor& accessor =
        model.accessors[static_cast<size_t>(positionAttribute->second)];
    state.expect(
        accessor.min == std::vector<double>{-4.0, 2.0, -6.0} &&
            accessor.max == std::vector<double>{1.0, 5.0, 3.0},
        "position bounds");
  }

  const auto scales =
      readAttribute(model, "KHR_gaussian_splatting:SCALE");
  state.expect(scales && scales->size() == 6, "scale accessor readable");
  if (scales && scales->size() == 6) {
    state.expect(
        nearlyEqual((*scales)[0], 2.0F) &&
            nearlyEqual((*scales)[1], 3.0F) &&
            nearlyEqual((*scales)[2], 4.0F) &&
            nearlyEqual((*scales)[3], 0.5F) &&
            nearlyEqual((*scales)[4], 1.0F) &&
            nearlyEqual((*scales)[5], 8.0F),
        "log scale activated to linear");
  }

  const auto rotations =
      readAttribute(model, "KHR_gaussian_splatting:ROTATION");
  state.expect(rotations && rotations->size() == 8, "rotation accessor readable");
  if (rotations && rotations->size() == 8) {
    const float inverseNorm = 1.0F / std::sqrt(30.0F);
    state.expect(
        nearlyEqual((*rotations)[0], 0.0F) &&
            nearlyEqual((*rotations)[1], 0.0F) &&
            nearlyEqual((*rotations)[2], 0.0F) &&
            nearlyEqual((*rotations)[3], 1.0F) &&
            nearlyEqual((*rotations)[4], 2.0F * inverseNorm) &&
            nearlyEqual((*rotations)[5], 3.0F * inverseNorm) &&
            nearlyEqual((*rotations)[6], 4.0F * inverseNorm) &&
            nearlyEqual((*rotations)[7], inverseNorm),
        "wxyz source normalized and reordered to xyzw");
  }

  const auto opacities =
      readAttribute(model, "KHR_gaussian_splatting:OPACITY");
  state.expect(opacities && opacities->size() == 2, "opacity accessor readable");
  if (opacities && opacities->size() == 2) {
    state.expect(
        nearlyEqual((*opacities)[0], 0.5F) &&
            nearlyEqual((*opacities)[1], 0.75F),
        "opacity logit activated");
  }

  const auto sh0 = readAttribute(
      model, "KHR_gaussian_splatting:SH_DEGREE_0_COEF_0");
  state.expect(sh0 && sh0->size() == 6, "SH0 accessor readable");
  if (sh0 && sh0->size() == 6) {
    state.expect(
        (*sh0)[0] == 0.0F && (*sh0)[1] == 1.0F &&
            (*sh0)[2] == -1.0F && (*sh0)[3] == 0.5F &&
            (*sh0)[4] == -0.5F && (*sh0)[5] == 2.0F,
        "SH0 coefficients preserved");
  }

  const auto colors = readAttribute(model, "COLOR_0");
  state.expect(colors && colors->size() == 8, "fallback color accessor readable");
  if (colors && colors->size() == 8) {
    const float expectedRed = srgbToLinear(0.5F);
    const float expectedGreen = srgbToLinear(0.5F + SH_C0);
    const float expectedBlue = srgbToLinear(0.5F - SH_C0);
    state.expect(
        nearlyEqual((*colors)[0], expectedRed) &&
            nearlyEqual((*colors)[1], expectedGreen) &&
            nearlyEqual((*colors)[2], expectedBlue) &&
            nearlyEqual((*colors)[3], 0.5F),
        "linear COLOR_0 fallback from sRGB SH0 and opacity");
  }

  if (expectedShDegree == 3) {
    const auto highSh = readAttribute(
        model, "KHR_gaussian_splatting:SH_DEGREE_2_COEF_4");
    state.expect(highSh && highSh->size() == 6, "high SH accessor readable");
    if (highSh && highSh->size() == 6) {
      state.expect(
          (*highSh)[0] == 8.0F && (*highSh)[1] == 23.0F &&
              (*highSh)[2] == 38.0F && (*highSh)[3] == 8.25F &&
              (*highSh)[4] == 23.25F && (*highSh)[5] == 38.25F,
          "GraphDECO channel-major SH transposed to coefficient RGB");
    }
  }
}

Cesium3DTilesContent::GltfConverterResult convert(
    std::string path,
    const std::vector<std::byte>& bytes,
    const Cesium3DTilesContent::AssetFetcher& fetcher) {
  CesiumGltfReader::GltfReaderOptions options;
  return Cesium3DTilesContent::GltfConverters::convert(
             path, bytes, options, fetcher)
      .wait();
}

bool hasErrorCode(
    const Cesium3DTilesContent::GltfConverterResult& result,
    std::string_view code) {
  return std::ranges::any_of(
      result.errors.errors,
      [code](const std::string& error) { return error.starts_with(code); });
}

void expectError(
    TestState& state,
    uint64_t& passedErrorCases,
    const Cesium3DTilesContent::AssetFetcher& fetcher,
    std::string name,
    std::vector<std::byte> bytes,
    std::string_view expectedCode,
    std::string path = "tile.unknown") {
  const Cesium3DTilesContent::GltfConverterResult result =
      convert(std::move(path), bytes, fetcher);
  const bool passed = !result.model && hasErrorCode(result, expectedCode);
  state.expect(passed, std::move(name));
  if (passed) {
    ++passedErrorCases;
  }
}

} // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--registration-conflict") {
    using Cesium3DTilesContent::GltfConverters;
    GltfConverters::registerMagic("ply\n", &conflictingPlyConverter);
    const gdgs::bridge_spike::RegistrationResult result =
        gdgs::bridge_spike::registerGraphdecoPlyConverters();
    const std::array<std::byte, 4> lf{
        std::byte{'p'}, std::byte{'l'}, std::byte{'y'}, std::byte{'\n'}};
    const std::array<std::byte, 4> cr{
        std::byte{'p'}, std::byte{'l'}, std::byte{'y'}, std::byte{'\r'}};
    const bool existingOwnerPreserved =
        GltfConverters::getConverterByMagic(lf) == &conflictingPlyConverter;
    const bool noPartialRegistration =
        GltfConverters::getConverterByMagic(cr) == nullptr &&
        GltfConverters::getConverterByFileExtension("probe.ply") == nullptr;
    const bool ok =
        result.status == gdgs::bridge_spike::RegistrationStatus::Conflict &&
        existingOwnerPreserved && noPartialRegistration;
    std::cout << std::boolalpha
              << "{\"schema\":\"gdgs-ply-registration-conflict-v1\","
              << "\"ok\":" << ok << ','
              << "\"status\":\""
              << gdgs::bridge_spike::registrationStatusName(result.status)
              << "\",\"existing_owner_preserved\":"
              << existingOwnerPreserved
              << ",\"no_partial_registration\":" << noPartialRegistration
              << "}\n";
    return ok ? 0 : 1;
  }
  TestState state;
  if (argc != 2) {
    std::cerr << "usage: gdgs_ply_model_smoke <generated-fixture-directory>\n";
    return 2;
  }
  const std::filesystem::path fixtureDirectory(argv[1]);
  std::error_code filesystemError;
  std::filesystem::create_directories(fixtureDirectory, filesystemError);
  state.expect(!filesystemError, "create generated fixture directory");

  FixtureOptions lfOptions;
  const std::vector<std::byte> lfFixture = makeFixture(lfOptions);
  FixtureOptions crlfOptions;
  crlfOptions.newline = "\r\n";
  crlfOptions.restCount = 45;
  const std::vector<std::byte> crlfFixture = makeFixture(crlfOptions);
  state.expect(
      writeFixture(fixtureDirectory / "graphdeco_lf_dc.ply", lfFixture),
      "write LF generated fixture");
  state.expect(
      writeFixture(fixtureDirectory / "graphdeco_crlf_sh3.ply", crlfFixture),
      "write CRLF generated fixture");

  const gdgs::bridge_spike::RegistrationResult firstRegistration =
      gdgs::bridge_spike::registerGraphdecoPlyConverters();
  const gdgs::bridge_spike::RegistrationResult secondRegistration =
      gdgs::bridge_spike::registerGraphdecoPlyConverters();
  state.expect(
      firstRegistration.status ==
          gdgs::bridge_spike::RegistrationStatus::Registered,
      "first exact upstream registration");
  state.expect(
      secondRegistration.status ==
          gdgs::bridge_spike::RegistrationStatus::AlreadyRegistered,
      "repeated registration idempotent");

  auto processor = std::make_shared<InlineTaskProcessor>();
  CesiumAsync::AsyncSystem asyncSystem(processor);
  Cesium3DTilesContent::AssetFetcher fetcher(
      asyncSystem,
      nullptr,
      "",
      glm::dmat4(1.0),
      {},
      CesiumGeometry::Axis::Y);

  const std::vector<std::byte> lfBefore = lfFixture;
  const Cesium3DTilesContent::GltfConverterResult lfResult =
      convert("tile.unknown", lfFixture, fetcher);
  const gdgs::bridge_spike::PlyConversionMetrics lfMetrics =
      gdgs::bridge_spike::getLastPlyConversionMetrics();
  state.expect(lfResult.model.has_value(), "LF magic converter returns model");
  state.expect(lfFixture == lfBefore, "converter does not mutate input bytes");
  if (lfResult.model) {
    validateModel(*lfResult.model, 0, state);
  }

  const Cesium3DTilesContent::GltfConverterResult crlfResult =
      convert("tile.no-extension", crlfFixture, fetcher);
  const gdgs::bridge_spike::PlyConversionMetrics crlfMetrics =
      gdgs::bridge_spike::getLastPlyConversionMetrics();
  state.expect(crlfResult.model.has_value(), "CRLF magic converter returns model");
  if (crlfResult.model) {
    validateModel(*crlfResult.model, 3, state);
  }

  state.expect(lfMetrics.success, "LF metrics marked successful");
  state.expect(crlfMetrics.success, "CRLF metrics marked successful");
  state.expect(
      crlfMetrics.inputSpanAcquisitions == 1 &&
          crlfMetrics.wholePayloadCopies == 0 &&
          crlfMetrics.converterLocalModelMoves == 1,
      "copy and move counters explicit");
  state.expect(
      crlfMetrics.headerBytesRead + crlfMetrics.payloadBytesRead ==
          crlfMetrics.inputBytes,
      "successful input bytes fully accounted");
  state.expect(
      crlfMetrics.scalarCopyBytes == crlfMetrics.payloadBytesRead,
      "scalar read bytes account for payload");
  state.expect(
      crlfMetrics.outputPayloadBytes == crlfMetrics.outputWriteBytes &&
          crlfMetrics.outputPayloadBytes > 0 &&
          crlfMetrics.outputWriteOperations == 42,
      "output payload bytes fully accounted");
  state.expect(
      crlfMetrics.modelMetadataBytesEstimate > 0 &&
          crlfMetrics.modelBytes ==
              crlfMetrics.modelMetadataBytesEstimate +
                  crlfMetrics.outputPayloadBytes &&
          crlfMetrics.peakOwnedCpuBytesEstimate >=
              crlfMetrics.modelBytes,
      "model payload and metadata are both included in peak accounting");
  state.expect(
      crlfMetrics.peakReferencedCpuBytesEstimate >=
          crlfMetrics.peakOwnedCpuBytesEstimate,
      "peak referenced and owned memory estimates ordered");

  uint64_t passedErrorCases = 0;
  uint64_t expectedErrorCases = 0;
  const auto runError = [&](std::string name,
                            std::vector<std::byte> bytes,
                            std::string_view code,
                            std::string path = "tile.unknown") {
    ++expectedErrorCases;
    expectError(
        state,
        passedErrorCases,
        fetcher,
        std::move(name),
        std::move(bytes),
        code,
        std::move(path));
  };

  std::vector<std::byte> extensionFallback = lfFixture;
  extensionFallback[0] = std::byte{'x'};
  runError(
      "case-insensitive .ply extension fallback reaches converter",
      std::move(extensionFallback),
      "GDGS_PLY_BAD_MAGIC",
      "tile.PLY?cache=1");

  FixtureOptions ascii;
  ascii.format = "ascii";
  runError("reject ASCII", makeFixture(ascii), "GDGS_PLY_FORMAT_ASCII");
  FixtureOptions bigEndian;
  bigEndian.format = "binary_big_endian";
  runError(
      "reject big endian",
      makeFixture(bigEndian),
      "GDGS_PLY_FORMAT_BIG_ENDIAN");
  FixtureOptions listProperty;
  listProperty.addListProperty = true;
  runError(
      "reject list property",
      makeFixture(listProperty),
      "GDGS_PLY_PROPERTY_LIST");
  FixtureOptions missing;
  missing.omitProperty = "scale_2";
  runError(
      "reject missing required property",
      makeFixture(missing),
      "GDGS_PLY_PROPERTY_MISSING");

  std::vector<std::byte> truncated = lfFixture;
  truncated.pop_back();
  runError("reject truncated records", std::move(truncated), "GDGS_PLY_TRUNCATED");

  FixtureOptions nanValue;
  nanValue.overrides.emplace("x", std::numeric_limits<float>::quiet_NaN());
  runError("reject NaN", makeFixture(nanValue), "GDGS_PLY_NONFINITE");
  FixtureOptions infinityValue;
  infinityValue.overrides.emplace(
      "opacity", std::numeric_limits<float>::infinity());
  runError("reject infinity", makeFixture(infinityValue), "GDGS_PLY_NONFINITE");

  FixtureOptions excessive;
  excessive.countText =
      std::to_string(gdgs::bridge_spike::MAX_PLY_POINTS + 1);
  runError(
      "reject excessive point count",
      makeFixture(excessive),
      "GDGS_PLY_COUNT_EXCESSIVE");
  FixtureOptions sizeOverflow;
  sizeOverflow.countText = "18446744073709551615";
  runError(
      "reject payload arithmetic overflow",
      makeFixture(sizeOverflow),
      "GDGS_PLY_SIZE_OVERFLOW");
  FixtureOptions countOverflow;
  countOverflow.countText = "18446744073709551616";
  runError(
      "reject vertex count parse overflow",
      makeFixture(countOverflow),
      "GDGS_PLY_COUNT_OVERFLOW");
  FixtureOptions partialSh;
  partialSh.restCount = 3;
  runError(
      "reject partial SH degree",
      makeFixture(partialSh),
      "GDGS_PLY_SH_LAYOUT");

  std::vector<std::byte> trailing = lfFixture;
  trailing.emplace_back(std::byte{0});
  runError(
      "reject trailing undeclared data",
      std::move(trailing),
      "GDGS_PLY_TRAILING_DATA");
  FixtureOptions zeroRotation;
  zeroRotation.overrides.emplace("rot_0", 0.0F);
  zeroRotation.overrides.emplace("rot_1", 0.0F);
  zeroRotation.overrides.emplace("rot_2", 0.0F);
  zeroRotation.overrides.emplace("rot_3", 0.0F);
  runError(
      "reject zero rotation",
      makeFixture(zeroRotation),
      "GDGS_PLY_ROTATION_ZERO");
  FixtureOptions scaleOverflow;
  scaleOverflow.overrides.emplace("scale_0", 1000.0F);
  runError(
      "reject activated scale overflow",
      makeFixture(scaleOverflow),
      "GDGS_PLY_SCALE_RANGE");

  const bool ok = state.failures.empty() &&
                  passedErrorCases == expectedErrorCases;
  if (!state.failures.empty()) {
    for (const std::string& failure : state.failures) {
      std::cerr << "[gdgs-ply-model] FAILED: " << failure << '\n';
    }
  }

  std::cout << std::boolalpha
            << "{\"schema\":\"gdgs-ply-model-smoke-result-v1\","
            << "\"ok\":" << ok << ','
            << "\"checks\":" << state.checks << ','
            << "\"checks_passed\":" << state.passed << ','
            << "\"error_cases\":" << expectedErrorCases << ','
            << "\"error_cases_passed\":" << passedErrorCases << ','
            << "\"registration_first\":\""
            << gdgs::bridge_spike::registrationStatusName(firstRegistration.status)
            << "\",\"registration_second\":\""
            << gdgs::bridge_spike::registrationStatusName(secondRegistration.status)
            << "\",\"lf_fixture_bytes\":" << lfFixture.size() << ','
            << "\"crlf_fixture_bytes\":" << crlfFixture.size() << ','
            << "\"lf_output_payload_bytes\":" << lfMetrics.outputPayloadBytes
            << ",\"crlf_output_payload_bytes\":"
            << crlfMetrics.outputPayloadBytes
            << ",\"metrics\":{"
            << "\"input_bytes\":" << crlfMetrics.inputBytes << ','
            << "\"header_bytes_read\":" << crlfMetrics.headerBytesRead << ','
            << "\"payload_bytes_read\":" << crlfMetrics.payloadBytesRead << ','
            << "\"scalar_reads\":" << crlfMetrics.scalarReads << ','
            << "\"scalar_copy_bytes\":" << crlfMetrics.scalarCopyBytes << ','
            << "\"whole_payload_copies\":" << crlfMetrics.wholePayloadCopies << ','
            << "\"output_payload_bytes\":" << crlfMetrics.outputPayloadBytes << ','
            << "\"output_write_operations\":"
            << crlfMetrics.outputWriteOperations << ','
            << "\"output_write_bytes\":" << crlfMetrics.outputWriteBytes << ','
            << "\"output_allocations\":" << crlfMetrics.outputAllocations << ','
            << "\"converter_local_model_moves\":"
            << crlfMetrics.converterLocalModelMoves << ','
            << "\"model_metadata_bytes_estimate\":"
            << crlfMetrics.modelMetadataBytesEstimate << ','
            << "\"model_bytes\":" << crlfMetrics.modelBytes << ','
            << "\"peak_owned_cpu_bytes_estimate\":"
            << crlfMetrics.peakOwnedCpuBytesEstimate << ','
            << "\"peak_referenced_cpu_bytes_estimate\":"
            << crlfMetrics.peakReferencedCpuBytesEstimate << ','
            << "\"conversion_microseconds\":"
            << crlfMetrics.conversionMicroseconds << ','
            << "\"point_count\":" << crlfMetrics.pointCount << ','
            << "\"property_count\":" << crlfMetrics.propertyCount << ','
            << "\"sh_degree\":" << crlfMetrics.shDegree
            << "}}\n";
  return ok ? 0 : 1;
}
