#include <gdspatial/core/spatial_cesium_budget_adapter.h>

#include <Cesium3DTilesSelection/TilesetOptions.h>

#include <cstdlib>
#include <cstdint>
#include <iostream>
#include <string_view>
#include <type_traits>

static_assert(std::is_same_v<
              decltype(Cesium3DTilesSelection::TilesetOptions{}.maximumCachedBytes),
              std::int64_t>);
static_assert(std::is_same_v<
              decltype(Cesium3DTilesSelection::TilesetOptions{}.maximumSimultaneousTileLoads),
              std::uint32_t>);

namespace {

class CheckContext final {
public:
    void expect(bool condition, std::string_view label) {
        ++checks_;
        if (!condition) {
            ++failures_;
            std::cerr << "FAIL: " << label << '\n';
        }
    }

    [[nodiscard]] int finish() const {
        if (failures_ != 0) {
            std::cerr << "[gdspatial-cesium-budget] FAIL (" << failures_ << "/"
                      << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-cesium-budget] PASS (" << checks_
                  << " checks; supported options only; Cesium remains owner)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

} // namespace

int main() {
    using namespace gdspatial;
    CheckContext check;
    const SpatialCesiumBudgetAdapterIdentity& identity =
        spatial_cesium_budget_adapter_identity();
    check.expect(
        identity.id == "gdspatial.cesium.budget_adapter.internal.v1",
        "adapter identity");
    check.expect(
        identity.supported_fields ==
            "TilesetOptions.maximumCachedBytes,"
            "TilesetOptions.maximumSimultaneousTileLoads",
        "exact upstream option fields");
    check.expect(!identity.mutates_selection_authority, "selection authority unchanged");
    check.expect(!identity.exposes_core_eviction, "no Core tile eviction path");

    SpatialBudgetConfig config{
        1024,
        512,
        768,
        256,
        128,
        600,
        3,
    };
    Cesium3DTilesSelection::TilesetOptions options;
    options.maximumCachedBytes = 1;
    options.maximumSimultaneousTileLoads = 1;
    options.maximumScreenSpaceError = 23.0;
    options.forbidHoles = true;
    check.expect(
        apply_spatial_budget_to_cesium_options(config, options),
        "valid budget translates");
    check.expect(options.maximumCachedBytes == 600, "CPU cache translated");
    check.expect(options.maximumSimultaneousTileLoads == 3, "load limit translated");
    check.expect(
        options.maximumScreenSpaceError == 23.0 && options.forbidHoles,
        "unrelated Cesium selection options unchanged");

    config.cesium_maximum_cached_bytes = 0;
    check.expect(
        !apply_spatial_budget_to_cesium_options(config, options),
        "zero Cesium cache rejected");
    config.cesium_maximum_cached_bytes = 600;
    config.maximum_simultaneous_tile_loads = 0;
    check.expect(
        !apply_spatial_budget_to_cesium_options(config, options),
        "zero load concurrency rejected");
    return check.finish();
}
