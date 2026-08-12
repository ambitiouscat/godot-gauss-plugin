#pragma once

#include <gdspatial/core/spatial_ownership_registry.h>
#include <gdspatial/core/spatial_tileset_lifecycle.h>

#include <string>

namespace gdspatial::gaussian {

inline constexpr const char* legacy_ldg_feature_adapter_id =
    "gdspatial.gaussian.legacy_ldg_feature_adapter.v1";

// Immutable route attached before Cesium constructs the tileset. Composite
// prepare consumes this owner/profile tuple after conversion; it never guesses
// the route from a synthesized model extension.
struct LegacyLdgRendererRoute final {
    SpatialAdapterOwnerId adapter_owner_id = 0;
    SpatialGeneration tileset_generation = 0;
    std::string source_profile;
    std::string normalizer_profile;
    std::string bridge_profile;
    std::string streaming_profile;

    [[nodiscard]] bool valid() const noexcept {
        return adapter_owner_id != 0 &&
            tileset_generation != 0 &&
            !source_profile.empty() &&
            !normalizer_profile.empty() &&
            !bridge_profile.empty() &&
            !streaming_profile.empty();
    }
};

} // namespace gdspatial::gaussian
