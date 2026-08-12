#include "gdspatial/core/spatial_georeference_3d.h"

#include <gdspatial/core/spatial_georeference.h>

#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <optional>

namespace gdspatial::core {

namespace {

constexpr std::uint64_t kGeoreferenceOwnerId = 1001;
constexpr std::uint64_t kWorldOwnerId = 2001;

[[nodiscard]] std::string node_path_to_std_string(const godot::NodePath& path) {
    const godot::CharString utf8 = godot::String(path).utf8();
    return std::string(utf8.get_data(), static_cast<std::size_t>(utf8.length()));
}

[[nodiscard]] godot::Dictionary vector3_to_dictionary(const godot::Vector3& v) {
    godot::Dictionary d;
    d["x"] = v.x;
    d["y"] = v.y;
    d["z"] = v.z;
    return d;
}

} // namespace

SpatialGeoreference3D::SpatialGeoreference3D() = default;

SpatialGeoreference3D::~SpatialGeoreference3D() {
    if (bound_ && internal_georeference_) {
        internal_georeference_->begin_shutdown();
        internal_georeference_->finish_shutdown();
    }
}

void SpatialGeoreference3D::_exit_tree() {
    if (bound_ && internal_georeference_) {
        internal_georeference_->begin_shutdown();
        internal_georeference_->finish_shutdown();
        bound_ = false;
    }
}

void SpatialGeoreference3D::set_georeference_path(const godot::NodePath& path) {
    georeference_path_ = path;
}

godot::NodePath SpatialGeoreference3D::get_georeference_path() const {
    return georeference_path_;
}

void SpatialGeoreference3D::set_origin_wgs84(const godot::Vector3& origin) {
    origin_wgs84_ = origin;
}

godot::Vector3 SpatialGeoreference3D::get_origin_wgs84() const {
    return origin_wgs84_;
}

bool SpatialGeoreference3D::resolve_internal_georeference() {
    if (georeference_path_.is_empty()) {
        return false;
    }
    if (internal_georeference_ && internal_georeference_->valid()) {
        return true;
    }
    internal_georeference_ = std::make_unique<SpatialGeoreference>(
        kGeoreferenceOwnerId,
        kWorldOwnerId,
        node_path_to_std_string(georeference_path_));
    if (!internal_georeference_->valid()) {
        internal_georeference_.reset();
        return false;
    }
    bound_ = true;
    return true;
}

bool SpatialGeoreference3D::is_bound() const noexcept {
    return bound_ && internal_georeference_ && internal_georeference_->valid();
}

bool SpatialGeoreference3D::register_anchor_wgs84(
    const std::int64_t anchor_id,
    const godot::Vector3& position) {
    if (!resolve_internal_georeference()) {
        return false;
    }
    const SpatialGeodeticPosition wgs84{
        position.x,
        position.y,
        position.z,
    };
    const auto result = internal_georeference_->register_anchor_wgs84(
        static_cast<std::uint64_t>(anchor_id), wgs84);
    return result == SpatialGeoreferenceResult::registered;
}

bool SpatialGeoreference3D::register_anchor_ecef(
    const std::int64_t anchor_id,
    const godot::Vector3& position) {
    if (!resolve_internal_georeference()) {
        return false;
    }
    const SpatialCartesian3d ecef{
        static_cast<double>(position.x),
        static_cast<double>(position.y),
        static_cast<double>(position.z),
    };
    const auto result = internal_georeference_->register_anchor_ecef(
        static_cast<std::uint64_t>(anchor_id), ecef);
    return result == SpatialGeoreferenceResult::registered;
}

bool SpatialGeoreference3D::remove_anchor(const std::int64_t anchor_id) {
    if (!is_bound()) {
        return false;
    }
    const auto result = internal_georeference_->remove_anchor(
        static_cast<std::uint64_t>(anchor_id));
    return result == SpatialGeoreferenceResult::removed;
}

godot::Dictionary SpatialGeoreference3D::get_anchor_snapshot(
    const std::int64_t anchor_id) const {
    godot::Dictionary snapshot;
    if (!is_bound()) {
        return snapshot;
    }
    const auto anchor = internal_georeference_->anchor_snapshot(
        static_cast<std::uint64_t>(anchor_id));
    if (!anchor.has_value()) {
        return snapshot;
    }
    snapshot["anchor_owner_id"] = static_cast<std::int64_t>(anchor->anchor_owner_id);
    snapshot["authoritative_ecef_m"] = vector3_to_dictionary(
        godot::Vector3(anchor->authoritative_ecef_m.x,
                       anchor->authoritative_ecef_m.y,
                       anchor->authoritative_ecef_m.z));
    snapshot["wgs84"] = vector3_to_dictionary(
        godot::Vector3(anchor->wgs84.longitude_degrees,
                       anchor->wgs84.latitude_degrees,
                       anchor->wgs84.ellipsoidal_height_m));
    snapshot["rebased_local_m"] = vector3_to_dictionary(
        godot::Vector3(anchor->rebased_local_m.x,
                       anchor->rebased_local_m.y,
                       anchor->rebased_local_m.z));
    snapshot["world_position_m"] = vector3_to_dictionary(
        godot::Vector3(anchor->world_position_m.x,
                       anchor->world_position_m.y,
                       anchor->world_position_m.z));
    snapshot["origin_rebase_generation"] =
        static_cast<std::int64_t>(anchor->origin_rebase_generation);
    snapshot["world_transform_generation"] =
        static_cast<std::int64_t>(anchor->world_transform_generation);
    return snapshot;
}

bool SpatialGeoreference3D::rebase_origin(const godot::Vector3& new_local_origin_m) {
    if (!resolve_internal_georeference()) {
        return false;
    }
    const SpatialCartesian3d origin{
        static_cast<double>(new_local_origin_m.x),
        static_cast<double>(new_local_origin_m.y),
        static_cast<double>(new_local_origin_m.z),
    };
    const auto result = internal_georeference_->rebase_origin(origin);
    return result == SpatialGeoreferenceResult::accepted;
}

godot::Dictionary SpatialGeoreference3D::compose_content_transform(
    const godot::Dictionary& resolved_content) const {
    godot::Dictionary composed;
    if (!is_bound()) {
        return composed;
    }
    SpatialResolvedContentTransform content;
    content.content_generation = static_cast<std::uint64_t>(
        resolved_content.get("content_generation", 0));
    content.tile_transform_applications = static_cast<std::uint8_t>(
        resolved_content.get("tile_transform_applications", 1));
    content.content_transform_applications = static_cast<std::uint8_t>(
        resolved_content.get("content_transform_applications", 0));
    content.rtc_transform_applications = static_cast<std::uint8_t>(
        resolved_content.get("rtc_transform_applications", 0));
    content.georeference_applications = static_cast<std::uint8_t>(
        resolved_content.get("georeference_applications", 0));
    const auto result = internal_georeference_->compose_resolved_content(content);
    composed["result"] = static_cast<std::int64_t>(result.result);
    composed["composition_generation"] =
        static_cast<std::int64_t>(result.composition_generation);
    composed["georeference_generation"] =
        static_cast<std::int64_t>(result.georeference_generation);
    composed["origin_rebase_generation"] =
        static_cast<std::int64_t>(result.origin_rebase_generation);
    composed["world_transform_generation"] =
        static_cast<std::int64_t>(result.world_transform_generation);
    composed["content_generation"] =
        static_cast<std::int64_t>(result.content_generation);
    godot::Dictionary trace;
    trace["tile_transform_applications"] =
        static_cast<std::int64_t>(result.trace.tile_transform_applications);
    trace["content_transform_applications"] =
        static_cast<std::int64_t>(result.trace.content_transform_applications);
    trace["rtc_transform_applications"] =
        static_cast<std::int64_t>(result.trace.rtc_transform_applications);
    trace["georeference_applications"] =
        static_cast<std::int64_t>(result.trace.georeference_applications);
    trace["georeference_to_world_applications"] =
        static_cast<std::int64_t>(result.trace.georeference_to_world_applications);
    trace["feature_geospatial_transform_complete"] =
        result.trace.feature_geospatial_transform_complete;
    composed["trace"] = trace;
    return composed;
}

godot::Dictionary SpatialGeoreference3D::get_snapshot() const {
    godot::Dictionary snapshot;
    if (!is_bound()) {
        return snapshot;
    }
    const auto s = internal_georeference_->snapshot();
    snapshot["valid"] = s.valid;
    snapshot["state"] = static_cast<std::int64_t>(s.state);
    snapshot["georeference_owner_id"] =
        static_cast<std::int64_t>(s.georeference_owner_id);
    snapshot["world_owner_id"] = static_cast<std::int64_t>(s.world_owner_id);
    snapshot["binding_path"] = godot::String(s.binding_path.c_str());
    snapshot["origin_wgs84"] = vector3_to_dictionary(
        godot::Vector3(s.origin_wgs84.longitude_degrees,
                       s.origin_wgs84.latitude_degrees,
                       s.origin_wgs84.ellipsoidal_height_m));
    snapshot["origin_ecef_m"] = vector3_to_dictionary(
        godot::Vector3(s.origin_ecef_m.x, s.origin_ecef_m.y, s.origin_ecef_m.z));
    snapshot["local_origin_m"] = vector3_to_dictionary(
        godot::Vector3(s.local_origin_m.x, s.local_origin_m.y, s.local_origin_m.z));
    snapshot["georeference_generation"] =
        static_cast<std::int64_t>(s.georeference_generation);
    snapshot["origin_rebase_generation"] =
        static_cast<std::int64_t>(s.origin_rebase_generation);
    snapshot["world_transform_generation"] =
        static_cast<std::int64_t>(s.world_transform_generation);
    snapshot["composition_generation"] =
        static_cast<std::int64_t>(s.composition_generation);
    snapshot["anchors"] = static_cast<std::int64_t>(s.anchors);
    snapshot["pending_events"] = static_cast<std::int64_t>(s.pending_events);
    return snapshot;
}

bool SpatialGeoreference3D::begin_shutdown() {
    if (!is_bound()) {
        return false;
    }
    const auto result = internal_georeference_->begin_shutdown();
    return result == SpatialGeoreferenceResult::shutdown_started;
}

bool SpatialGeoreference3D::finish_shutdown() {
    if (!is_bound()) {
        return false;
    }
    const auto result = internal_georeference_->finish_shutdown();
    if (result == SpatialGeoreferenceResult::shutdown_complete) {
        bound_ = false;
        return true;
    }
    return false;
}

void SpatialGeoreference3D::_bind_methods() {
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_georeference_path", "path"),
        &SpatialGeoreference3D::set_georeference_path);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_georeference_path"),
        &SpatialGeoreference3D::get_georeference_path);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_origin_wgs84", "origin"),
        &SpatialGeoreference3D::set_origin_wgs84);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_origin_wgs84"),
        &SpatialGeoreference3D::get_origin_wgs84);
    godot::ClassDB::bind_method(
        godot::D_METHOD("register_anchor_wgs84", "anchor_id", "position"),
        &SpatialGeoreference3D::register_anchor_wgs84);
    godot::ClassDB::bind_method(
        godot::D_METHOD("register_anchor_ecef", "anchor_id", "position"),
        &SpatialGeoreference3D::register_anchor_ecef);
    godot::ClassDB::bind_method(
        godot::D_METHOD("remove_anchor", "anchor_id"),
        &SpatialGeoreference3D::remove_anchor);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_anchor_snapshot", "anchor_id"),
        &SpatialGeoreference3D::get_anchor_snapshot);
    godot::ClassDB::bind_method(
        godot::D_METHOD("rebase_origin", "new_local_origin_m"),
        &SpatialGeoreference3D::rebase_origin);
    godot::ClassDB::bind_method(
        godot::D_METHOD("compose_content_transform", "resolved_content"),
        &SpatialGeoreference3D::compose_content_transform);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_snapshot"),
        &SpatialGeoreference3D::get_snapshot);
    godot::ClassDB::bind_method(
        godot::D_METHOD("begin_shutdown"),
        &SpatialGeoreference3D::begin_shutdown);
    godot::ClassDB::bind_method(
        godot::D_METHOD("finish_shutdown"),
        &SpatialGeoreference3D::finish_shutdown);

    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::NODE_PATH,
            "georeference_path",
            godot::PROPERTY_HINT_NODE_PATH_VALID_TYPES,
            "Node3D"),
        "set_georeference_path",
        "get_georeference_path");
    ADD_PROPERTY(
        godot::PropertyInfo(godot::Variant::VECTOR3, "origin_wgs84"),
        "set_origin_wgs84",
        "get_origin_wgs84");
}

} // namespace gdspatial::core
