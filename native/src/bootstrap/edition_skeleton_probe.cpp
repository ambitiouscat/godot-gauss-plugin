#include "bootstrap/edition_skeleton_probe.h"

#include <gdspatial/core/bootstrap_lifecycle.h>
#include <gdspatial/core/build_composition.h>
#include <gdspatial/core/cesium_process_owner.h>
#include <gdspatial/core/godot_res_asset_accessor.h>
#include <gdspatial/core/godot_spatial_process_runtime.h>
#include <gdspatial/core/spatial_georeference.h>
#include <gdspatial/core/spatial_feature_prepare_registry.h>
#include <gdspatial/core/spatial_process_services.h>
#include <gdspatial/core/spatial_view_context.h>

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/basis.hpp>
#include <godot_cpp/variant/char_string.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/projection.hpp>
#include <godot_cpp/variant/rect2.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/variant/variant.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <string>
#include <string_view>

namespace gdspatial::bootstrap {

namespace {

[[nodiscard]] godot::String to_godot_string(std::string_view value) {
    return godot::String::utf8(value.data(), static_cast<std::int64_t>(value.size()));
}

[[nodiscard]] std::string to_std_string(const godot::NodePath& path) {
    const godot::CharString utf8 = godot::String(path).utf8();
    return std::string(
        utf8.get_data(),
        static_cast<std::size_t>(std::max<std::int64_t>(utf8.length(), 0)));
}

[[nodiscard]] std::array<double, 16> projection_values(
    const godot::Projection& projection) {
    std::array<double, 16> result{};
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            result[static_cast<std::size_t>(column * 4 + row)] =
                static_cast<double>(projection[column][row]);
        }
    }
    return result;
}

[[nodiscard]] SpatialMatrix4d transform_values(
    const godot::Transform3D& transform) {
    SpatialMatrix4d result = spatial_identity_matrix4d();
    const godot::Basis basis = transform.basis;
    for (int column = 0; column < 3; ++column) {
        const godot::Vector3 axis = basis[column];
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

[[nodiscard]] SpatialViewInput camera_input(
    godot::Camera3D& camera,
    godot::Viewport& viewport) {
    const godot::Rect2 visible_rect = viewport.get_visible_rect();
    const godot::Vector2 visible_size = visible_rect.get_size();
    const double clamped_width = std::clamp(
        static_cast<double>(visible_size.x),
        1.0,
        static_cast<double>(std::numeric_limits<std::uint32_t>::max()));
    const double clamped_height = std::clamp(
        static_cast<double>(visible_size.y),
        1.0,
        static_cast<double>(std::numeric_limits<std::uint32_t>::max()));

    SpatialViewInput input;
    input.source = SpatialViewSourceKind::runtime_camera;
    input.camera_owner_id = camera.get_instance_id();
    input.viewport_owner_id = viewport.get_instance_id();
    input.view_matrix = projection_values(
        godot::Projection(camera.get_camera_transform().affine_inverse()));
    input.projection_matrix =
        projection_values(camera.get_camera_projection());
    input.viewport_width = static_cast<std::uint32_t>(clamped_width);
    input.viewport_height = static_cast<std::uint32_t>(clamped_height);
    input.subview_count = 1;
    return input;
}

[[nodiscard]] SpatialBudgetConfig validation_budget_config() noexcept {
    return {
        64ULL * 1024ULL * 1024ULL,
        16ULL * 1024ULL * 1024ULL,
        32ULL * 1024ULL * 1024ULL,
        8ULL * 1024ULL * 1024ULL,
        4ULL * 1024ULL * 1024ULL,
        48ULL * 1024ULL * 1024ULL,
        8,
    };
}

} // namespace

void EditionSkeletonProbe::_bind_methods() {
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_contract_snapshot"),
        &EditionSkeletonProbe::get_contract_snapshot);
    godot::ClassDB::bind_method(
        godot::D_METHOD("verify_restart_only_policy"),
        &EditionSkeletonProbe::verify_restart_only_policy);
}

