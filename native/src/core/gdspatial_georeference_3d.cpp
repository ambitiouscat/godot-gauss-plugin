#include <gdspatial/core/gdspatial_georeference_3d.h>

#include <gdspatial/core/gdspatial_anchor_3d.h>
#include <gdspatial/core/gdspatial_tileset_3d.h>
#include <gdspatial/core/spatial_georeference.h>

#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/basis.hpp>
#include <godot_cpp/variant/char_string.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace gdspatial::api {
namespace {

[[nodiscard]] std::string node_path_string(
    const godot::NodePath& path) {
    const godot::CharString utf8 = godot::String(path).utf8();
    return std::string(
        utf8.get_data(),
        static_cast<std::size_t>(
            std::max<std::int64_t>(utf8.length(), 0)));
}

[[nodiscard]] SpatialMatrix4d transform_values(
    const godot::Transform3D& transform) {
    SpatialMatrix4d result = spatial_identity_matrix4d();
    for (int column = 0; column < 3; ++column) {
        const godot::Vector3 axis = transform.basis[column];
        result[static_cast<std::size_t>(column * 4)] =
            static_cast<double>(axis.x);
        result[static_cast<std::size_t>(column * 4 + 1)] =
            static_cast<double>(axis.y);
        result[static_cast<std::size_t>(column * 4 + 2)] =
            static_cast<double>(axis.z);
    }
    result[12] = static_cast<double>(transform.origin.x);
    result[13] = static_cast<double>(transform.origin.y);
    result[14] = static_cast<double>(transform.origin.z);
    return result;
}

[[nodiscard]] bool finite(double value) noexcept {
    return std::isfinite(value);
}

} // namespace

GDSpatialGeoreference3D::GDSpatialGeoreference3D() {
    set_process(false);
    last_error_.clear(0);
}

GDSpatialGeoreference3D::~GDSpatialGeoreference3D() {
    shutdown_dependents_and_owner();
}

void GDSpatialGeoreference3D::_process(double delta) {
    (void)delta;
    update_world_transform();
}

void GDSpatialGeoreference3D::_exit_tree() {
    shutdown_dependents_and_owner();
}

void GDSpatialGeoreference3D::set_origin_longitude_degrees(
    const double value) {
    if (configured_) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "ORIGIN_IDENTITY_FROZEN",
            "Configured origin fields cannot be changed.",
            false);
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
    origin_longitude_degrees_ = value;
}

double GDSpatialGeoreference3D::get_origin_longitude_degrees() const noexcept {
    return origin_longitude_degrees_;
}

void GDSpatialGeoreference3D::set_origin_latitude_degrees(
    const double value) {
    if (configured_) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "ORIGIN_IDENTITY_FROZEN",
            "Configured origin fields cannot be changed.",
            false);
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
    origin_latitude_degrees_ = value;
}

double GDSpatialGeoreference3D::get_origin_latitude_degrees() const noexcept {
    return origin_latitude_degrees_;
}

void GDSpatialGeoreference3D::set_origin_ellipsoidal_height_m(
    const double value) {
    if (configured_) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "ORIGIN_IDENTITY_FROZEN",
            "Configured origin fields cannot be changed.",
            false);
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
    origin_ellipsoidal_height_m_ = value;
}

double
GDSpatialGeoreference3D::get_origin_ellipsoidal_height_m() const noexcept {
    return origin_ellipsoidal_height_m_;
}

bool GDSpatialGeoreference3D::is_configured() const noexcept {
    return configured_ && georeference_ && georeference_->valid();
}

std::int64_t
GDSpatialGeoreference3D::get_georeference_generation() const noexcept {
    return georeference_
        ? static_cast<std::int64_t>(
              georeference_->snapshot().georeference_generation)
        : 0;
}

std::int64_t
GDSpatialGeoreference3D::get_origin_rebase_generation() const noexcept {
    return georeference_
        ? static_cast<std::int64_t>(
              georeference_->snapshot().origin_rebase_generation)
        : 0;
}

std::int64_t
GDSpatialGeoreference3D::get_world_transform_generation() const noexcept {
    return georeference_
        ? static_cast<std::int64_t>(
              georeference_->snapshot().world_transform_generation)
        : 0;
}

