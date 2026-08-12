#include <gdspatial/core/gdspatial_anchor_3d.h>

#include <gdspatial/core/gdspatial_georeference_3d.h>
#include <gdspatial/core/spatial_georeference.h>

#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/object.hpp>

#include <cmath>
#include <optional>

namespace gdspatial::api {
namespace {

[[nodiscard]] bool finite(double value) noexcept {
    return std::isfinite(value);
}

} // namespace

GDSpatialAnchor3D::GDSpatialAnchor3D() {
    set_process(false);
    last_error_.clear(0);
}

GDSpatialAnchor3D::~GDSpatialAnchor3D() {
    (void)unregister_anchor();
}

void GDSpatialAnchor3D::_process(double delta) {
    (void)delta;
    sync_anchor(true);
}

void GDSpatialAnchor3D::_exit_tree() {
    (void)unregister_anchor();
}

bool GDSpatialAnchor3D::configuration_mutable(
    const char* code,
    const char* message) {
    if (!registered_) {
        return true;
    }
    report_error(
        GDSpatialErrorCategory::invalid_input,
        code,
        message,
        false);
    return false;
}

void GDSpatialAnchor3D::set_georeference_path(
    const godot::NodePath& path) {
    if (configuration_mutable(
            "ANCHOR_CONFIGURATION_FROZEN",
            "Unregister the anchor before changing its georeference path.")) {
        georeference_path_ = path;
    }
}

godot::NodePath GDSpatialAnchor3D::get_georeference_path() const {
    return georeference_path_;
}

void GDSpatialAnchor3D::set_coordinate_space(
    const std::int64_t value) {
    if (!configuration_mutable(
            "ANCHOR_CONFIGURATION_FROZEN",
            "Unregister the anchor before changing its coordinate space.")) {
        return;
    }
    if (value != WGS84 && value != ECEF) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "COORDINATE_SPACE_INVALID",
            "The anchor coordinate space is invalid.",
            false);
        return;
    }
    coordinate_space_ = value;
}

std::int64_t GDSpatialAnchor3D::get_coordinate_space() const noexcept {
    return coordinate_space_;
}

void GDSpatialAnchor3D::set_longitude_degrees(double value) {
    if (!configuration_mutable(
            "ANCHOR_CONFIGURATION_FROZEN",
            "Unregister the anchor before changing its coordinates.")) {
        return;
    }
    if (!finite(value) || value < -180.0 || value > 180.0) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "LONGITUDE_OUT_OF_RANGE",
            "Longitude must be finite and within the supported range.",
            false);
        return;
    }
    longitude_degrees_ = value;
}

double GDSpatialAnchor3D::get_longitude_degrees() const noexcept {
    return longitude_degrees_;
}

void GDSpatialAnchor3D::set_latitude_degrees(double value) {
    if (!configuration_mutable(
            "ANCHOR_CONFIGURATION_FROZEN",
            "Unregister the anchor before changing its coordinates.")) {
        return;
    }
    if (!finite(value) || value < -90.0 || value > 90.0) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "LATITUDE_OUT_OF_RANGE",
            "Latitude must be finite and within the supported range.",
            false);
        return;
    }
    latitude_degrees_ = value;
}

double GDSpatialAnchor3D::get_latitude_degrees() const noexcept {
    return latitude_degrees_;
}

void GDSpatialAnchor3D::set_ellipsoidal_height_m(double value) {
    if (!configuration_mutable(
            "ANCHOR_CONFIGURATION_FROZEN",
            "Unregister the anchor before changing its coordinates.")) {
        return;
    }
    if (!finite(value)) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "HEIGHT_NON_FINITE",
            "Ellipsoidal height must be finite.",
            false);
        return;
    }
    ellipsoidal_height_m_ = value;
}

double GDSpatialAnchor3D::get_ellipsoidal_height_m() const noexcept {
    return ellipsoidal_height_m_;
}