godot::Dictionary EditionSkeletonProbe::get_contract_snapshot() const {
    const BuildComposition& composition = build_composition();
    const LifecycleSnapshot lifecycle = process_lifecycle().snapshot();
    const CesiumProcessOwnerSnapshot cesium = cesium_process_owner().snapshot();
    const GodotSpatialProcessRuntimeSnapshot process_runtime =
        godot_spatial_process_runtime_snapshot();
    const SpatialFeaturePrepareRegistrySnapshot feature_registry =
        spatial_feature_prepare_registry_snapshot();

    godot::Dictionary snapshot;
    snapshot["edition"] = to_godot_string(composition.edition);
    snapshot["has_gaussian"] = composition.gaussian;
    snapshot["has_mesh_3d_tiles"] = composition.mesh_3d_tiles;
    snapshot["feature_factory_registered"] = feature_registry.registered;
    snapshot["feature_id"] =
        to_godot_string(feature_registry.feature_id);
    snapshot["feature_adapters_created"] =
        static_cast<std::int64_t>(feature_registry.adapters_created);
    snapshot["feature_live_adapters"] =
        static_cast<std::int64_t>(feature_registry.live_adapters);
    const GodotResAssetAccessorContract& res_accessor =
        godot_res_asset_accessor_contract();
    snapshot["res_accessor_scheme"] =
        to_godot_string(res_accessor.scheme);
    snapshot["res_accessor_read_api"] =
        to_godot_string(res_accessor.read_api);
    snapshot["res_accessor_os_path_fallback_allowed"] =
        res_accessor.os_path_fallback_allowed;
    const bool mesh_feature_registered =
        composition.mesh_3d_tiles && feature_registry.registered;
    snapshot["mesh_feature_factory_registered"] =
        mesh_feature_registered;
    snapshot["mesh_feature_id"] =
        to_godot_string(
            mesh_feature_registered
                ? feature_registry.feature_id
                : std::string_view{});
    snapshot["mesh_feature_adapters_created"] =
        mesh_feature_registered
            ? static_cast<std::int64_t>(feature_registry.adapters_created)
            : 0;
    snapshot["mesh_feature_live_adapters"] =
        mesh_feature_registered
            ? static_cast<std::int64_t>(feature_registry.live_adapters)
            : 0;
    snapshot["bootstrap_running"] = lifecycle.stage == BootstrapStage::running;
    snapshot["accepting_work"] = lifecycle.accepting_work;
    snapshot["generation"] = static_cast<std::int64_t>(lifecycle.generation);
    snapshot["restart_required"] = lifecycle.restart_required;
    snapshot["active_worker"] =
        static_cast<std::int64_t>(lifecycle.active_by_lane[0]);
    snapshot["active_main"] =
        static_cast<std::int64_t>(lifecycle.active_by_lane[1]);
    snapshot["active_render"] =
        static_cast<std::int64_t>(lifecycle.active_by_lane[2]);
    snapshot["active_rendering_device_resources"] =
        static_cast<std::int64_t>(lifecycle.active_by_lane[3]);
    snapshot["cesium_process_owner_registered"] = cesium.registered;
    snapshot["cesium_process_owner_count"] =
        static_cast<std::int64_t>(cesium.registered ? 1 : 0);
    snapshot["process_services_initialized"] = process_runtime.initialized;
    snapshot["process_worker_valid"] = process_runtime.worker_valid;
    const SpatialProcessServices* services =
        godot_spatial_process_services();
    if (services != nullptr) {
        const SpatialProcessServicesSnapshot process =
            services->snapshot();
        snapshot["process_device_domains"] =
            static_cast<std::int64_t>(
                process.rendering_device_domains);
        snapshot["process_world_runtimes"] =
            static_cast<std::int64_t>(process.world_runtimes);
        snapshot["process_live_tilesets"] =
            static_cast<std::int64_t>(process.live_tilesets);
        snapshot["process_live_views"] =
            static_cast<std::int64_t>(process.live_views);
        snapshot["process_tileset_instances_created"] =
            static_cast<std::int64_t>(
                process.tileset_instances_created);
        snapshot["process_view_contexts_created"] =
            static_cast<std::int64_t>(
                process.view_contexts_created);
    } else {
        snapshot["process_device_domains"] = 0;
        snapshot["process_world_runtimes"] = 0;
        snapshot["process_live_tilesets"] = 0;
        snapshot["process_live_views"] = 0;
        snapshot["process_tileset_instances_created"] = 0;
        snapshot["process_view_contexts_created"] = 0;
    }
    return snapshot;
}

