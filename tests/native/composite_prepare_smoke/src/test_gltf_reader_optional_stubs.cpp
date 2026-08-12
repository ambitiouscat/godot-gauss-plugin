#include <CesiumGltfReader/GltfReader.h>
#include <CesiumImage/ImageDecoder.h>

#include <optional>
#include <string>

namespace CesiumGltfReader {

// The generated GLB control disables every optional postprocessor. These
// focused-test stubs isolate the exact GltfReader core from optional SPZ and
// image dependencies that are absent from the current offline cache. The
// result-aware decoder stubs turn accidental calls into deterministic errors;
// the transform stubs are unreachable under the options locked by this test.
void decodeDataUrls(GltfReaderResult& result, const GltfReaderOptions&) {
  result.errors.emplace_back("GDGS_TEST_STUB_CALLED: decodeDataUrls");
}

void decodeDraco(GltfReaderResult& result) {
  result.errors.emplace_back("GDGS_TEST_STUB_CALLED: decodeDraco");
}

void decodeMeshOpt(CesiumGltf::Model&, GltfReaderResult& result) {
  result.errors.emplace_back("GDGS_TEST_STUB_CALLED: decodeMeshOpt");
}

void decodeSpz(GltfReaderResult& result) {
  result.errors.emplace_back("GDGS_TEST_STUB_CALLED: decodeSpz");
}

bool hasSpzExtension(GltfReaderResult&) { return false; }

void dequantizeMeshData(CesiumGltf::Model&) {}

void applyKhrTextureTransform(CesiumGltf::Model&) {}

void convertPrimitiveModes(
    CesiumGltf::Model&,
    const MeshPrimitiveModeOptions&) {}

bool requiresPrimitiveModeConversion(
    const MeshPrimitiveModeOptions& options) {
  return options.convertLineStrip || options.convertLineLoop ||
         options.convertTriangleStrip || options.convertTriangleFan;
}

} // namespace CesiumGltfReader

namespace CesiumImage {

ImageReaderResult ImageDecoder::readImage(
    const std::span<const std::byte>&,
    const Ktx2TranscodeTargets&) {
  return {nullptr, {"GDGS_TEST_STUB_CALLED: readImage"}, {}};
}

std::optional<std::string> ImageDecoder::generateMipMaps(ImageAsset&) {
  return std::string("GDGS_TEST_STUB_CALLED: generateMipMaps");
}

} // namespace CesiumImage