void GDSpatialAnchor3D::set_ecef_x_m(double value) {
    if (!configuration_mutable(
            "ANCHOR_CONFIGURATION_FROZEN",
            "Unregister the anchor before changing its coordinates.")) {
        return;
    }
    if (!finite(value)) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "ECEF_NON_FINITE",
            "ECEF coordinates must be finite.",
            false);
        return;
    }
    ecef_x_m_ = value;
}

double GDSpatialAnchor3D::get_ecef_x_m() const noexcept {
    return ecef_x_m_;
}

void GDSpatialAnchor3D::set_ecef_y_m(double value) {
    if (!configuration_mutable(
            "ANCHOR_CONFIGURATION_FROZEN",
            "Unregister the anchor before changing its coordinates.")) {
        return;
    }
    if (!finite(value)) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "ECEF_NON_FINITE",
            "ECEF coordinates must be finite.",
            false);
        return;
    }
    ecef_y_m_ = value;
}

double GDSpatialAnchor3D::get_ecef_y_m() const noexcept {
    return ecef_y_m_;
}

void GDSpatialAnchor3D::set_ecef_z_m(double value) {
    if (!configuration_mutable(
            "ANCHOR_CONFIGURATION_FROZEN",
            "Unregister the anchor before changing its coordinates.")) {
        return;
    }
    if (!finite(value)) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "ECEF_NON_FINITE",
            "ECEF coordinates must be finite.",
            false);
        return;
    }
    ecef_z_m_ = value;
}

double GDSpatialAnchor3D::get_ecef_z_m() const noexcept {
    return ecef_z_m_;
}

bool GDSpatialAnchor3D::is_registered() const noexcept {
    return registered_;
}

GDSpatialGeoreference3D*
GDSpatialAnchor3D::resolve_georeference() const {
    if (!is_inside_tree() || georeference_path_.is_empty()) {
        return nullptr;
    }
    godot::Node* node = get_node_or_null(georeference_path_);
    auto* georeference =
        godot::Object::cast_to<GDSpatialGeoreference3D>(node);
    return georeference != nullptr &&
            georeference->get_tree() == get_tree()
        ? georeference
        : nullptr;
}

GDSpatialGeoreference3D*
GDSpatialAnchor3D::registered_georeference() const {
    if (registered_georeference_node_id_ == 0) {
        return nullptr;
    }
    return godot::Object::cast_to<GDSpatialGeoreference3D>(
        godot::ObjectDB::get_instance(
            registered_georeference_node_id_));
}

bool GDSpatialAnchor3D::register_anchor() {
    if (registered_) {
        last_error_.clear(observed_origin_rebase_generation_);
        return true;
    }
    if (!is_inside_tree() || georeference_path_.is_empty()) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "GEOREFERENCE_PATH_REQUIRED",
            "A georeference path in the same SceneTree is required.",
            true);
        return false;
    }
    GDSpatialGeoreference3D* georeference =
        resolve_georeference();
    if (georeference == nullptr ||
        !georeference->is_configured() ||
        georeference->internal_georeference() == nullptr) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "GEOREFERENCE_NOT_CONFIGURED",
            "The referenced georeference is unavailable or unconfigured.",
            true);
        return false;
    }

    SpatialGeoreferenceResult result =
        SpatialGeoreferenceResult::invalid_input;
    if (coordinate_space_ == WGS84) {
        result =
            georeference->internal_georeference()->
                register_anchor_wgs84(
                    get_instance_id(),
                    {
                        longitude_degrees_,
                        latitude_degrees_,
                        ellipsoidal_height_m_,
                    });
    } else if (coordinate_space_ == ECEF) {
        result =
            georeference->internal_georeference()->
                register_anchor_ecef(
                    get_instance_id(),
                    {ecef_x_m_, ecef_y_m_, ecef_z_m_});
    }
    if (result != SpatialGeoreferenceResult::registered &&
        result != SpatialGeoreferenceResult::unchanged) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "ANCHOR_REGISTRATION_REJECTED",
            "The anchor coordinates are invalid for this georeference.",
            false);
        return false;
    }

    registered_ = true;
    registered_georeference_node_id_ =
        georeference->get_instance_id();
    georeference->note_anchor_registered(get_instance_id());
    const SpatialGeoreferenceSnapshot snapshot =
        georeference->internal_georeference()->snapshot();
    observed_origin_rebase_generation_ =
        snapshot.origin_rebase_generation;
    observed_world_transform_generation_ =
        snapshot.world_transform_generation;
    sync_anchor(false);
    set_process(true);
    last_error_.clear(observed_origin_rebase_generation_);
    emit_signal(
        "anchor_registration_changed",
        true,
        static_cast<std::int64_t>(
            observed_origin_rebase_generation_));
    return true;
}

