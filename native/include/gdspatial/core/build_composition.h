#pragma once

#include <string_view>

namespace gdspatial {

struct BuildComposition final {
    std::string_view edition;
    bool gaussian;
    bool mesh_3d_tiles;
};

[[nodiscard]] const BuildComposition& build_composition() noexcept;

} // namespace gdspatial