bool GDSpatialGeoreference3D::apply_origin() {
    if (is_configured()) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "ORIGIN_ALREADY_CONFIGURED",
            "The georeference origin is already configured.",
            false);
        return false;
    }
    if (!is_inside_tree()) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "NODE_OUTSIDE_SCENE_TREE",
            "The georeference must be inside a SceneTree.",
            true);
        return false;
    }
    const godot::Ref<godot::World3D> world = get_world_3d();
    if (world.is_null() || world->get_instance_id() == 0 ||
        get_instance_id() == 0) {
        report_error(
            GDSpatialErrorCategory::device_failure,
            "WORLD_UNAVAILABLE",
            "The scene world is unavailable.",
            true);
        return false;
    }

    auto candidate = std::make_unique<SpatialGeoreference>(
        get_instance_id(),
        world->get_instance_id(),
        node_path_string(get_path()));
    if (!candidate->valid()) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "GEOREFERENCE_BINDING_INVALID",
            "The georeference scene binding is invalid.",
            false);
        return false;
    }
    const SpatialGeoreferenceResult configure =
        candidate->configure_wgs84_origin({
            origin_longitude_degrees_,
            origin_latitude_degrees_,
            origin_ellipsoidal_height_m_,
        });
    if (configure != SpatialGeoreferenceResult::accepted) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "ORIGIN_CONFIGURATION_REJECTED",
            "The WGS84 origin is outside the supported domain.",
            false);
        return false;
    }
    const godot::Transform3D global = get_global_transform();
    const SpatialGeoreferenceResult transform =
        candidate->set_georeference_to_world(
            transform_values(global));
    if (transform != SpatialGeoreferenceResult::accepted &&
        transform != SpatialGeoreferenceResult::unchanged) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "WORLD_TRANSFORM_REJECTED",
            "The georeference transform is invalid.",
            false);
        return false;
    }

    world_owner_id_ = world->get_instance_id();
    observed_global_transform_ = global;
    georeference_ = std::move(candidate);
    configured_ = true;
    last_error_.clear(
        static_cast<std::uint64_t>(
            get_georeference_generation()));
    set_process(true);
    emit_signal(
        "origin_configured",
        get_georeference_generation());
    if (transform == SpatialGeoreferenceResult::accepted) {
        emit_signal(
            "georeference_transform_changed",
            get_world_transform_generation());
    }
    return true;
}

bool GDSpatialGeoreference3D::rebase_origin(
    const double east_m,
    const double up_m,
    const double south_m) {
    if (!is_configured()) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "GEOREFERENCE_NOT_CONFIGURED",
            "Configure the georeference before rebasing.",
            true);
        return false;
    }
    const SpatialGeoreferenceResult result =
        georeference_->rebase_origin({east_m, up_m, south_m});
    if (result == SpatialGeoreferenceResult::unchanged) {
        last_error_.clear(
            static_cast<std::uint64_t>(
                get_georeference_generation()));
        return true;
    }
    if (result != SpatialGeoreferenceResult::accepted) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "ORIGIN_REBASE_REJECTED",
            "The requested local origin is invalid.",
            false);
        return false;
    }

    const std::vector<SpatialGeoreferenceEvent> events =
        georeference_->consume_events();
    for (const SpatialGeoreferenceEvent& event : events) {
        godot::Dictionary payload;
        payload["sequence"] =
            static_cast<std::int64_t>(event.sequence);
        payload["origin_rebase_generation"] =
            static_cast<std::int64_t>(
                event.origin_rebase_generation);
        payload["previous_east_m"] =
            event.previous_local_origin_m.x;
        payload["previous_up_m"] =
            event.previous_local_origin_m.y;
        payload["previous_south_m"] =
            event.previous_local_origin_m.z;
        payload["current_east_m"] =
            event.current_local_origin_m.x;
        payload["current_up_m"] =
            event.current_local_origin_m.y;
        payload["current_south_m"] =
            event.current_local_origin_m.z;
        payload["delta_east_m"] = event.rebase_delta_m.x;
        payload["delta_up_m"] = event.rebase_delta_m.y;
        payload["delta_south_m"] = event.rebase_delta_m.z;
        payload["affected_anchors"] =
            static_cast<std::int64_t>(
                event.authoritative_anchor_count);
        emit_signal("origin_rebased", payload);
    }
    last_error_.clear(
        static_cast<std::uint64_t>(
            get_georeference_generation()));
    return true;
}