bool GDSpatialAnchor3D::unregister_anchor() {
    if (!registered_) {
        return true;
    }
    const std::uint64_t rebase_generation =
        observed_origin_rebase_generation_;
    GDSpatialGeoreference3D* georeference =
        registered_georeference();
    bool success = true;
    if (georeference != nullptr) {
        if (SpatialGeoreference* internal =
                georeference->internal_georeference()) {
            const SpatialGeoreferenceResult result =
                internal->remove_anchor(get_instance_id());
            success =
                result == SpatialGeoreferenceResult::removed ||
                result == SpatialGeoreferenceResult::not_found;
        }
        georeference->note_anchor_unregistered(
            get_instance_id());
    }

    set_process(false);
    registered_ = false;
    registered_georeference_node_id_ = 0;
    observed_origin_rebase_generation_ = 0;
    observed_world_transform_generation_ = 0;
    if (success) {
        last_error_.clear(rebase_generation);
        emit_signal(
            "anchor_registration_changed",
            false,
            static_cast<std::int64_t>(
                rebase_generation));
    } else {
        report_error(
            GDSpatialErrorCategory::internal_failure,
            "ANCHOR_UNREGISTER_FAILED",
            "The anchor owner could not be released.",
            true);
    }
    return success;
}

void GDSpatialAnchor3D::sync_anchor(const bool emit_update) {
    if (!registered_) {
        return;
    }
    GDSpatialGeoreference3D* georeference =
        registered_georeference();
    if (georeference == nullptr ||
        georeference->internal_georeference() == nullptr) {
        registered_ = false;
        registered_georeference_node_id_ = 0;
        set_process(false);
        report_error(
            GDSpatialErrorCategory::cancelled,
            "GEOREFERENCE_RELEASED",
            "The anchor georeference was released.",
            true);
        emit_signal(
            "anchor_registration_changed",
            false,
            static_cast<std::int64_t>(
                observed_origin_rebase_generation_));
        return;
    }
    const std::optional<SpatialAnchorSnapshot> snapshot =
        georeference->internal_georeference()->
            anchor_snapshot(get_instance_id());
    if (!snapshot.has_value()) {
        report_error(
            GDSpatialErrorCategory::internal_failure,
            "ANCHOR_SNAPSHOT_MISSING",
            "The registered anchor snapshot is unavailable.",
            true);
        return;
    }

    set_global_position(godot::Vector3(
        snapshot->world_position_m.x,
        snapshot->world_position_m.y,
        snapshot->world_position_m.z));
    const bool changed =
        snapshot->origin_rebase_generation !=
            observed_origin_rebase_generation_ ||
        snapshot->world_transform_generation !=
            observed_world_transform_generation_;
    observed_origin_rebase_generation_ =
        snapshot->origin_rebase_generation;
    observed_world_transform_generation_ =
        snapshot->world_transform_generation;
    if (emit_update && changed) {
        emit_signal(
            "anchor_updated",
            static_cast<std::int64_t>(
                observed_origin_rebase_generation_));
    }
}

