#include <gdspatial/core/spatial_asset_range_accessor.h>

#include <utility>

namespace gdspatial {

std::shared_ptr<SpatialAssetRangeAccessor> spatial_asset_range_accessor(
    const std::shared_ptr<CesiumAsync::IAssetAccessor>& accessor) noexcept {
    return std::dynamic_pointer_cast<SpatialAssetRangeAccessor>(accessor);
}

} // namespace gdspatial
