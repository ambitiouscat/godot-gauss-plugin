#include <gdspatial/core/gdspatial_view_3d.h>

#include <gdspatial/core/godot_spatial_process_runtime.h>
#include <gdspatial/core/spatial_process_services.h>
#include <gdspatial/core/spatial_view_context.h>

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/object.hpp>

namespace gdspatial::api {
namespace {

constexpr std::uint64_t public_view_workspace_bytes =
    4ULL * 1024ULL * 1024ULL;

[[nodiscard]] bool view_registration_accepted(
    SpatialProcessServicesResult result) noexcept {
    return result == SpatialProcessServicesResult::registered ||
        result == SpatialProcessServicesResult::already_registered;
}

} // namespace

GDSpatialView3D::GDSpatialView3D() {
    set_process(false);
    last_error_.clear(0);
}

GDSpatialView3D::~GDSpatialView3D() {
    force_unregister();
}

void GDSpatialView3D::_process(double delta) {
    (void)delta;
    (void)update_view_input(true);
}

void GDSpatialView3D::_exit_tree() {
    force_unregister();
}

void GDSpatialView3D::set_camera_path(
    const godot::NodePath& path) {
    if (registered_) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "VIEW_CONFIGURATION_FROZEN",
            "Unregister the view before changing its camera path.",
            false);
        return;
    }
    camera_path_ = path;
}

godot::NodePath GDSpatialView3D::get_camera_path() const {
    return camera_path_;
}

bool GDSpatialView3D::is_registered() const noexcept {
    return registered_;
}

bool GDSpatialView3D::has_valid_input() const noexcept {
    return registered_ && valid_input_;
}

std::int64_t GDSpatialView3D::get_generation() const noexcept {
    return view_context_
        ? static_cast<std::int64_t>(
              view_context_->snapshot().view_generation)
        : 0;
}

