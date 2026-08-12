#include "gdspatial/core/spatial_process_services_3d.h"

#include <gdspatial/core/godot_spatial_process_runtime.h>
#include <gdspatial/core/spatial_process_services.h>

#include <godot_cpp/core/class_db.hpp>

namespace gdspatial::core {

SpatialProcessServices3D::SpatialProcessServices3D() = default;

SpatialProcessServices3D::~SpatialProcessServices3D() = default;

void SpatialProcessServices3D::_exit_tree() {}

bool SpatialProcessServices3D::register_world(
    const std::int64_t world_id,
    const std::int64_t rendering_device_owner_id) {
    SpatialProcessServices* services = godot_spatial_process_services();
    if (services == nullptr || !services->valid()) {
        return false;
    }
    const SpatialProcessServicesResult result = services->register_world(
        static_cast<SpatialOwnerId>(world_id),
        static_cast<SpatialOwnerId>(rendering_device_owner_id));
    return result == SpatialProcessServicesResult::registered ||
        result == SpatialProcessServicesResult::already_registered;
}

bool SpatialProcessServices3D::unregister_world(const std::int64_t world_id) {
    SpatialProcessServices* services = godot_spatial_process_services();
    if (services == nullptr || !services->valid()) {
        return false;
    }
    return services->remove_world(static_cast<SpatialOwnerId>(world_id)) ==
           SpatialProcessServicesResult::removed;
}

bool SpatialProcessServices3D::has_world(const std::int64_t world_id) const noexcept {
    SpatialProcessServices* services = godot_spatial_process_services();
    if (services == nullptr || !services->valid()) {
        return false;
    }
    return services->world_snapshot(static_cast<SpatialOwnerId>(world_id)) != nullptr;
}

godot::Array SpatialProcessServices3D::get_world_ids() const {
    godot::Array ids;
    SpatialProcessServices* services = godot_spatial_process_services();
    if (services == nullptr || !services->valid()) {
        return ids;
    }
    for (const SpatialOwnerId world : services->world_ids()) {
        ids.append(static_cast<std::int64_t>(world));
    }
    return ids;
}

bool SpatialProcessServices3D::is_running() const noexcept {
    SpatialProcessServices* services = godot_spatial_process_services();
    return services != nullptr && services->valid() &&
           services->snapshot().accepting_registrations;
}

bool SpatialProcessServices3D::is_stopping() const noexcept {
    SpatialProcessServices* services = godot_spatial_process_services();
    return services != nullptr && services->valid() &&
           services->snapshot().stopping;
}

bool SpatialProcessServices3D::is_stopped() const noexcept {
    SpatialProcessServices* services = godot_spatial_process_services();
    return services == nullptr || !services->valid();
}

godot::Dictionary SpatialProcessServices3D::get_snapshot() const {
    godot::Dictionary snapshot;
    SpatialProcessServices* services = godot_spatial_process_services();
    if (services == nullptr || !services->valid()) {
        snapshot["valid"] = false;
        return snapshot;
    }
    const auto internal = services->snapshot();
    snapshot["valid"] = internal.valid;
    snapshot["accepting_registrations"] = internal.accepting_registrations;
    snapshot["stopping"] = internal.stopping;
    return snapshot;
}

godot::Dictionary SpatialProcessServices3D::get_world_snapshot(const std::int64_t world_id) const {
    godot::Dictionary snapshot;
    SpatialProcessServices* services = godot_spatial_process_services();
    if (services == nullptr || !services->valid()) {
        return snapshot;
    }
    const auto world = services->world_snapshot(static_cast<SpatialOwnerId>(world_id));
    if (!world) {
        return snapshot;
    }
    snapshot["world_owner_id"] = static_cast<std::int64_t>(world->world_owner_id);
    snapshot["rendering_device_owner_id"] =
        static_cast<std::int64_t>(world->rendering_device_owner_id);
    snapshot["registered_views"] =
        static_cast<std::int64_t>(world->registered_views);
    return snapshot;
}

bool SpatialProcessServices3D::begin_shutdown() {
    SpatialProcessServices* services = godot_spatial_process_services();
    if (services == nullptr || !services->valid()) {
        return false;
    }
    return services->begin_shutdown() ==
           SpatialProcessServicesResult::shutdown_started;
}

bool SpatialProcessServices3D::finish_shutdown() {
    SpatialProcessServices* services = godot_spatial_process_services();
    if (services == nullptr || !services->valid()) {
        return false;
    }
    return services->finish_shutdown() ==
           SpatialProcessServicesResult::shutdown_complete;
}

void SpatialProcessServices3D::_bind_methods() {
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "register_world",
            "world_id",
            "rendering_device_owner_id"),
        &SpatialProcessServices3D::register_world);
    godot::ClassDB::bind_method(
        godot::D_METHOD("unregister_world", "world_id"),
        &SpatialProcessServices3D::unregister_world);
    godot::ClassDB::bind_method(
        godot::D_METHOD("has_world", "world_id"),
        &SpatialProcessServices3D::has_world);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_world_ids"),
        &SpatialProcessServices3D::get_world_ids);
    godot::ClassDB::bind_method(
        godot::D_METHOD("is_running"),
        &SpatialProcessServices3D::is_running);
    godot::ClassDB::bind_method(
        godot::D_METHOD("is_stopping"),
        &SpatialProcessServices3D::is_stopping);
    godot::ClassDB::bind_method(
        godot::D_METHOD("is_stopped"),
        &SpatialProcessServices3D::is_stopped);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_snapshot"),
        &SpatialProcessServices3D::get_snapshot);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_world_snapshot", "world_id"),
        &SpatialProcessServices3D::get_world_snapshot);
    godot::ClassDB::bind_method(
        godot::D_METHOD("begin_shutdown"),
        &SpatialProcessServices3D::begin_shutdown);
    godot::ClassDB::bind_method(
        godot::D_METHOD("finish_shutdown"),
        &SpatialProcessServices3D::finish_shutdown);
}

} // namespace gdspatial::core
