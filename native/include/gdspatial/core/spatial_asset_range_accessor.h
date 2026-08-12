#pragma once

#include <CesiumAsync/IAssetAccessor.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace CesiumAsync {
class AsyncSystem;
class IAssetRequest;
template <typename T> class Future;
}

namespace gdspatial {

inline constexpr std::uint64_t spatial_asset_maximum_range_bytes =
    4ULL * 1024ULL * 1024ULL;

// Optional extension implemented only by accessors that can return a bounded
// accessor-owned byte range without first materializing the complete asset.
// V4 discovers this interface through the existing IAssetAccessor owner; it
// never opens an OS path or creates a second transport/cache authority.
class SpatialAssetRangeAccessor {
public:
    virtual ~SpatialAssetRangeAccessor() = default;

    virtual CesiumAsync::Future<
        std::shared_ptr<CesiumAsync::IAssetRequest>>
    get_range(
        const CesiumAsync::AsyncSystem& async_system,
        const std::string& url,
        std::uint64_t offset,
        std::uint64_t length,
        const std::vector<CesiumAsync::IAssetAccessor::THeader>& headers = {}) =
        0;
};

[[nodiscard]] std::shared_ptr<SpatialAssetRangeAccessor>
spatial_asset_range_accessor(
    const std::shared_ptr<CesiumAsync::IAssetAccessor>& accessor) noexcept;

} // namespace gdspatial