bool EditionSkeletonProbe::verify_restart_only_policy() {
    BootstrapLifecycle& lifecycle = process_lifecycle();
    const bool plugin_disable_rejected =
        lifecycle.request_stop(StopReason::plugin_disable) ==
        StopDisposition::restart_required;
    const bool extension_unload_rejected =
        lifecycle.request_stop(StopReason::extension_unload) ==
        StopDisposition::restart_required;
    const bool hot_reload_rejected =
        lifecycle.request_stop(StopReason::hot_reload) ==
        StopDisposition::restart_required;
    return plugin_disable_rejected && extension_unload_rejected &&
           hot_reload_rejected && lifecycle.snapshot().restart_required;
}

EditionSkeletonCompositorProbe::EditionSkeletonCompositorProbe() {
    set_effect_callback_type(EFFECT_CALLBACK_TYPE_POST_OPAQUE);
    set_enabled(true);
}

void EditionSkeletonCompositorProbe::_bind_methods() {
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_callback_count"),
        &EditionSkeletonCompositorProbe::get_callback_count);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_rendering_device_available"),
        &EditionSkeletonCompositorProbe::get_rendering_device_available);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_render_thread_confirmed"),
        &EditionSkeletonCompositorProbe::get_render_thread_confirmed);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_storage_buffer_round_trip"),
        &EditionSkeletonCompositorProbe::get_storage_buffer_round_trip);
}

void EditionSkeletonCompositorProbe::_render_callback(
    int32_t effect_callback_type,
    godot::RenderData* render_data) {
    (void)effect_callback_type;
    callback_count_.fetch_add(1, std::memory_order_relaxed);

    godot::RenderingServer* rendering_server =
        godot::RenderingServer::get_singleton();
    render_thread_confirmed_.store(
        rendering_server != nullptr && rendering_server->is_on_render_thread() &&
            render_data != nullptr,
        std::memory_order_release);

    godot::RenderingDevice* rendering_device =
        rendering_server == nullptr ? nullptr
                                    : rendering_server->get_rendering_device();
    rendering_device_available_.store(
        rendering_device != nullptr,
        std::memory_order_release);
    if (rendering_device == nullptr ||
        storage_buffer_round_trip_.load(std::memory_order_acquire)) {
        return;
    }

    godot::PackedByteArray initial_data;
    initial_data.resize(16);
    const godot::RID storage_buffer =
        rendering_device->storage_buffer_create(16, initial_data);
    if (!storage_buffer.is_valid()) {
        return;
    }
    rendering_device->free_rid(storage_buffer);
    storage_buffer_round_trip_.store(true, std::memory_order_release);
}

std::int64_t EditionSkeletonCompositorProbe::get_callback_count() const noexcept {
    return static_cast<std::int64_t>(
        callback_count_.load(std::memory_order_acquire));
}

bool EditionSkeletonCompositorProbe::get_rendering_device_available() const
    noexcept {
    return rendering_device_available_.load(std::memory_order_acquire);
}

bool EditionSkeletonCompositorProbe::get_render_thread_confirmed() const noexcept {
    return render_thread_confirmed_.load(std::memory_order_acquire);
}

bool EditionSkeletonCompositorProbe::get_storage_buffer_round_trip() const
    noexcept {
    return storage_buffer_round_trip_.load(std::memory_order_acquire);
}