godot::Dictionary GDSpatialAnchor3D::get_anchor_snapshot() const {
    godot::Dictionary result;
    result["registered"] = registered_;
    result["coordinate_space"] = coordinate_space_;
    result["longitude_degrees"] = longitude_degrees_;
    result["latitude_degrees"] = latitude_degrees_;
    result["ellipsoidal_height_m"] =
        ellipsoidal_height_m_;
    result["ecef_x_m"] = ecef_x_m_;
    result["ecef_y_m"] = ecef_y_m_;
    result["ecef_z_m"] = ecef_z_m_;
    result["rebased_east_m"] = 0.0;
    result["rebased_up_m"] = 0.0;
    result["rebased_south_m"] = 0.0;
    result["world_x_m"] = 0.0;
    result["world_y_m"] = 0.0;
    result["world_z_m"] = 0.0;
    result["origin_rebase_generation"] =
        static_cast<std::int64_t>(
            observed_origin_rebase_generation_);
    result["world_transform_generation"] =
        static_cast<std::int64_t>(
            observed_world_transform_generation_);

    GDSpatialGeoreference3D* georeference =
        registered_georeference();
    if (!registered_ || georeference == nullptr ||
        georeference->internal_georeference() == nullptr) {
        return result;
    }
    const std::optional<SpatialAnchorSnapshot> snapshot =
        georeference->internal_georeference()->
            anchor_snapshot(get_instance_id());
    if (!snapshot.has_value()) {
        return result;
    }
    result["longitude_degrees"] =
        snapshot->wgs84.longitude_degrees;
    result["latitude_degrees"] =
        snapshot->wgs84.latitude_degrees;
    result["ellipsoidal_height_m"] =
        snapshot->wgs84.ellipsoidal_height_m;
    result["ecef_x_m"] =
        snapshot->authoritative_ecef_m.x;
    result["ecef_y_m"] =
        snapshot->authoritative_ecef_m.y;
    result["ecef_z_m"] =
        snapshot->authoritative_ecef_m.z;
    result["rebased_east_m"] =
        snapshot->rebased_local_m.x;
    result["rebased_up_m"] =
        snapshot->rebased_local_m.y;
    result["rebased_south_m"] =
        snapshot->rebased_local_m.z;
    result["world_x_m"] = snapshot->world_position_m.x;
    result["world_y_m"] = snapshot->world_position_m.y;
    result["world_z_m"] = snapshot->world_position_m.z;
    result["origin_rebase_generation"] =
        static_cast<std::int64_t>(
            snapshot->origin_rebase_generation);
    result["world_transform_generation"] =
        static_cast<std::int64_t>(
            snapshot->world_transform_generation);
    return result;
}

godot::Dictionary GDSpatialAnchor3D::get_last_error() const {
    return last_error_.dictionary();
}

void GDSpatialAnchor3D::report_error(
    const GDSpatialErrorCategory category,
    const char* code,
    const char* message,
    const bool retryable) {
    last_error_.set(
        category,
        code,
        message,
        retryable,
        observed_origin_rebase_generation_);
    emit_signal("anchor_failed", last_error_.dictionary());
}

