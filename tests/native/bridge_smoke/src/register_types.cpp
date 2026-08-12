#include "register_types.h"

#include "gdgs_bridge_smoke.h"
#include "legacy_ldg_tileset_normalizer.h"

#include <gdextension_interface.h>

#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/godot.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

using namespace godot;

void initialize_gdgs_bridge_smoke_module(ModuleInitializationLevel p_level) {
    if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
        return;
    }

    GDREGISTER_CLASS(GdgsBridgeSmoke);
    GDREGISTER_CLASS(GdgsBridgeSmokeEffect);
    GDREGISTER_CLASS(LegacyLdgTilesetNormalizer);
    UtilityFunctions::print("[gdgs-bridge-smoke] initialize scene");
}
void uninitialize_gdgs_bridge_smoke_module(ModuleInitializationLevel p_level) {
    if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
        return;
    }

    UtilityFunctions::print("[gdgs-bridge-smoke] terminate scene");
}

extern "C" {

GDExtensionBool GDE_EXPORT gdgs_bridge_smoke_library_init(
    GDExtensionInterfaceGetProcAddress p_get_proc_address,
    GDExtensionClassLibraryPtr p_library,
    GDExtensionInitialization *r_initialization
) {
    GDExtensionBinding::InitObject init_object(p_get_proc_address, p_library, r_initialization);
    init_object.register_initializer(initialize_gdgs_bridge_smoke_module);
    init_object.register_terminator(uninitialize_gdgs_bridge_smoke_module);
    init_object.set_minimum_library_initialization_level(MODULE_INITIALIZATION_LEVEL_SCENE);
    return init_object.init();
}

}