EditionSkeletonSceneBindingProbe::EditionSkeletonSceneBindingProbe() = default;

EditionSkeletonSceneBindingProbe::~EditionSkeletonSceneBindingProbe() {
    (void)request_unbind();
}

void EditionSkeletonSceneBindingProbe::_bind_methods() {
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_camera_path", "path"),
        &EditionSkeletonSceneBindingProbe::set_camera_path);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_camera_path"),
        &EditionSkeletonSceneBindingProbe::get_camera_path);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_georeference_path", "path"),
        &EditionSkeletonSceneBindingProbe::set_georeference_path);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_georeference_path"),
        &EditionSkeletonSceneBindingProbe::get_georeference_path);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_origin_wgs84", "origin"),
        &EditionSkeletonSceneBindingProbe::set_origin_wgs84);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_origin_wgs84"),
        &EditionSkeletonSceneBindingProbe::get_origin_wgs84);
    godot::ClassDB::bind_method(
        godot::D_METHOD("set_workspace_bytes", "bytes"),
        &EditionSkeletonSceneBindingProbe::set_workspace_bytes);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_workspace_bytes"),
        &EditionSkeletonSceneBindingProbe::get_workspace_bytes);
    godot::ClassDB::bind_method(
        godot::D_METHOD("request_bind"),
        &EditionSkeletonSceneBindingProbe::request_bind);
    godot::ClassDB::bind_method(
        godot::D_METHOD("update_binding"),
        &EditionSkeletonSceneBindingProbe::update_binding);
    godot::ClassDB::bind_method(
        godot::D_METHOD("rebase_origin", "local_origin_m"),
        &EditionSkeletonSceneBindingProbe::rebase_origin);
    godot::ClassDB::bind_method(
        godot::D_METHOD("request_unbind"),
        &EditionSkeletonSceneBindingProbe::request_unbind);
    godot::ClassDB::bind_method(
        godot::D_METHOD("get_binding_snapshot"),
        &EditionSkeletonSceneBindingProbe::get_binding_snapshot);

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
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "workspace_bytes",
            godot::PROPERTY_HINT_RANGE,
            "1,4194304,1,or_greater"),
        "set_workspace_bytes",
        "get_workspace_bytes");
}

void EditionSkeletonSceneBindingProbe::_exit_tree() {
    (void)request_unbind();
}

void EditionSkeletonSceneBindingProbe::set_camera_path(
    const godot::NodePath& path) {
    if (!bound_) {
        camera_path_ = path;
    }
}

godot::NodePath EditionSkeletonSceneBindingProbe::get_camera_path() const {
    return camera_path_;
}

void EditionSkeletonSceneBindingProbe::set_georeference_path(
    const godot::NodePath& path) {
    if (!bound_) {
        georeference_path_ = path;
    }
}

godot::NodePath
EditionSkeletonSceneBindingProbe::get_georeference_path() const {
    return georeference_path_;
}

void EditionSkeletonSceneBindingProbe::set_origin_wgs84(
    const godot::Vector3& origin) {
    if (!bound_) {
        origin_wgs84_ = origin;
    }
}

godot::Vector3 EditionSkeletonSceneBindingProbe::get_origin_wgs84() const {
    return origin_wgs84_;
}

void EditionSkeletonSceneBindingProbe::set_workspace_bytes(
    std::int64_t bytes) {
    if (!bound_ && bytes > 0) {
        workspace_bytes_ = static_cast<std::uint64_t>(bytes);
    }
}

std::int64_t
EditionSkeletonSceneBindingProbe::get_workspace_bytes() const noexcept {
    return static_cast<std::int64_t>(workspace_bytes_);
}

bool EditionSkeletonSceneBindingProbe::has_partial_binding() const noexcept {
    return device_registered_ || world_registered_ || view_registered_ ||
        view_context_ != nullptr || georeference_ != nullptr;
}

