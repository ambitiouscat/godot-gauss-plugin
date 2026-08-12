#pragma once

#include <string_view>

namespace gdspatial {

enum class FeatureKind {
    gaussian,
    mesh_3d_tiles,
};

struct FeatureDescriptor final {
    FeatureKind kind;
    std::string_view id;
    std::string_view runtime_boundary;
};

} // namespace gdspatial
