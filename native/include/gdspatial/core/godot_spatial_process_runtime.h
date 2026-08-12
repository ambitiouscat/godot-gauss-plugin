#pragma once

#include <gdspatial/core/spatial_process_services.h>

#include <cstdint>
#include <string_view>

namespace gdspatial {

enum class GodotSpatialProcessRuntimeResult : std::uint8_t {
    initialized,
    already_initialized,
    shutdown_complete,
    not_initialized,
    invalid_worker_pool,
    invalid_process_services,
    live_children,
};

struct GodotSpatialProcessRuntimeSnapshot final {
    bool initialized = false;
    bool worker_valid = false;
    bool worker_accepting_tasks = false;
    std::uint64_t worker_scheduled_tasks = 0;
    std::uint64_t worker_completed_tasks = 0;
    std::uint64_t worker_active_tasks = 0;
    SpatialProcessServicesSnapshot process;
};

struct GodotSpatialProcessRuntimeIdentity final {
    std::string_view id;
    bool one_per_edition_process;
    bool initialized_at_scene_level;
    bool released_at_process_exit;
    bool exposes_public_classdb_api;
    std::string_view worker_backend;
    bool owns_threads;
    bool touches_scene_tree;
    bool touches_rendering_device;
};

// These functions are internal and main-thread-only. The returned process
// pointer remains valid until the Edition process-exit terminator runs.
[[nodiscard]] GodotSpatialProcessRuntimeResult
initialize_godot_spatial_process_runtime();

[[nodiscard]] SpatialProcessServices*
godot_spatial_process_services() noexcept;

[[nodiscard]] GodotSpatialProcessRuntimeResult
shutdown_godot_spatial_process_runtime();

[[nodiscard]] GodotSpatialProcessRuntimeSnapshot
godot_spatial_process_runtime_snapshot() noexcept;

[[nodiscard]] const GodotSpatialProcessRuntimeIdentity&
godot_spatial_process_runtime_identity() noexcept;

} // namespace gdspatial