bool EditionSkeletonSceneBindingProbe::request_bind() {
    if (bound_ || has_partial_binding() || !is_inside_tree() ||
        camera_path_.is_empty() || georeference_path_.is_empty() ||
        workspace_bytes_ == 0) {
        return false;
    }

    godot::Camera3D* camera = godot::Object::cast_to<godot::Camera3D>(
        get_node_or_null(camera_path_));
    godot::Node3D* georeference_node =
        godot::Object::cast_to<godot::Node3D>(
            get_node_or_null(georeference_path_));
    godot::Viewport* viewport = camera == nullptr ? nullptr
                                                  : camera->get_viewport();
    const godot::Ref<godot::World3D> world = get_world_3d();
    godot::RenderingServer* server = godot::RenderingServer::get_singleton();
    godot::RenderingDevice* device =
        server == nullptr ? nullptr : server->get_rendering_device();
    SpatialProcessServices* services = godot_spatial_process_services();
    if (camera == nullptr || georeference_node == nullptr ||
        viewport == nullptr || world.is_null() || device == nullptr ||
        services == nullptr || !services->valid()) {
        return false;
    }

    rendering_device_owner_id_ = device->get_instance_id();
    world_owner_id_ = world->get_instance_id();
    camera_owner_id_ = camera->get_instance_id();
    viewport_owner_id_ = viewport->get_instance_id();
    view_owner_id_ = camera_owner_id_;
    georeference_owner_id_ = georeference_node->get_instance_id();
    if (rendering_device_owner_id_ == 0 || world_owner_id_ == 0 ||
        view_owner_id_ == 0 || viewport_owner_id_ == 0 ||
        georeference_owner_id_ == 0 ||
        rendering_device_owner_id_ == world_owner_id_ ||
        !world->get_scenario().is_valid() || !world->get_space().is_valid()) {
        rendering_device_owner_id_ = 0;
        world_owner_id_ = 0;
        view_owner_id_ = 0;
        camera_owner_id_ = 0;
        viewport_owner_id_ = 0;
        georeference_owner_id_ = 0;
        return false;
    }

    if (services->register_rendering_device(
            rendering_device_owner_id_,
            validation_budget_config()) !=
        SpatialProcessServicesResult::registered) {
        rendering_device_owner_id_ = 0;
        world_owner_id_ = 0;
        view_owner_id_ = 0;
        camera_owner_id_ = 0;
        viewport_owner_id_ = 0;
        georeference_owner_id_ = 0;
        return false;
    }
    device_registered_ = true;
    if (services->register_world(
            world_owner_id_,
            rendering_device_owner_id_) !=
        SpatialProcessServicesResult::registered) {
        (void)request_unbind();
        return false;
    }
    world_registered_ = true;
    if (services->register_view(view_owner_id_, world_owner_id_) !=
        SpatialProcessServicesResult::registered) {
        (void)request_unbind();
        return false;
    }
    view_registered_ = true;

    view_context_ = services->make_view_context(
        view_owner_id_,
        "edition-skeleton-view-workspace-v1",
        "edition-skeleton-view-pipeline-v1");
    if (!view_context_ || !view_context_->valid()) {
        (void)request_unbind();
        return false;
    }

    georeference_ = std::make_unique<SpatialGeoreference>(
        georeference_owner_id_,
        world_owner_id_,
        to_std_string(georeference_path_));
    if (!georeference_->valid()) {
        (void)request_unbind();
        return false;
    }
    const SpatialGeodeticPosition origin{
        static_cast<double>(origin_wgs84_.x),
        static_cast<double>(origin_wgs84_.y),
        static_cast<double>(origin_wgs84_.z),
    };
    const SpatialGeoreferenceResult configure =
        georeference_->configure_wgs84_origin(origin);
    const SpatialGeoreferenceResult transform =
        georeference_->set_georeference_to_world(
            transform_values(georeference_node->get_global_transform()));
    const SpatialViewContextResult input =
        view_context_->update_input(camera_input(*camera, *viewport));
    const SpatialViewContextResult frame =
        view_context_->begin_frame(workspace_bytes_);
    if (configure != SpatialGeoreferenceResult::accepted ||
        (transform != SpatialGeoreferenceResult::accepted &&
         transform != SpatialGeoreferenceResult::unchanged) ||
        input != SpatialViewContextResult::accepted ||
        frame != SpatialViewContextResult::accepted) {
        (void)request_unbind();
        return false;
    }

    bound_ = true;
    return true;
}

