#pragma once

#include <gdspatial/core/spatial_budget_coordinator.h>

#include <string_view>

namespace Cesium3DTilesSelection {
struct TilesetOptions;
}

namespace gdspatial {

struct SpatialCesiumBudgetAdapterIdentity final {
    std::string_view id;
    std::string_view supported_fields;
    bool mutates_selection_authority;
    bool exposes_core_eviction;
};

[[nodiscard]] bool apply_spatial_budget_to_cesium_options(
    const SpatialBudgetConfig& config,
    Cesium3DTilesSelection::TilesetOptions& options) noexcept;

[[nodiscard]] const SpatialCesiumBudgetAdapterIdentity&
spatial_cesium_budget_adapter_identity() noexcept;

} // namespace gdspatial