void GDSpatialAnchor3D::_bind_methods() {
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_georeference_path", "path"),
        &GDSpatialAnchor3D::set_georeference_path);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_georeference_path"),
        &GDSpatialAnchor3D::get_georeference_path);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_coordinate_space", "value"),
        &GDSpatialAnchor3D::set_coordinate_space);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_coordinate_space"),
        &GDSpatialAnchor3D::get_coordinate_space);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_longitude_degrees", "value"),
        &GDSpatialAnchor3D::set_longitude_degrees);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_longitude_degrees"),
        &GDSpatialAnchor3D::get_longitude_degrees);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_latitude_degrees", "value"),
        &GDSpatialAnchor3D::set_latitude_degrees);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_latitude_degrees"),
        &GDSpatialAnchor3D::get_latitude_degrees);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "set_ellipsoidal_height_m",
            "value"),
        &GDSpatialAnchor3D::set_ellipsoidal_height_m);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_ellipsoidal_height_m"),
        &GDSpatialAnchor3D::get_ellipsoidal_height_m);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_ecef_x_m", "value"),
        &GDSpatialAnchor3D::set_ecef_x_m);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_ecef_x_m"),
        &GDSpatialAnchor3D::get_ecef_x_m);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_ecef_y_m", "value"),
        &GDSpatialAnchor3D::set_ecef_y_m);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_ecef_y_m"),
        &GDSpatialAnchor3D::get_ecef_y_m);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_ecef_z_m", "value"),
        &GDSpatialAnchor3D::set_ecef_z_m);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_ecef_z_m"),
        &GDSpatialAnchor3D::get_ecef_z_m);
    godot::ClassDB::bind_method(
        godot::D_METHOD("is_registered"),
        &GDSpatialAnchor3D::is_registered);
    godot::ClassDB::bind_method(
        godot::D_METHOD("register_anchor"),
        &GDSpatialAnchor3D::register_anchor);
    godot::ClassDB::bind_method(
        godot::D_METHOD("unregister_anchor"),
        &GDSpatialAnchor3D::unregister_anchor);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_anchor_snapshot"),
        &GDSpatialAnchor3D::get_anchor_snapshot);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_last_error"),
        &GDSpatialAnchor3D::get_last_error);

    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::NODE_PATH,
            "georeference_path",
            godot::PROPERTY_HINT_NODE_PATH_VALID_TYPES,
            "GDSpatialGeoreference3D"),
        "set_georeference_path",
        "get_georeference_path");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "coordinate_space",
            godot::PROPERTY_HINT_ENUM,
            "WGS84,ECEF"),
        "set_coordinate_space",
        "get_coordinate_space");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "longitude_degrees"),
        "set_longitude_degrees",
        "get_longitude_degrees");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "latitude_degrees"),
        "set_latitude_degrees",
        "get_latitude_degrees");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "ellipsoidal_height_m"),
        "set_ellipsoidal_height_m",
        "get_ellipsoidal_height_m");
    ADD_PROPERTY(
        godot::PropertyInfo(godot::Variant::FLOAT, "ecef_x_m"),
        "set_ecef_x_m",
        "get_ecef_x_m");
    ADD_PROPERTY(
        godot::PropertyInfo(godot::Variant::FLOAT, "ecef_y_m"),
        "set_ecef_y_m",
        "get_ecef_y_m");
    ADD_PROPERTY(
        godot::PropertyInfo(godot::Variant::FLOAT, "ecef_z_m"),
        "set_ecef_z_m",
        "get_ecef_z_m");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::BOOL,
            "registered",
            godot::PROPERTY_HINT_NONE,
            "",
            godot::PROPERTY_USAGE_DEFAULT |
                godot::PROPERTY_USAGE_READ_ONLY),
        "",
        "is_registered");

    ADD_SIGNAL(godot::MethodInfo(
        "anchor_registration_changed",
        godot::PropertyInfo(
            godot::Variant::BOOL,
            "registered"),
        godot::PropertyInfo(
            godot::Variant::INT,
            "origin_rebase_generation")));
    ADD_SIGNAL(godot::MethodInfo(
        "anchor_updated",
        godot::PropertyInfo(
            godot::Variant::INT,
            "origin_rebase_generation")));
    ADD_SIGNAL(godot::MethodInfo(
        "anchor_failed",
        godot::PropertyInfo(
            godot::Variant::DICTIONARY,
            "error")));

    godot::ClassDB::bind_integer_constant(
        get_class_static(),
        "CoordinateSpace",
        "WGS84",
        WGS84);
    godot::ClassDB::bind_integer_constant(
        get_class_static(),
        "CoordinateSpace",
        "ECEF",
        ECEF);
    gdspatial_bind_error_category_constants(
        get_class_static());
}

} // namespace gdspatial::api