bool EditionSkeletonSceneBindingProbe::update_binding() {
    if (!bound_ || !view_context_ || !georeference_) {
        return false;
    }
    godot::Camera3D* camera = godot::Object::cast_to<godot::Camera3D>(
        get_node_or_null(camera_path_));
    godot::Node3D* georeference_node =
        godot::Object::cast_to<godot::Node3D>(
            get_node_or_null(georeference_path_));
    godot::Viewport* viewport = camera == nullptr ? nullptr
                                                  : camera->get_viewport();
    if (camera == nullptr || georeference_node == nullptr ||
        viewport == nullptr ||
        camera->get_instance_id() != camera_owner_id_ ||
        viewport->get_instance_id() != viewport_owner_id_ ||
        georeference_node->get_instance_id() !=
            georeference_owner_id_) {
        return false;
    }

    const SpatialViewContextResult view_result =
        view_context_->update_input(camera_input(*camera, *viewport));
    const SpatialGeoreferenceResult georeference_result =
        georeference_->set_georeference_to_world(
            transform_values(georeference_node->get_global_transform()));
    return (view_result == SpatialViewContextResult::accepted ||
            view_result == SpatialViewContextResult::unchanged) &&
        (georeference_result == SpatialGeoreferenceResult::accepted ||
         georeference_result == SpatialGeoreferenceResult::unchanged);
}

bool EditionSkeletonSceneBindingProbe::rebase_origin(
    const godot::Vector3& local_origin_m) {
    if (!bound_ || !georeference_) {
        return false;
    }
    const SpatialGeoreferenceResult result =
        georeference_->rebase_origin(
            {static_cast<double>(local_origin_m.x),
             static_cast<double>(local_origin_m.y),
             static_cast<double>(local_origin_m.z)});
    return result == SpatialGeoreferenceResult::accepted ||
        result == SpatialGeoreferenceResult::unchanged;
}

bool EditionSkeletonSceneBindingProbe::request_unbind() {
    if (!bound_ && !has_partial_binding()) {
        return true;
    }

    bool success = true;
    SpatialProcessServices* services = godot_spatial_process_services();
    if (view_context_) {
        const SpatialViewContextResult begin =
            view_context_->begin_shutdown();
        const SpatialViewContextResult finish =
            view_context_->finish_shutdown(true);
        success =
            begin == SpatialViewContextResult::shutdown_started &&
            finish == SpatialViewContextResult::shutdown_complete &&
            success;
        view_context_.reset();
    }
    if (georeference_) {
        const SpatialGeoreferenceResult begin =
            georeference_->begin_shutdown();
        const SpatialGeoreferenceResult finish =
            georeference_->finish_shutdown();
        success =
            begin == SpatialGeoreferenceResult::shutdown_started &&
            finish == SpatialGeoreferenceResult::shutdown_complete &&
            success;
        georeference_.reset();
    }

    if (services == nullptr) {
        success = !(view_registered_ || world_registered_ ||
                    device_registered_) &&
            success;
    } else {
        if (view_registered_) {
            success =
                services->remove_view(view_owner_id_) ==
                    SpatialProcessServicesResult::removed &&
                success;
        }
        if (world_registered_) {
            success =
                services->remove_world(world_owner_id_) ==
                    SpatialProcessServicesResult::removed &&
                success;
        }
        if (device_registered_) {
            success =
                services->remove_rendering_device(
                    rendering_device_owner_id_) ==
                    SpatialProcessServicesResult::removed &&
                success;
        }
    }

    bound_ = false;
    view_registered_ = false;
    world_registered_ = false;
    device_registered_ = false;
    rendering_device_owner_id_ = 0;
    world_owner_id_ = 0;
    view_owner_id_ = 0;
    camera_owner_id_ = 0;
    viewport_owner_id_ = 0;
    georeference_owner_id_ = 0;
    return success;
}