godot::Dictionary GDSpatialGeoreference3D::get_origin_snapshot() const {
    godot::Dictionary result;
    result["configured"] = is_configured();
    result["origin_longitude_degrees"] =
        origin_longitude_degrees_;
    result["origin_latitude_degrees"] =
        origin_latitude_degrees_;
    result["origin_ellipsoidal_height_m"] =
        origin_ellipsoidal_height_m_;
    result["georeference_generation"] =
        get_georeference_generation();
    result["origin_rebase_generation"] =
        get_origin_rebase_generation();
    result["world_transform_generation"] =
        get_world_transform_generation();
    if (!georeference_) {
        result["origin_ecef_x_m"] = 0.0;
        result["origin_ecef_y_m"] = 0.0;
        result["origin_ecef_z_m"] = 0.0;
        result["local_origin_east_m"] = 0.0;
        result["local_origin_up_m"] = 0.0;
        result["local_origin_south_m"] = 0.0;
        result["registered_anchors"] = 0;
        return result;
    }
    const SpatialGeoreferenceSnapshot snapshot =
        georeference_->snapshot();
    result["origin_ecef_x_m"] = snapshot.origin_ecef_m.x;
    result["origin_ecef_y_m"] = snapshot.origin_ecef_m.y;
    result["origin_ecef_z_m"] = snapshot.origin_ecef_m.z;
    result["local_origin_east_m"] = snapshot.local_origin_m.x;
    result["local_origin_up_m"] = snapshot.local_origin_m.y;
    result["local_origin_south_m"] = snapshot.local_origin_m.z;
    result["registered_anchors"] =
        static_cast<std::int64_t>(snapshot.anchors);
    return result;
}

godot::Dictionary GDSpatialGeoreference3D::get_last_error() const {
    return last_error_.dictionary();
}

SpatialGeoreference*
GDSpatialGeoreference3D::internal_georeference() noexcept {
    return is_configured() ? georeference_.get() : nullptr;
}

const SpatialGeoreference*
GDSpatialGeoreference3D::internal_georeference() const noexcept {
    return is_configured() ? georeference_.get() : nullptr;
}

std::uint64_t
GDSpatialGeoreference3D::configured_world_owner_id() const noexcept {
    return is_configured() ? world_owner_id_ : 0;
}

void GDSpatialGeoreference3D::note_anchor_registered(
    const std::uint64_t anchor_node_id) {
    if (anchor_node_id != 0) {
        anchor_nodes_.insert(anchor_node_id);
    }
}

void GDSpatialGeoreference3D::note_anchor_unregistered(
    const std::uint64_t anchor_node_id) {
    anchor_nodes_.erase(anchor_node_id);
}

void GDSpatialGeoreference3D::note_tileset_registered(
    const std::uint64_t tileset_node_id) {
    if (tileset_node_id != 0) {
        tileset_nodes_.insert(tileset_node_id);
    }
}

void GDSpatialGeoreference3D::note_tileset_unregistered(
    const std::uint64_t tileset_node_id) {
    tileset_nodes_.erase(tileset_node_id);
}

void GDSpatialGeoreference3D::report_error(
    const GDSpatialErrorCategory category,
    const char* code,
    const char* message,
    const bool retryable) {
    last_error_.set(
        category,
        code,
        message,
        retryable,
        static_cast<std::uint64_t>(
            get_georeference_generation()));
    emit_signal(
        "georeference_failed",
        last_error_.dictionary());
}

void GDSpatialGeoreference3D::shutdown_dependents_and_owner() {
    set_process(false);

    const std::vector<std::uint64_t> tilesets(
        tileset_nodes_.begin(),
        tileset_nodes_.end());
    for (const std::uint64_t node_id : tilesets) {
        godot::Object* object =
            godot::ObjectDB::get_instance(node_id);
        if (auto* tileset =
                godot::Object::cast_to<GDSpatialTileset3D>(object)) {
            tileset->force_shutdown_from_georeference();
        }
    }
    tileset_nodes_.clear();

    const std::vector<std::uint64_t> anchors(
        anchor_nodes_.begin(),
        anchor_nodes_.end());
    for (const std::uint64_t node_id : anchors) {
        godot::Object* object =
            godot::ObjectDB::get_instance(node_id);
        if (auto* anchor =
                godot::Object::cast_to<GDSpatialAnchor3D>(object)) {
            (void)anchor->unregister_anchor();
        }
    }
    anchor_nodes_.clear();

    if (georeference_) {
        (void)georeference_->begin_shutdown();
        (void)georeference_->finish_shutdown();
        georeference_.reset();
    }
    configured_ = false;
    world_owner_id_ = 0;
}

