#include <gdspatial/gaussian/gdscript_renderer_bridge.h>

#ifndef GDSPATIAL_GAUSSIAN_BRIDGE_ID
#error "GDSPATIAL_GAUSSIAN_BRIDGE_ID must come from the checked bridge manifest"
#endif

#ifndef GDSPATIAL_GAUSSIAN_ADDON_ROOT
#error "GDSPATIAL_GAUSSIAN_ADDON_ROOT must come from the checked bridge manifest"
#endif

#ifndef GDSPATIAL_GAUSSIAN_RENDER_MANAGER_SCRIPT
#error "GDSPATIAL_GAUSSIAN_RENDER_MANAGER_SCRIPT must come from the checked bridge manifest"
#endif

#ifndef GDSPATIAL_GAUSSIAN_ASSET_LOADER_SCRIPT
#error "GDSPATIAL_GAUSSIAN_ASSET_LOADER_SCRIPT must come from the checked bridge manifest"
#endif

#ifndef GDSPATIAL_GAUSSIAN_COMPOSITOR_EFFECT_SCRIPT
#error "GDSPATIAL_GAUSSIAN_COMPOSITOR_EFFECT_SCRIPT must come from the checked bridge manifest"
#endif

namespace gdspatial {

const GaussianGdscriptRendererBridgeContract&
gaussian_gdscript_renderer_bridge_contract() noexcept {
    static constexpr GaussianGdscriptRendererBridgeContract contract{
        GDSPATIAL_GAUSSIAN_BRIDGE_ID,
        GDSPATIAL_GAUSSIAN_ADDON_ROOT,
        GDSPATIAL_GAUSSIAN_RENDER_MANAGER_SCRIPT,
        GDSPATIAL_GAUSSIAN_ASSET_LOADER_SCRIPT,
        GDSPATIAL_GAUSSIAN_COMPOSITOR_EFFECT_SCRIPT,
    };
    return contract;
}

} // namespace gdspatial
