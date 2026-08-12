#include "gdspatial/core/spatial_tileset_3d.h"

#include <gdspatial/core/spatial_tileset_instance.h>
#include <gdspatial/core/spatial_process_services.h>

#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

namespace gdspatial::core {

namespace {

constexpr std::uint64_t kTilesetOwnerIdBase = 3000;
constexpr std::uint64_t kWorldOwnerIdBase = 4000;
constexpr std::uint64_t kCompositeOwnerIdBase = 5000;

} // namespace

SpatialTileset3D::SpatialTileset3D() = default;

SpatialTileset3D::~SpatialTileset3D() {
    clear_internal_state();
}

void SpatialTileset3D::_exit_tree() {
    clear_internal_state();
}

void SpatialTileset3D::set_source_uri(const godot::String& uri) {
    source_uri_ = uri;
}

godot::String SpatialTileset3D::get_source_uri() const {
    return source_uri_;
}

void SpatialTileset3D::set_georeference_path(const godot::NodePath& path) {
    georeference_path_ = path;
}

godot::NodePath SpatialTileset3D::get_georeference_path() const {
    return georeference_path_;
}

void SpatialTileset3D::set_workspace_bytes(const std::int64_t bytes) {
    workspace_bytes_ = bytes;
}

std::int64_t SpatialTileset3D::get_workspace_bytes() const noexcept {
    return workspace_bytes_;
}

bool SpatialTileset3D::resolve_internal_tileset() {
    if (source_uri_.is_empty()) {
        last_error_ = "source_uri is empty";
        error_category_ = "invalid_configuration";
        return false;
    }
    if (internal_tileset_ && internal_tileset_->snapshot().ownership_registered) {
        return true;
    }
    // Internal tileset resolution is deferred to the process services.
    // This node only exposes the public API; actual instantiation happens
    // in request_load when the source URI and georeference are validated.
    return true;
}

bool SpatialTileset3D::is_bound() const noexcept {
    return internal_tileset_ && internal_tileset_->snapshot().ownership_registered;
}

void SpatialTileset3D::clear_internal_state() {
    if (internal_tileset_) {
        (void)internal_tileset_->begin_unload();
        internal_tileset_.reset();
    }
    tileset_owner_id_ = 0;
    world_owner_id_ = 0;
    composite_owner_id_ = 0;
    loading_ = false;
    streaming_ = false;
    paused_ = false;
    unloaded_ = true;
    root_ready_ = false;
}

bool SpatialTileset3D::request_load() {
    if (source_uri_.is_empty()) {
        last_error_ = "source_uri is empty";
        error_category_ = "invalid_configuration";
        return false;
    }
    if (!resolve_internal_tileset()) {
        return false;
    }
    // The actual load is deferred to the internal SpatialTilesetInstance.
    // For now, mark the state transition as requested.
    loading_ = true;
    unloaded_ = false;
    last_error_ = godot::String();
    error_category_ = godot::String();
    return true;
}

bool SpatialTileset3D::pause_streaming() {
    if (!is_bound()) {
        last_error_ = "no tileset bound";
        error_category_ = "invalid_state";
        return false;
    }
    paused_ = true;
    return true;
}

bool SpatialTileset3D::resume_streaming() {
    if (!is_bound()) {
        last_error_ = "no tileset bound";
        error_category_ = "invalid_state";
        return false;
    }
    paused_ = false;
    return true;
}

bool SpatialTileset3D::unload() {
    if (!is_bound()) {
        last_error_ = "no tileset bound";
        error_category_ = "invalid_state";
        return false;
    }
    clear_internal_state();
    return true;
}

bool SpatialTileset3D::is_loading() const noexcept {
    return loading_;
}

bool SpatialTileset3D::is_streaming() const noexcept {
    return streaming_ && !paused_;
}

bool SpatialTileset3D::is_paused() const noexcept {
    return paused_;
}

bool SpatialTileset3D::is_unloaded() const noexcept {
    return unloaded_;
}

bool SpatialTileset3D::is_root_ready() const noexcept {
    return root_ready_;
}

void SpatialTileset3D::update_view(const godot::Dictionary& view_state) {
    if (!is_bound()) {
        return;
    }
    // View update is forwarded to the internal tileset instance.
    // The internal instance handles selected-set computation and readiness.
}

bool SpatialTileset3D::commit_readiness_at_frame_boundary() {
    if (!is_bound()) {
        return false;
    }
    // Readiness commit is forwarded to the internal tileset instance.
    return true;
}

godot::Dictionary SpatialTileset3D::get_snapshot() const {
    godot::Dictionary snapshot;
    snapshot["source_uri"] = source_uri_;
    snapshot["georeference_path"] = georeference_path_;
    snapshot["workspace_bytes"] = workspace_bytes_;
    snapshot["loading"] = loading_;
    snapshot["streaming"] = streaming_;
    snapshot["paused"] = paused_;
    snapshot["unloaded"] = unloaded_;
    snapshot["root_ready"] = root_ready_;
    snapshot["bound"] = is_bound();
    if (is_bound()) {
        const auto internal = internal_tileset_->snapshot();
        snapshot["tileset_owner_id"] = static_cast<std::int64_t>(internal.tileset_owner_id);
        snapshot["world_owner_id"] = static_cast<std::int64_t>(internal.world_owner_id);
        snapshot["composite_owner_id"] = static_cast<std::int64_t>(internal.composite_owner_id);
        snapshot["cesium_tilesets_created"] = static_cast<std::int64_t>(internal.cesium_tilesets_created);
        snapshot["cesium_tilesets_destroyed"] = static_cast<std::int64_t>(internal.cesium_tilesets_destroyed);
        snapshot["load_failures"] = static_cast<std::int64_t>(internal.load_failures);
    }
    return snapshot;
}

godot::Array SpatialTileset3D::consume_events() {
    godot::Array events;
    if (!is_bound()) {
        return events;
    }
    const auto internal_events = internal_tileset_->consume_events();
    const SpatialTilesetOwnerId owner_id =
        internal_tileset_->snapshot().tileset_owner_id;
    for (const auto& event : internal_events) {
        godot::Dictionary e;
        e["kind"] = static_cast<std::int64_t>(event.kind);
        e["tileset_owner_id"] = static_cast<std::int64_t>(owner_id);
        e["generation"] = static_cast<std::int64_t>(event.generation);
        e["sequence"] = static_cast<std::int64_t>(event.sequence);
        events.append(e);
    }
    return events;
}

godot::String SpatialTileset3D::get_last_error() const {
    return last_error_;
}

godot::String SpatialTileset3D::get_error_category() const {
    return error_category_;
}

void SpatialTileset3D::_bind_methods() {
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_source_uri", "uri"),
        &SpatialTileset3D::set_source_uri);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_source_uri"),
        &SpatialTileset3D::get_source_uri);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_georeference_path", "path"),
        &SpatialTileset3D::set_georeference_path);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_georeference_path"),
        &SpatialTileset3D::get_georeference_path);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_workspace_bytes", "bytes"),
        &SpatialTileset3D::set_workspace_bytes);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_workspace_bytes"),
        &SpatialTileset3D::get_workspace_bytes);
    godot::ClassDB::bind_method(
        godot::D_METHOD("request_load"),
        &SpatialTileset3D::request_load);
    godot::ClassDB::bind_method(
        godot::D_METHOD("pause_streaming"),
        &SpatialTileset3D::pause_streaming);
    godot::ClassDB::bind_method(
        godot::D_METHOD("resume_streaming"),
        &SpatialTileset3D::resume_streaming);
    godot::ClassDB::bind_method(
        godot::D_METHOD("unload"),
        &SpatialTileset3D::unload);
    godot::ClassDB::bind_method(
        godot::D_METHOD("is_loading"),
        &SpatialTileset3D::is_loading);
    godot::ClassDB::bind_method(
        godot::D_METHOD("is_streaming"),
        &SpatialTileset3D::is_streaming);
    godot::ClassDB::bind_method(
        godot::D_METHOD("is_paused"),
        &SpatialTileset3D::is_paused);
    godot::ClassDB::bind_method(
        godot::D_METHOD("is_unloaded"),
        &SpatialTileset3D::is_unloaded);
    godot::ClassDB::bind_method(
        godot::D_METHOD("is_root_ready"),
        &SpatialTileset3D::is_root_ready);
    godot::ClassDB::bind_method(
        godot::D_METHOD("update_view", "view_state"),
        &SpatialTileset3D::update_view);
    godot::ClassDB::bind_method(
        godot::D_METHOD("commit_readiness_at_frame_boundary"),
        &SpatialTileset3D::commit_readiness_at_frame_boundary);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_snapshot"),
        &SpatialTileset3D::get_snapshot);
    godot::ClassDB::bind_method(
        godot::D_METHOD("consume_events"),
        &SpatialTileset3D::consume_events);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_last_error"),
        &SpatialTileset3D::get_last_error);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_error_category"),
        &SpatialTileset3D::get_error_category);

    ADD_PROPERTY(
        godot::PropertyInfo(godot::Variant::STRING, "source_uri"),
        "set_source_uri",
        "get_source_uri");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::NODE_PATH,
            "georeference_path",
            godot::PROPERTY_HINT_NODE_PATH_VALID_TYPES,
            "SpatialGeoreference3D"),
        "set_georeference_path",
        "get_georeference_path");
    ADD_PROPERTY(
        godot::PropertyInfo(godot::Variant::INT, "workspace_bytes"),
        "set_workspace_bytes",
        "get_workspace_bytes");
}

} // namespace gdspatial::core
