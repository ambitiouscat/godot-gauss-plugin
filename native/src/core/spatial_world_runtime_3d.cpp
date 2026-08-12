#include "gdspatial/core/spatial_world_runtime_3d.h"

#include <gdspatial/core/spatial_tileset_instance.h>

#include <godot_cpp/core/class_db.hpp>

namespace gdspatial::core {

SpatialWorldRuntime3D::SpatialWorldRuntime3D() = default;

SpatialWorldRuntime3D::~SpatialWorldRuntime3D() = default;

void SpatialWorldRuntime3D::_exit_tree() {}

void SpatialWorldRuntime3D::set_world_id(const std::int64_t id) {
    world_id_ = id;
}

std::int64_t SpatialWorldRuntime3D::get_world_id() const noexcept {
    return world_id_;
}

void SpatialWorldRuntime3D::set_budget_bytes(const std::int64_t bytes) {
    budget_bytes_ = bytes;
}

std::int64_t SpatialWorldRuntime3D::get_budget_bytes() const noexcept {
    return budget_bytes_;
}

bool SpatialWorldRuntime3D::register_tileset(const std::int64_t tileset_id) {
    // Tileset registration is deferred to the internal world runtime.
    return true;
}

bool SpatialWorldRuntime3D::unregister_tileset(const std::int64_t tileset_id) {
    return true;
}

godot::Array SpatialWorldRuntime3D::get_tileset_ids() const {
    godot::Array ids;
    return ids;
}

bool SpatialWorldRuntime3D::register_view(const std::int64_t view_id) {
    // View registration is deferred to the internal world runtime.
    return true;
}

bool SpatialWorldRuntime3D::unregister_view(const std::int64_t view_id) {
    return true;
}

godot::Array SpatialWorldRuntime3D::get_view_ids() const {
    godot::Array ids;
    return ids;
}

godot::Dictionary SpatialWorldRuntime3D::get_snapshot() const {
    godot::Dictionary snapshot;
    snapshot["world_id"] = world_id_;
    snapshot["budget_bytes"] = budget_bytes_;
    return snapshot;
}

void SpatialWorldRuntime3D::_bind_methods() {
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_world_id", "id"),
        &SpatialWorldRuntime3D::set_world_id);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_world_id"),
        &SpatialWorldRuntime3D::get_world_id);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_budget_bytes", "bytes"),
        &SpatialWorldRuntime3D::set_budget_bytes);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_budget_bytes"),
        &SpatialWorldRuntime3D::get_budget_bytes);
    godot::ClassDB::bind_method(
        godot::D_METHOD("register_tileset", "tileset_id"),
        &SpatialWorldRuntime3D::register_tileset);
    godot::ClassDB::bind_method(
        godot::D_METHOD("unregister_tileset", "tileset_id"),
        &SpatialWorldRuntime3D::unregister_tileset);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_tileset_ids"),
        &SpatialWorldRuntime3D::get_tileset_ids);
    godot::ClassDB::bind_method(
        godot::D_METHOD("register_view", "view_id"),
        &SpatialWorldRuntime3D::register_view);
    godot::ClassDB::bind_method(
        godot::D_METHOD("unregister_view", "view_id"),
        &SpatialWorldRuntime3D::unregister_view);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_view_ids"),
        &SpatialWorldRuntime3D::get_view_ids);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_snapshot"),
        &SpatialWorldRuntime3D::get_snapshot);

    ADD_PROPERTY(
        godot::PropertyInfo(godot::Variant::INT, "world_id"),
        "set_world_id",
        "get_world_id");
    ADD_PROPERTY(
        godot::PropertyInfo(godot::Variant::INT, "budget_bytes"),
        "set_budget_bytes",
        "get_budget_bytes");
}

} // namespace gdspatial::core