void GDSpatialGeoreference3D::update_world_transform() {
    if (!is_configured()) {
        return;
    }
    const godot::Transform3D current = get_global_transform();
    if (current == observed_global_transform_) {
        return;
    }
    const SpatialGeoreferenceResult result =
        georeference_->set_georeference_to_world(
            transform_values(current));
    if (result == SpatialGeoreferenceResult::accepted) {
        observed_global_transform_ = current;
        last_error_.clear(
            static_cast<std::uint64_t>(
                get_georeference_generation()));
        emit_signal(
            "georeference_transform_changed",
            get_world_transform_generation());
    } else if (result != SpatialGeoreferenceResult::unchanged) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "WORLD_TRANSFORM_REJECTED",
            "The georeference transform is invalid.",
            false);
    }
}

void GDSpatialGeoreference3D::_bind_methods() {
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "set_origin_longitude_degrees",
            "value"),
        &GDSpatialGeoreference3D::set_origin_longitude_degrees);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_origin_longitude_degrees"),
        &GDSpatialGeoreference3D::get_origin_longitude_degrees);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "set_origin_latitude_degrees",
            "value"),
        &GDSpatialGeoreference3D::set_origin_latitude_degrees);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_origin_latitude_degrees"),
        &GDSpatialGeoreference3D::get_origin_latitude_degrees);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "set_origin_ellipsoidal_height_m",
            "value"),
        &GDSpatialGeoreference3D::
            set_origin_ellipsoidal_height_m);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "get_origin_ellipsoidal_height_m"),
        &GDSpatialGeoreference3D::
            get_origin_ellipsoidal_height_m);
    godot::ClassDB::bind_method(
        godot::D_METHOD("is_configured"),
        &GDSpatialGeoreference3D::is_configured);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_georeference_generation"),
        &GDSpatialGeoreference3D::
            get_georeference_generation);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_origin_rebase_generation"),
        &GDSpatialGeoreference3D::
            get_origin_rebase_generation);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_world_transform_generation"),
        &GDSpatialGeoreference3D::
            get_world_transform_generation);
    godot::ClassDB::bind_method(
        godot::D_METHOD("apply_origin"),
        &GDSpatialGeoreference3D::apply_origin);
    godot::ClassDB::bind_method(
        godot::D_METHOD(
            "rebase_origin",
            "east_m",
            "up_m",
            "south_m"),
        &GDSpatialGeoreference3D::rebase_origin);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_origin_snapshot"),
        &GDSpatialGeoreference3D::get_origin_snapshot);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_last_error"),
        &GDSpatialGeoreference3D::get_last_error);

    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "origin_longitude_degrees"),
        "set_origin_longitude_degrees",
        "get_origin_longitude_degrees");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "origin_latitude_degrees"),
        "set_origin_latitude_degrees",
        "get_origin_latitude_degrees");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "origin_ellipsoidal_height_m"),
        "set_origin_ellipsoidal_height_m",
        "get_origin_ellipsoidal_height_m");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::BOOL,
            "configured",
            godot::PROPERTY_HINT_NONE,
            "",
            godot::PROPERTY_USAGE_DEFAULT |
                godot::PROPERTY_USAGE_READ_ONLY),
        "",
        "is_configured");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "georeference_generation",
            godot::PROPERTY_HINT_NONE,
            "",
            godot::PROPERTY_USAGE_DEFAULT |
                godot::PROPERTY_USAGE_READ_ONLY),
        "",
        "get_georeference_generation");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "origin_rebase_generation",
            godot::PROPERTY_HINT_NONE,
            "",
            godot::PROPERTY_USAGE_DEFAULT |
                godot::PROPERTY_USAGE_READ_ONLY),
        "",
        "get_origin_rebase_generation");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "world_transform_generation",
            godot::PROPERTY_HINT_NONE,
            "",
            godot::PROPERTY_USAGE_DEFAULT |
                godot::PROPERTY_USAGE_READ_ONLY),
        "",
        "get_world_transform_generation");

    ADD_SIGNAL(godot::MethodInfo(
        "origin_configured",
        godot::PropertyInfo(
            godot::Variant::INT,
            "generation")));
    ADD_SIGNAL(godot::MethodInfo(
        "origin_rebased",
        godot::PropertyInfo(
            godot::Variant::DICTIONARY,
            "event")));
    ADD_SIGNAL(godot::MethodInfo(
        "georeference_transform_changed",
        godot::PropertyInfo(
            godot::Variant::INT,
            "generation")));
    ADD_SIGNAL(godot::MethodInfo(
        "georeference_failed",
        godot::PropertyInfo(
            godot::Variant::DICTIONARY,
            "error")));

    gdspatial_bind_error_category_constants(
        get_class_static());
}

} // namespace gdspatial::api
