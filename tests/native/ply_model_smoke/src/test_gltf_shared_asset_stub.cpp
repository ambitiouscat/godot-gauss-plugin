#include <CesiumGltfReader/GltfSharedAssetSystem.h>

// The PLY spike produces a self-contained model and never resolves images,
// schemas, or external assets. The full default shared-asset system would pull
// the unrelated network/image dependency closure into this focused gate.
// This test-only definition must never be linked into a product binary.
namespace CesiumGltfReader {
CesiumUtility::IntrusivePointer<GltfSharedAssetSystem>
GltfSharedAssetSystem::getDefault() {
  return {};
}
} // namespace CesiumGltfReader
