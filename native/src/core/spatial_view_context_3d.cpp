#include "gdspatial/core/spatial_view_context_3d.h"

#include <gdspatial/core/spatial_view_context.h>

#include <godot_cpp/core/class_db.hpp>

namespace gdspatial::core {

SpatialViewContext3D::SpatialViewContext3D() = default;

SpatialViewContext3D::~SpatialViewContext3D() = default;

void SpatialViewContext3D::_exit_tree() {}

void SpatialViewContext3D::set_view_id(const std::int64_t id) {
    view_id_ = id;
}

std::int64_t SpatialViewContext3D::get_view_id() const noexcept {
    return view_id_;
}

void SpatialViewContext3D::set_camera_path(const godot::NodePath& path) {
    camera_path_ = path;
}

godot::NodePath SpatialViewContext3D::get_camera_path() const {
    return camera_path_;
}

void SpatialViewContext3D::set_resolution(const godot::Vector2& resolution) {
    resolution_ = resolution;
}

godot::Vector2 SpatialViewContext3D::get_resolution() const {
    return resolution_;
}

void SpatialViewContext3D::set_workspace_bytes(const std::int64_t bytes) {
    workspace_bytes_ = bytes;
}

std::int64_t SpatialViewContext3D::get_workspace_bytes() const noexcept {
    return workspace_bytes_;
}

godot::Dictionary SpatialViewContext3D::get_snapshot() const {
    godot::Dictionary snapshot;
    snapshot["view_id"] = view_id_;
    snapshot["camera_path"] = camera_path_;
    snapshot["resolution"] = resolution_;
    snapshot["workspace_bytes"] = workspace_bytes_;
    snapshot["valid"] = is_valid();
    snapshot["has_camera"] = has_camera();
    return snapshot;
}

bool SpatialViewContext3D::is_valid() const noexcept {
    return view_id_ != 0;
}

bool SpatialViewContext3D::has_camera() const noexcept {
    return !camera_path_.is_empty();
}

void SpatialViewContext3D::_bind_methods() {
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_view_id", "id"),
        &SpatialViewContext3D::set_view_id);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_view_id"),
        &SpatialViewContext3D::get_view_id);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_camera_path", "path"),
        &SpatialViewContext3D::set_camera_path);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_camera_path"),
        &SpatialViewContext3D::get_camera_path);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_resolution", "resolution"),
        &SpatialViewContext3D::set_resolution);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_resolution"),
        &SpatialViewContext3D::get_resolution);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_workspace_bytes", "bytes"),
        &SpatialViewContext3D::set_workspace_bytes);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_workspace_bytes"),
        &SpatialViewContext3D::get_workspace_bytes);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_snapshot"),
        &SpatialViewContext3D::get_snapshot);
    godot::ClassDB::bind_method(
        godot::D_METHOD("is_valid"),
        &SpatialViewContext3D::is_valid);
    godot::ClassDB::bind_method(
        godot::D_METHOD("has_camera"),
        &SpatialViewContext3D::has_camera);

    ADD_PROPERTY(
        godot::PropertyInfo(godot::Variant::INT, "view_id"),
        "set_view_id",
        "get_view_id");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::NODE_PATH,
            "camera_path",
            godot::PROPERTY_HINT_NODE_PATH_VALID_TYPES,
            "Camera3D"),
        "set_camera_path",
        "get_camera_path");
    ADD_PROPERTY(
        godot::PropertyInfo(godot::Variant::VECTOR2, "resolution"),
        "set_resolution",
        "get_resolution");
    ADD_PROPERTY(
        godot::PropertyInfo(godot::Variant::INT, "workspace_bytes"),
        "set_workspace_bytes",
        "get_workspace_bytes");
}

} // namespace gdspatial::core
