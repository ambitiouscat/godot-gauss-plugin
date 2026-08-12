#include "features/feature_factories.h"

#if !GDSPATIAL_CONTRACT_ONLY
#include <Cesium3DTilesContent/registerAllTileContentTypes.h>
#endif

namespace gdspatial {

FeatureDescriptor mesh_3d_tiles_feature_descriptor() noexcept {
    return FeatureDescriptor{
        FeatureKind::mesh_3d_tiles,
        "gdspatial.mesh.profile.v1",
        "gdspatial.mesh_3d_tiles.feature_adapter.v1",
    };
}

void initialize_mesh_3d_tiles_content_registry() {
#if !GDSPATIAL_CONTRACT_ONLY
    Cesium3DTilesContent::registerAllTileContentTypes();
#endif
}

} // namespace gdspatial