godot::Dictionary
EditionSkeletonSceneBindingProbe::get_binding_snapshot() const {
    godot::Dictionary snapshot;
    snapshot["contract_id"] =
        "gdspatial.core.edition_skeleton_scene_binding.internal.v1";
    snapshot["provisional_class_name"] =
        "EditionSkeletonSceneBindingProbe";
    snapshot["public_classdb_api"] = false;
    snapshot["automatic_binding"] = false;
    snapshot["parent_inference"] = false;
    snapshot["bound"] = bound_;
    snapshot["camera_path"] = camera_path_;
    snapshot["georeference_path"] = georeference_path_;
    snapshot["rendering_device_owner_id"] =
        static_cast<std::int64_t>(rendering_device_owner_id_);
    snapshot["world_owner_id"] =
        static_cast<std::int64_t>(world_owner_id_);
    snapshot["view_owner_id"] =
        static_cast<std::int64_t>(view_owner_id_);
    snapshot["camera_owner_id"] =
        static_cast<std::int64_t>(camera_owner_id_);
    snapshot["viewport_owner_id"] =
        static_cast<std::int64_t>(viewport_owner_id_);
    snapshot["georeference_owner_id"] =
        static_cast<std::int64_t>(georeference_owner_id_);

    if (view_context_) {
        const SpatialViewContextSnapshot view = view_context_->snapshot();
        snapshot["view_valid"] = view.valid;
        snapshot["view_has_valid_input"] = view.has_valid_input;
        snapshot["view_generation"] =
            static_cast<std::int64_t>(view.view_generation);
        snapshot["view_frame_generation"] =
            static_cast<std::int64_t>(view.frame_generation);
        snapshot["view_workspace_bytes"] =
            static_cast<std::int64_t>(view.workspace_capacity_bytes);
        snapshot["view_workspace_tickets"] =
            static_cast<std::int64_t>(view.workspace_tickets);
    } else {
        snapshot["view_valid"] = false;
        snapshot["view_has_valid_input"] = false;
        snapshot["view_generation"] = 0;
        snapshot["view_frame_generation"] = 0;
        snapshot["view_workspace_bytes"] = 0;
        snapshot["view_workspace_tickets"] = 0;
    }

    if (georeference_) {
        const SpatialGeoreferenceSnapshot georeference =
            georeference_->snapshot();
        snapshot["georeference_valid"] = georeference.valid;
        snapshot["georeference_generation"] =
            static_cast<std::int64_t>(
                georeference.georeference_generation);
        snapshot["origin_rebase_generation"] =
            static_cast<std::int64_t>(
                georeference.origin_rebase_generation);
        snapshot["georeference_pending_events"] =
            static_cast<std::int64_t>(georeference.pending_events);
    } else {
        snapshot["georeference_valid"] = false;
        snapshot["georeference_generation"] = 0;
        snapshot["origin_rebase_generation"] = 0;
        snapshot["georeference_pending_events"] = 0;
    }

    const SpatialProcessServices* services =
        godot_spatial_process_services();
    if (services != nullptr) {
        const SpatialProcessServicesSnapshot process =
            services->snapshot();
        snapshot["process_device_domains"] =
            static_cast<std::int64_t>(
                process.rendering_device_domains);
        snapshot["process_world_runtimes"] =
            static_cast<std::int64_t>(process.world_runtimes);
        snapshot["process_live_views"] =
            static_cast<std::int64_t>(process.live_views);
    } else {
        snapshot["process_device_domains"] = 0;
        snapshot["process_world_runtimes"] = 0;
        snapshot["process_live_views"] = 0;
    }
    return snapshot;
}

} // namespace gdspatial::bootstrap
