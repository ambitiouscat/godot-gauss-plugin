#pragma once

#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/dictionary.hpp>

bool gdgs_composite_bridge_feature_enabled() noexcept;
void gdgs_composite_bridge_set_feature_enabled(bool enabled) noexcept;
godot::Dictionary gdgs_composite_bridge_lifetime_state();

void initialize_gdgs_composite_bridge_smoke(
    godot::ModuleInitializationLevel level);
void uninitialize_gdgs_composite_bridge_smoke(
    godot::ModuleInitializationLevel level);