bool GDSpatialView3D::register_view() {
    if (registered_) {
        last_error_.clear(
            static_cast<std::uint64_t>(get_generation()));
        return true;
    }
    if (!is_inside_tree() || camera_path_.is_empty()) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "CAMERA_PATH_REQUIRED",
            "A camera path in the same SceneTree is required.",
            true);
        return false;
    }

    godot::Camera3D* camera =
        godot::Object::cast_to<godot::Camera3D>(
            get_node_or_null(camera_path_));
    godot::Viewport* viewport =
        camera == nullptr ? nullptr : camera->get_viewport();
    const godot::Ref<godot::World3D> world =
        camera == nullptr
        ? godot::Ref<godot::World3D>()
        : camera->get_world_3d();
    if (camera == nullptr || camera->get_tree() != get_tree() ||
        viewport == nullptr || world.is_null()) {
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "CAMERA_BINDING_INVALID",
            "The referenced camera has no valid viewport and world.",
            true);
        return false;
    }

    godot::StringName lease_failure;
    if (!gdspatial_acquire_scene_lease(
            world,
            scene_lease_,
            lease_failure)) {
        report_error(
            GDSpatialErrorCategory::device_failure,
            "SCENE_LEASE_FAILED",
            "The rendering device and world lease could not be acquired.",
            true);
        return false;
    }

    SpatialProcessServices* services =
        godot_spatial_process_services();
    view_owner_id_ = get_instance_id();
    camera_owner_id_ = camera->get_instance_id();
    viewport_owner_id_ = viewport->get_instance_id();
    if (services == nullptr || view_owner_id_ == 0 ||
        camera_owner_id_ == 0 || viewport_owner_id_ == 0 ||
        !view_registration_accepted(
            services->register_view(
                view_owner_id_,
                scene_lease_.world_owner_id))) {
        godot::StringName ignored;
        (void)gdspatial_release_scene_lease(
            scene_lease_,
            ignored);
        view_owner_id_ = 0;
        camera_owner_id_ = 0;
        viewport_owner_id_ = 0;
        report_error(
            GDSpatialErrorCategory::device_failure,
            "VIEW_OWNER_REGISTRATION_FAILED",
            "The internal view owner could not be registered.",
            true);
        return false;
    }

    view_context_ = services->make_view_context(
        view_owner_id_,
        "gdspatial-public-view-workspace-v1",
        "gdspatial-public-view-pipeline-v1");
    if (!view_context_ || !view_context_->valid()) {
        (void)services->remove_view(view_owner_id_);
        godot::StringName ignored;
        (void)gdspatial_release_scene_lease(
            scene_lease_,
            ignored);
        view_context_.reset();
        view_owner_id_ = 0;
        camera_owner_id_ = 0;
        viewport_owner_id_ = 0;
        report_error(
            GDSpatialErrorCategory::internal_failure,
            "VIEW_CONTEXT_CREATION_FAILED",
            "The internal view context could not be created.",
            true);
        return false;
    }

    const SpatialViewContextResult input =
        view_context_->update_input(
            gdspatial_camera_input(*camera, *viewport));
    const SpatialViewContextResult frame =
        view_context_->begin_frame(
            public_view_workspace_bytes);
    if (input != SpatialViewContextResult::accepted ||
        frame != SpatialViewContextResult::accepted) {
        (void)view_context_->begin_shutdown();
        (void)view_context_->finish_shutdown(true);
        view_context_.reset();
        (void)services->remove_view(view_owner_id_);
        godot::StringName ignored;
        (void)gdspatial_release_scene_lease(
            scene_lease_,
            ignored);
        view_owner_id_ = 0;
        camera_owner_id_ = 0;
        viewport_owner_id_ = 0;
        report_error(
            input == SpatialViewContextResult::budget_denied ||
                    frame == SpatialViewContextResult::budget_denied
                ? GDSpatialErrorCategory::budget_failure
                : GDSpatialErrorCategory::invalid_input,
            "VIEW_INPUT_REJECTED",
            "The camera input or view workspace was rejected.",
            true);
        return false;
    }

    registered_ = true;
    valid_input_ = true;
    gdspatial_publish_view(gdspatial_view_sample(
        view_owner_id_,
        scene_lease_.world_owner_id,
        get_path(),
        *camera,
        *viewport));
    last_error_.clear(
        static_cast<std::uint64_t>(get_generation()));
    set_process(true);
    emit_signal("view_registration_changed", true);
    emit_signal("view_input_changed", get_generation());
    return true;
}

bool GDSpatialView3D::update_view_input(
    const bool emit_change) {
    if (!registered_ || !view_context_) {
        return false;
    }
    godot::Camera3D* camera =
        godot::Object::cast_to<godot::Camera3D>(
            get_node_or_null(camera_path_));
    godot::Viewport* viewport =
        camera == nullptr ? nullptr : camera->get_viewport();
    const godot::Ref<godot::World3D> world =
        camera == nullptr
        ? godot::Ref<godot::World3D>()
        : camera->get_world_3d();
    if (camera == nullptr || viewport == nullptr ||
        world.is_null() ||
        camera->get_instance_id() != camera_owner_id_ ||
        viewport->get_instance_id() != viewport_owner_id_ ||
        world->get_instance_id() !=
            scene_lease_.world_owner_id) {
        valid_input_ = false;
        gdspatial_unpublish_view(
            scene_lease_.world_owner_id,
            view_owner_id_);
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "VIEW_IDENTITY_CHANGED",
            "The registered camera, viewport, or world identity changed.",
            true);
        return false;
    }

    const SpatialViewContextResult input =
        view_context_->update_input(
            gdspatial_camera_input(*camera, *viewport));
    if (input != SpatialViewContextResult::accepted &&
        input != SpatialViewContextResult::unchanged) {
        valid_input_ = false;
        gdspatial_unpublish_view(
            scene_lease_.world_owner_id,
            view_owner_id_);
        report_error(
            GDSpatialErrorCategory::invalid_input,
            "VIEW_INPUT_REJECTED",
            "The current camera input is invalid.",
            true);
        return false;
    }
    const SpatialViewContextResult frame =
        view_context_->begin_frame(
            public_view_workspace_bytes);
    if (frame != SpatialViewContextResult::accepted) {
        valid_input_ = false;
        gdspatial_unpublish_view(
            scene_lease_.world_owner_id,
            view_owner_id_);
        report_error(
            frame == SpatialViewContextResult::budget_denied
                ? GDSpatialErrorCategory::budget_failure
                : GDSpatialErrorCategory::invalid_input,
            "VIEW_FRAME_REJECTED",
            "The view frame workspace was rejected.",
            true);
        return false;
    }

    valid_input_ = true;
    gdspatial_publish_view(gdspatial_view_sample(
        view_owner_id_,
        scene_lease_.world_owner_id,
        get_path(),
        *camera,
        *viewport));
    last_error_.clear(
        static_cast<std::uint64_t>(get_generation()));
    if (emit_change &&
        input == SpatialViewContextResult::accepted) {
        emit_signal("view_input_changed", get_generation());
    }
    return true;
}

