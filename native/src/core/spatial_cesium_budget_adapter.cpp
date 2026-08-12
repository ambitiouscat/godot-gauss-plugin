#include <gdspatial/core/spatial_cesium_budget_adapter.h>

#include <Cesium3DTilesSelection/TilesetOptions.h>

#include <cstdint>
#include <limits>

namespace gdspatial {

bool apply_spatial_budget_to_cesium_options(
    const SpatialBudgetConfig& config,
    Cesium3DTilesSelection::TilesetOptions& options) noexcept {
    if (config.cesium_maximum_cached_bytes == 0 ||
        config.cesium_maximum_cached_bytes >
            static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) ||
        config.maximum_simultaneous_tile_loads == 0) {
        return false;
    }
    options.maximumCachedBytes =
        static_cast<std::int64_t>(config.cesium_maximum_cached_bytes);
    options.maximumSimultaneousTileLoads =
        config.maximum_simultaneous_tile_loads;
    return true;
}

const SpatialCesiumBudgetAdapterIdentity&
spatial_cesium_budget_adapter_identity() noexcept {
    static constexpr SpatialCesiumBudgetAdapterIdentity identity{
        "gdspatial.cesium.budget_adapter.internal.v1",
        "TilesetOptions.maximumCachedBytes,"
        "TilesetOptions.maximumSimultaneousTileLoads",
        false,
        false,
    };
    return identity;
}

} // namespace gdspatial
