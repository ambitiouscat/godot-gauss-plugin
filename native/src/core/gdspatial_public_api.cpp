#include <gdspatial/core/gdspatial_public_api.h>

#include <gdspatial/core/godot_spatial_process_runtime.h>
#include <gdspatial/core/spatial_budget_coordinator.h>
#include <gdspatial/core/spatial_process_services.h>
#include <godot_cpp/classes/camera3d.hpp>
#ifdef GDSPATIAL_RES_TEST_HOOKS
#include <godot_cpp/classes/os.hpp>
#endif
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/projection.hpp>
#include <godot_cpp/variant/rect2.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

namespace gdspatial::api {
namespace {

struct DeviceLeaseRecord final {
    std::uint64_t leases = 0;
    bool owns_registration = false;
};

struct WorldLeaseRecord final {
    std::uint64_t rendering_device_owner_id = 0;
    std::uint64_t leases = 0;
    bool owns_registration = false;
};

struct SceneBindingRegistry final {
    std::mutex mutex;
    std::unordered_map<std::uint64_t, DeviceLeaseRecord> devices;
    std::unordered_map<std::uint64_t, WorldLeaseRecord> worlds;
    std::unordered_map<
        std::uint64_t,
        std::unordered_map<std::uint64_t, GDSpatialPublicViewSample>>
        views;
};

[[nodiscard]] SceneBindingRegistry& registry() {
    static SceneBindingRegistry value;
    return value;
}

[[nodiscard]] SpatialBudgetConfig public_budget_config() noexcept {
    SpatialBudgetConfig result{
        2ULL * 1024ULL * 1024ULL * 1024ULL,
        512ULL * 1024ULL * 1024ULL,
        2ULL * 1024ULL * 1024ULL * 1024ULL,
        512ULL * 1024ULL * 1024ULL,
        256ULL * 1024ULL * 1024ULL,
        1024ULL * 1024ULL * 1024ULL,
        32,
    };
#ifdef GDSPATIAL_RES_TEST_HOOKS
    godot::OS* os = godot::OS::get_singleton();
    if (os == nullptr) {
        return result;
    }
    const auto override_u64 =
        [os](
            const char* name,
            std::uint64_t& destination) {
            const godot::String value =
                os->get_environment(name);
            if (value.is_empty() ||
                !value.is_valid_int()) {
                return;
            }
            const std::int64_t parsed = value.to_int();
            if (parsed > 0) {
                destination =
                    static_cast<std::uint64_t>(parsed);
            }
        };
    override_u64(
        "GDSPATIAL_TEST_DEVICE_GPU_BYTES",
        result.device_gpu_bytes);
    override_u64(
        "GDSPATIAL_TEST_DEVICE_STAGING_BYTES",
        result.device_staging_bytes);
    override_u64(
        "GDSPATIAL_TEST_WORLD_DECODED_BYTES",
        result.world_decoded_bytes);
    override_u64(
        "GDSPATIAL_TEST_WORLD_TRANSITION_BYTES",
        result.world_transition_bytes);
    override_u64(
        "GDSPATIAL_TEST_VIEW_WORKSPACE_BYTES",
        result.view_workspace_bytes);
    override_u64(
        "GDSPATIAL_TEST_CESIUM_MAXIMUM_CACHED_BYTES",
        result.cesium_maximum_cached_bytes);
    const godot::String simultaneous =
        os->get_environment(
            "GDSPATIAL_TEST_MAXIMUM_SIMULTANEOUS_TILE_LOADS");
    if (!simultaneous.is_empty() &&
        simultaneous.is_valid_int()) {
        const std::int64_t parsed = simultaneous.to_int();
        if (parsed > 0 &&
            parsed <=
                std::numeric_limits<std::uint32_t>::max()) {
            result.maximum_simultaneous_tile_loads =
                static_cast<std::uint32_t>(parsed);
        }
    }
#endif
    return result;
}

[[nodiscard]] bool registration_accepted(
    SpatialProcessServicesResult result) noexcept {
    return result == SpatialProcessServicesResult::registered ||
        result == SpatialProcessServicesResult::already_registered;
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

[[nodiscard]] godot::String utf8_string(std::string_view value) {
    return godot::String::utf8(
        value.data(),
        static_cast<std::int64_t>(value.size()));
}

} // namespace

void GDSpatialPublicError::clear(const std::uint64_t current_generation) {
    category = GDSpatialErrorCategory::none;
    code = godot::StringName();
    message = godot::String();
    retryable = false;
    generation = current_generation;
}

void GDSpatialPublicError::set(
    const GDSpatialErrorCategory error_category,
    const std::string_view stable_code,
    const std::string_view redacted_message,
    const bool can_retry,
    const std::uint64_t current_generation) {
    category = error_category;
    code = godot::StringName(utf8_string(stable_code));
    message = utf8_string(redacted_message);
    retryable = can_retry;
    generation = current_generation;
}

godot::Dictionary GDSpatialPublicError::dictionary() const {
    godot::Dictionary result;
    result["category"] = static_cast<std::int64_t>(category);
    result["code"] = code;
    result["message"] = message;
    result["retryable"] = retryable;
    result["generation"] = static_cast<std::int64_t>(generation);
    return result;
}

void gdspatial_bind_error_category_constants(
    const godot::StringName& class_name) {
    constexpr std::string_view enum_name = "ErrorCategory";
    const godot::StringName godot_enum_name =
        godot::StringName(utf8_string(enum_name));
    const auto bind = [&](const char* name, const std::int64_t value) {
        godot::ClassDB::bind_integer_constant(
            class_name,
            godot_enum_name,
            godot::StringName(name),
            value);
    };
    bind("NONE", 0);
    bind("INVALID_INPUT", 1);
    bind("UNSUPPORTED_CONTENT", 2);
    bind("BUDGET_FAILURE", 3);
    bind("NETWORK_FAILURE", 4);
    bind("MISSING_FEATURE", 5);
    bind("DEVICE_FAILURE", 6);
    bind("SECURITY_POLICY", 7);
    bind("RESOURCE_LIMIT", 8);
    bind("CANCELLED", 9);
    bind("INTERNAL_FAILURE", 10);
}

bool gdspatial_acquire_scene_lease(
    const godot::Ref<godot::World3D>& world,
    GDSpatialSceneLease& lease,
    godot::StringName& failure_code) {
    return gdspatial_acquire_scene_lease(
        world,
        public_budget_config(),
        lease,
        failure_code);
}

bool gdspatial_acquire_scene_lease(
    const godot::Ref<godot::World3D>& world,
    const SpatialBudgetConfig& budget_config,
    GDSpatialSceneLease& lease,
    godot::StringName& failure_code) {
    failure_code = godot::StringName();
    if (lease.acquired) {
        failure_code = godot::StringName("LEASE_ALREADY_ACQUIRED");
        return false;
    }

    godot::RenderingServer* rendering_server =
        godot::RenderingServer::get_singleton();
    godot::RenderingDevice* rendering_device =
        rendering_server == nullptr
        ? nullptr
        : rendering_server->get_rendering_device();
    SpatialProcessServices* services = godot_spatial_process_services();
    if (world.is_null() || rendering_device == nullptr || services == nullptr ||
        !services->valid() || !world->get_scenario().is_valid() ||
        !world->get_space().is_valid()) {
        failure_code = godot::StringName("SCENE_BINDING_UNAVAILABLE");
        return false;
    }

    const std::uint64_t device_id = rendering_device->get_instance_id();
    const std::uint64_t world_id = world->get_instance_id();
    if (device_id == 0 || world_id == 0 || device_id == world_id) {
        failure_code = godot::StringName("SCENE_IDENTITY_INVALID");
        return false;
    }

    SceneBindingRegistry& state = registry();
    std::scoped_lock lock(state.mutex);
    auto device = state.devices.find(device_id);
    bool created_device_record = false;
    if (device == state.devices.end()) {
        const SpatialProcessServicesResult device_result =
            services->register_rendering_device(
                device_id,
                budget_config);
        if (!registration_accepted(device_result)) {
            failure_code = godot::StringName("DEVICE_REGISTRATION_FAILED");
            return false;
        }
        device = state.devices
                     .emplace(
                         device_id,
                         DeviceLeaseRecord{
                             0,
                             device_result ==
                                 SpatialProcessServicesResult::registered})
                     .first;
        created_device_record = true;
    }

    auto world_record = state.worlds.find(world_id);
    if (world_record == state.worlds.end()) {
        const SpatialProcessServicesResult world_result =
            services->register_world(world_id, device_id);
        if (!registration_accepted(world_result)) {
            if (created_device_record && device->second.leases == 0 &&
                device->second.owns_registration) {
                (void)services->remove_rendering_device(device_id);
                state.devices.erase(device);
            }
            failure_code = godot::StringName("WORLD_REGISTRATION_FAILED");
            return false;
        }
        world_record = state.worlds
                           .emplace(
                               world_id,
                               WorldLeaseRecord{
                                   device_id,
                                   0,
                                   world_result ==
                                       SpatialProcessServicesResult::registered})
                           .first;
    } else if (
        world_record->second.rendering_device_owner_id != device_id) {
        failure_code = godot::StringName("WORLD_DEVICE_IDENTITY_CONFLICT");
        return false;
    }

    ++device->second.leases;
    ++world_record->second.leases;
    lease.rendering_device_owner_id = device_id;
    lease.world_owner_id = world_id;
    lease.acquired = true;
    return true;
}

bool gdspatial_release_scene_lease(
    GDSpatialSceneLease& lease,
    godot::StringName& failure_code) {
    failure_code = godot::StringName();
    if (!lease.acquired) {
        return true;
    }
    SpatialProcessServices* services = godot_spatial_process_services();
    if (services == nullptr) {
        failure_code = godot::StringName("PROCESS_SERVICES_UNAVAILABLE");
        return false;
    }

    SceneBindingRegistry& state = registry();
    std::scoped_lock lock(state.mutex);
    const auto world = state.worlds.find(lease.world_owner_id);
    const auto device =
        state.devices.find(lease.rendering_device_owner_id);
    if (world == state.worlds.end() || device == state.devices.end() ||
        world->second.rendering_device_owner_id !=
            lease.rendering_device_owner_id ||
        world->second.leases == 0 || device->second.leases == 0) {
        failure_code = godot::StringName("LEASE_IDENTITY_INVALID");
        return false;
    }

    const bool release_world =
        world->second.leases == 1 &&
        world->second.owns_registration;
    const bool release_device =
        device->second.leases == 1 &&
        device->second.owns_registration;
    if (release_world) {
        const SpatialProcessServicesResult world_result =
            services->remove_world(lease.world_owner_id);
        if (world_result != SpatialProcessServicesResult::removed) {
            failure_code = godot::StringName("WORLD_RELEASE_FAILED");
            return false;
        }
    }

    if (release_device) {
        const SpatialProcessServicesResult device_result =
            services->remove_rendering_device(
                lease.rendering_device_owner_id);
        if (device_result != SpatialProcessServicesResult::removed) {
            if (release_world) {
                const SpatialProcessServicesResult restore =
                    services->register_world(
                        lease.world_owner_id,
                        lease.rendering_device_owner_id);
                if (restore != SpatialProcessServicesResult::registered &&
                    restore !=
                        SpatialProcessServicesResult::already_registered) {
                    failure_code =
                        godot::StringName("SCENE_RELEASE_ROLLBACK_FAILED");
                    return false;
                }
            }
            failure_code = godot::StringName("DEVICE_RELEASE_FAILED");
            return false;
        }
    }

    --world->second.leases;
    --device->second.leases;
    if (world->second.leases == 0) {
        state.views.erase(lease.world_owner_id);
        state.worlds.erase(world);
    }

    if (device->second.leases == 0) {
        state.devices.erase(device);
    }

    lease = {};
    return true;
}

SpatialViewInput gdspatial_camera_input(
    godot::Camera3D& camera,
    godot::Viewport& viewport) {
    const godot::Vector2 visible_size =
        viewport.get_visible_rect().get_size();
    const double clamped_width = std::clamp(
        static_cast<double>(visible_size.x),
        1.0,
        static_cast<double>(
            std::numeric_limits<std::uint32_t>::max()));
    const double clamped_height = std::clamp(
        static_cast<double>(visible_size.y),
        1.0,
        static_cast<double>(
            std::numeric_limits<std::uint32_t>::max()));

    SpatialViewInput input;
    input.source = SpatialViewSourceKind::runtime_camera;
    input.camera_owner_id = camera.get_instance_id();
    input.viewport_owner_id = viewport.get_instance_id();
    input.view_matrix = projection_values(
        godot::Projection(
            camera.get_camera_transform().affine_inverse()));
    input.projection_matrix =
        projection_values(camera.get_camera_projection());
    input.viewport_width =
        static_cast<std::uint32_t>(clamped_width);
    input.viewport_height =
        static_cast<std::uint32_t>(clamped_height);
    input.subview_count = 1;
    return input;
}

GDSpatialPublicViewSample gdspatial_view_sample(
    const std::uint64_t view_owner_id,
    const std::uint64_t world_owner_id,
    const godot::NodePath& view_path,
    godot::Camera3D& camera,
    godot::Viewport& viewport) {
    const godot::Vector2 visible_size =
        viewport.get_visible_rect().get_size();
    const double width =
        std::max(1.0, static_cast<double>(visible_size.x));
    const double height =
        std::max(1.0, static_cast<double>(visible_size.y));
    GDSpatialPublicViewSample sample;
    sample.view_owner_id = view_owner_id;
    sample.world_owner_id = world_owner_id;
    sample.view_path = view_path;
    sample.camera_global_transform = camera.get_global_transform();
    sample.view_matrix = projection_values(
        godot::Projection(
            camera.get_camera_transform().affine_inverse()));
    sample.projection_matrix =
        projection_values(camera.get_camera_projection());
    sample.projection = static_cast<std::int64_t>(
        camera.get_projection());
    sample.field_of_view_degrees =
        static_cast<double>(camera.get_fov());
    sample.orthographic_size =
        static_cast<double>(camera.get_size());
    sample.frustum_offset = camera.get_frustum_offset();
    sample.aspect_ratio = width / height;
    sample.viewport_width = static_cast<std::uint32_t>(
        std::min(
            width,
            static_cast<double>(
                std::numeric_limits<std::uint32_t>::max())));
    sample.viewport_height = static_cast<std::uint32_t>(
        std::min(
            height,
            static_cast<double>(
                std::numeric_limits<std::uint32_t>::max())));
    return sample;
}

void gdspatial_publish_view(
    const GDSpatialPublicViewSample& sample) {
    if (sample.view_owner_id == 0 || sample.world_owner_id == 0) {
        return;
    }
    SceneBindingRegistry& state = registry();
    std::scoped_lock lock(state.mutex);
    state.views[sample.world_owner_id][sample.view_owner_id] = sample;
}

void gdspatial_unpublish_view(
    const std::uint64_t world_owner_id,
    const std::uint64_t view_owner_id) {
    SceneBindingRegistry& state = registry();
    std::scoped_lock lock(state.mutex);
    const auto world_views = state.views.find(world_owner_id);
    if (world_views == state.views.end()) {
        return;
    }
    world_views->second.erase(view_owner_id);
    if (world_views->second.empty()) {
        state.views.erase(world_views);
    }
}

std::vector<GDSpatialPublicViewSample> gdspatial_view_samples(
    const std::uint64_t world_owner_id) {
    SceneBindingRegistry& state = registry();
    std::scoped_lock lock(state.mutex);
    std::vector<GDSpatialPublicViewSample> result;
    const auto world_views = state.views.find(world_owner_id);
    if (world_views == state.views.end()) {
        return result;
    }
    result.reserve(world_views->second.size());
    for (const auto& [view_id, sample] : world_views->second) {
        (void)view_id;
        result.push_back(sample);
    }
    std::sort(
        result.begin(),
        result.end(),
        [](const auto& left, const auto& right) {
            return left.view_owner_id < right.view_owner_id;
        });
    return result;
}

GDSpatialSceneBindingSnapshot gdspatial_scene_binding_snapshot() {
    SceneBindingRegistry& state = registry();
    std::scoped_lock lock(state.mutex);
    GDSpatialSceneBindingSnapshot result;
    result.device_domains =
        static_cast<std::uint64_t>(state.devices.size());
    result.world_runtimes =
        static_cast<std::uint64_t>(state.worlds.size());
    for (const auto& [device_id, device] : state.devices) {
        (void)device_id;
        result.leases += device.leases;
    }
    for (const auto& [world_id, views] : state.views) {
        (void)world_id;
        result.published_views +=
            static_cast<std::uint64_t>(views.size());
    }
    return result;
}

} // namespace gdspatial::api
