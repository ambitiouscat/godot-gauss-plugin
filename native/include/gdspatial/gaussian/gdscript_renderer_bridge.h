#pragma once

#include <string_view>

namespace gdspatial {

struct GaussianGdscriptRendererBridgeContract final {
    std::string_view id;
    std::string_view addon_root;
    std::string_view render_manager_script;
    std::string_view asset_loader_script;
    std::string_view compositor_effect_script;
};

[[nodiscard]] const GaussianGdscriptRendererBridgeContract&
gaussian_gdscript_renderer_bridge_contract() noexcept;

} // namespace gdspatial
