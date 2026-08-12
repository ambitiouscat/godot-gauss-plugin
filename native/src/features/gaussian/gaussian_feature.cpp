#include "features/feature_factories.h"

#include <gdspatial/gaussian/gdscript_renderer_bridge.h>

namespace gdspatial {

FeatureDescriptor gaussian_feature_descriptor() noexcept {
    const GaussianGdscriptRendererBridgeContract& bridge =
        gaussian_gdscript_renderer_bridge_contract();
    return FeatureDescriptor{
        FeatureKind::gaussian,
        "gdspatial.gaussian.skeleton.v1",
        bridge.id,
    };
}

} // namespace gdspatial
