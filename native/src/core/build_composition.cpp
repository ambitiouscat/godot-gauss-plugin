#include <gdspatial/core/build_composition.h>

#ifndef GDSPATIAL_EDITION_NAME
#error "GDSPATIAL_EDITION_NAME must be provided by gdspatial_build_config"
#endif

#ifndef GDSPATIAL_WITH_GAUSSIAN
#error "GDSPATIAL_WITH_GAUSSIAN must be derived from GDSPATIAL_EDITION"
#endif

#ifndef GDSPATIAL_WITH_MESH_3D_TILES
#error "GDSPATIAL_WITH_MESH_3D_TILES must be derived from GDSPATIAL_EDITION"
#endif

namespace gdspatial {

const BuildComposition& build_composition() noexcept {
    static constexpr BuildComposition composition{
        GDSPATIAL_EDITION_NAME,
        GDSPATIAL_WITH_GAUSSIAN != 0,
        GDSPATIAL_WITH_MESH_3D_TILES != 0,
    };
    return composition;
}

} // namespace gdspatial
