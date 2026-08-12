#include <CesiumGltfReader/GltfSharedAssetSystem.h>

namespace CesiumGltfReader {
CesiumUtility::IntrusivePointer<GltfSharedAssetSystem>
GltfSharedAssetSystem::getDefault() {
  return {};
}
} // namespace CesiumGltfReader