bool GDSpatialView3D::unregister_view() {
    if (!registered_) {
        return true;
    }

    const std::uint64_t released_generation =
        static_cast<std::uint64_t>(get_generation());
    SpatialProcessServices* services =
        godot_spatial_process_services();
    if (view_context_) {
        const SpatialViewContextResult begin =
            view_context_->begin_shutdown();
        const SpatialViewContextResult finish =
            view_context_->finish_shutdown(true);
        if (begin != SpatialViewContextResult::shutdown_started ||
            finish != SpatialViewContextResult::shutdown_complete) {
            report_error(
                GDSpatialErrorCategory::internal_failure,
                "VIEW_CONTEXT_DRAIN_FAILED",
                "The internal view context did not drain.",
                true);
            return false;
        }
        view_context_.reset();
    }

    gdspatial_unpublish_view(
        scene_lease_.world_owner_id,
        view_owner_id_);
    const SpatialProcessServicesResult remove_result =
        services == nullptr
        ? SpatialProcessServicesResult::not_found
        : services->remove_view(view_owner_id_);
    if (services == nullptr ||
        (remove_result !=
             SpatialProcessServicesResult::removed &&
         remove_result !=
             SpatialProcessServicesResult::not_found)) {
        report_error(
            GDSpatialErrorCategory::internal_failure,
            "VIEW_OWNER_RELEASE_FAILED",
            "The internal view owner could not be released.",
            true);
        return false;
    }

    godot::StringName lease_failure;
    if (!gdspatial_release_scene_lease(
            scene_lease_,
            lease_failure)) {
        report_error(
            GDSpatialErrorCategory::internal_failure,
            "SCENE_LEASE_RELEASE_FAILED",
            "The rendering device and world lease could not be released.",
            true);
        return false;
    }

    set_process(false);
    registered_ = false;
    valid_input_ = false;
    view_owner_id_ = 0;
    camera_owner_id_ = 0;
    viewport_owner_id_ = 0;
    last_error_.clear(released_generation);
    emit_signal("view_registration_changed", false);
    return true;
}

void GDSpatialView3D::force_unregister() {
    if (!registered_ && !scene_lease_.acquired &&
        !view_context_) {
        return;
    }
    set_process(false);
    if (view_context_) {
        (void)view_context_->begin_shutdown();
        (void)view_context_->finish_shutdown(true);
        view_context_.reset();
    }
    gdspatial_unpublish_view(
        scene_lease_.world_owner_id,
        view_owner_id_);
    if (SpatialProcessServices* services =
            godot_spatial_process_services()) {
        (void)services->remove_view(view_owner_id_);
    }
    godot::StringName ignored;
    (void)gdspatial_release_scene_lease(
        scene_lease_,
        ignored);
    registered_ = false;
    valid_input_ = false;
    view_owner_id_ = 0;
    camera_owner_id_ = 0;
    viewport_owner_id_ = 0;
}

