#include "register_types.h"

#include "gdgs_composite_bridge_effect.h"
#include "graphdeco_ply_to_gltf.h"

#include <Cesium3DTilesContent/GltfConverters.h>

#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/godot.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

using namespace godot;

namespace {

std::atomic<bool> g_featureEnabled{true};
std::mutex g_lifetimeMutex;
uint64_t g_initializerCalls = 0;
std::string g_firstRegistration;
std::string g_secondRegistration;
bool g_registrationReady = false;

bool exactPlyOwnerInstalled() {
  using Cesium3DTilesContent::GltfConverters;
  const std::array<std::byte, 4> lf{
      std::byte{'p'}, std::byte{'l'}, std::byte{'y'}, std::byte{'\n'}};
  const std::array<std::byte, 4> cr{
      std::byte{'p'}, std::byte{'l'}, std::byte{'y'}, std::byte{'\r'}};
  return GltfConverters::getConverterByMagic(lf) ==
             &gdgs::bridge_spike::convertGraphdecoPly &&
         GltfConverters::getConverterByMagic(cr) ==
             &gdgs::bridge_spike::convertGraphdecoPly &&
         GltfConverters::getConverterByFileExtension("probe.ply") ==
             &gdgs::bridge_spike::convertGraphdecoPly;
}

} // namespace

bool gdgs_composite_bridge_feature_enabled() noexcept {
  return g_featureEnabled.load(std::memory_order_acquire);
}

void gdgs_composite_bridge_set_feature_enabled(bool enabled) noexcept {
  g_featureEnabled.store(enabled, std::memory_order_release);
}

Dictionary gdgs_composite_bridge_lifetime_state() {
  std::scoped_lock lock(g_lifetimeMutex);
  Dictionary state;
  state["policy"] = "gdgs.stock-godot.restart-only.v1";
  state["feature_enabled"] = gdgs_composite_bridge_feature_enabled();
  state["initializer_calls"] = static_cast<int64_t>(g_initializerCalls);
  state["first_registration"] =
      String::utf8(g_firstRegistration.c_str());
  state["second_registration"] =
      String::utf8(g_secondRegistration.c_str());
  state["registration_ready"] = g_registrationReady;
  state["exact_ply_owner_installed"] = exactPlyOwnerInstalled();
  state["converter_owner"] = gdgs::bridge_spike::PLY_BRIDGE_PROFILE;
  state["safe_unregister_available"] = false;
  state["manifest_reloadable"] = false;
  state["direct_manager_unload_supported"] = false;
  state["native_change_requires_restart"] = true;
  return state;
}

void initialize_gdgs_composite_bridge_smoke(
    ModuleInitializationLevel level) {
  if (level != MODULE_INITIALIZATION_LEVEL_SCENE) {
    return;
  }
  {
    std::scoped_lock lock(g_lifetimeMutex);
    ++g_initializerCalls;
    const gdgs::bridge_spike::RegistrationResult first =
        gdgs::bridge_spike::registerGraphdecoPlyConverters();
    const gdgs::bridge_spike::RegistrationResult second =
        gdgs::bridge_spike::registerGraphdecoPlyConverters();
    g_firstRegistration =
        gdgs::bridge_spike::registrationStatusName(first.status);
    g_secondRegistration =
        gdgs::bridge_spike::registrationStatusName(second.status);
    g_registrationReady =
        (first.status == gdgs::bridge_spike::RegistrationStatus::Registered ||
         first.status ==
             gdgs::bridge_spike::RegistrationStatus::AlreadyRegistered) &&
        second.status ==
            gdgs::bridge_spike::RegistrationStatus::AlreadyRegistered &&
        exactPlyOwnerInstalled();
  }
  gdgs_composite_bridge_set_feature_enabled(true);
  ClassDB::register_class<GdgsCompositeBridgeEffect>();
  UtilityFunctions::print(
      "[gdgs-composite-bridge] initialize stock-Godot restart-only owner");
}

void uninitialize_gdgs_composite_bridge_smoke(
    ModuleInitializationLevel level) {
  if (level != MODULE_INITIALIZATION_LEVEL_SCENE) {
    return;
  }
  UtilityFunctions::print(
      "[gdgs-composite-bridge] process exit terminates scene owner");
}

extern "C" {
GDExtensionBool GDE_EXPORT gdgs_composite_bridge_smoke_library_init(
    GDExtensionInterfaceGetProcAddress getProcAddress,
    GDExtensionClassLibraryPtr library,
    GDExtensionInitialization* initialization) {
  GDExtensionBinding::InitObject initObject(
      getProcAddress, library, initialization);
  initObject.register_initializer(initialize_gdgs_composite_bridge_smoke);
  initObject.register_terminator(uninitialize_gdgs_composite_bridge_smoke);
  initObject.set_minimum_library_initialization_level(
      MODULE_INITIALIZATION_LEVEL_SCENE);
  return initObject.init();
}
}