godot::Dictionary GDSpatialView3D::get_view_snapshot() const {
    godot::Dictionary result;
    result["camera_path"] = camera_path_;
    result["registered"] = registered_;
    result["valid_input"] = valid_input_;
    result["generation"] = get_generation();
    result["frame_generation"] = 0;
    result["viewport_width"] = 0;
    result["viewport_height"] = 0;
    result["workspace_bytes"] = 0;
    if (view_context_) {
        const SpatialViewContextSnapshot snapshot =
            view_context_->snapshot();
        result["frame_generation"] =
            static_cast<std::int64_t>(
                snapshot.frame_generation);
        result["viewport_width"] =
            static_cast<std::int64_t>(
                snapshot.input.viewport_width);
        result["viewport_height"] =
            static_cast<std::int64_t>(
                snapshot.input.viewport_height);
        result["workspace_bytes"] =
            static_cast<std::int64_t>(
                snapshot.workspace_capacity_bytes);
    }
    return result;
}

godot::Dictionary GDSpatialView3D::get_last_error() const {
    return last_error_.dictionary();
}

void GDSpatialView3D::report_error(
    const GDSpatialErrorCategory category,
    const char* code,
    const char* message,
    const bool retryable) {
    last_error_.set(
        category,
        code,
        message,
        retryable,
        static_cast<std::uint64_t>(get_generation()));
    emit_signal("view_invalid", last_error_.dictionary());
}

void GDSpatialView3D::_bind_methods() {
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_camera_path", "path"),
        &GDSpatialView3D::set_camera_path);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_camera_path"),
        &GDSpatialView3D::get_camera_path);
    godot::ClassDB::bind_method(
        godot::D_METHOD("is_registered"),
        &GDSpatialView3D::is_registered);
    godot::ClassDB::bind_method(
        godot::D_METHOD("has_valid_input"),
        &GDSpatialView3D::has_valid_input);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_generation"),
        &GDSpatialView3D::get_generation);
    godot::ClassDB::bind_method(
        godot::D_METHOD("register_view"),
        &GDSpatialView3D::register_view);
    godot::ClassDB::bind_method(
        godot::D_METHOD("unregister_view"),
        &GDSpatialView3D::unregister_view);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_view_snapshot"),
        &GDSpatialView3D::get_view_snapshot);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_last_error"),
        &GDSpatialView3D::get_last_error);

    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::NODE_PATH,
            "camera_path",
            godot::PROPERTY_HINT_NODE_PATH_VALID_TYPES,
            "Camera3D"),
        "set_camera_path",
        "get_camera_path");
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
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::BOOL,
            "valid_input",
            godot::PROPERTY_HINT_NONE,
            "",
            godot::PROPERTY_USAGE_DEFAULT |
                godot::PROPERTY_USAGE_READ_ONLY),
        "",
        "has_valid_input");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "generation",
            godot::PROPERTY_HINT_NONE,
            "",
            godot::PROPERTY_USAGE_DEFAULT |
                godot::PROPERTY_USAGE_READ_ONLY),
        "",
        "get_generation");

    ADD_SIGNAL(godot::MethodInfo(
        "view_registration_changed",
        godot::PropertyInfo(
            godot::Variant::BOOL,
            "registered")));
    ADD_SIGNAL(godot::MethodInfo(
        "view_input_changed",
        godot::PropertyInfo(
            godot::Variant::INT,
            "generation")));
    ADD_SIGNAL(godot::MethodInfo(
        "view_invalid",
        godot::PropertyInfo(
            godot::Variant::DICTIONARY,
            "error")));

    gdspatial_bind_error_category_constants(
        get_class_static());
}

} // namespace gdspatial::api
