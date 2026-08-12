#pragma once

#include <gdspatial/core/spatial_view_context.h>

#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/node_path.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/string_name.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/variant/vector2.hpp>

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace godot {
class Camera3D;
class Viewport;
} // namespace godot

namespace gdspatial::api {

enum class GDSpatialErrorCategory : std::int64_t {
    none = 0,
    invalid_input = 1,
    unsupported_content = 2,
    budget_failure = 3,
    network_failure = 4,
    missing_feature = 5,
    device_failure = 6,
    security_policy = 7,
    resource_limit = 8,
    cancelled = 9,
    internal_failure = 10,
};

struct GDSpatialPublicError final {
    GDSpatialErrorCategory category = GDSpatialErrorCategory::none;
    godot::StringName code;
    godot::String message;
    bool retryable = false;
    std::uint64_t generation = 0;

    void clear(std::uint64_t current_generation);
    void set(
        GDSpatialErrorCategory error_category,
        std::string_view stable_code,
        std::string_view redacted_message,
        bool can_retry,
        std::uint64_t current_generation);
    [[nodiscard]] godot::Dictionary dictionary() const;
};

void gdspatial_bind_error_category_constants(
    const godot::StringName& class_name);

// Internal lease only. Raw engine identities never cross the ClassDB surface.
struct GDSpatialSceneLease final {
    std::uint64_t rendering_device_owner_id = 0;
    std::uint64_t world_owner_id = 0;
    bool acquired = false;
};

struct GDSpatialPublicViewSample final {
    std::uint64_t view_owner_id = 0;
    std::uint64_t world_owner_id = 0;
    godot::NodePath view_path;
    godot::Transform3D camera_global_transform;
    // Exact column-major renderer inputs used to reject stale occlusion
    // evidence on the Cesium/main thread after any camera change.
    std::array<double, 16> view_matrix{};
    std::array<double, 16> projection_matrix{};
    std::int64_t projection = 0;
    double field_of_view_degrees = 75.0;
    double orthographic_size = 1.0;
    godot::Vector2 frustum_offset;
    double aspect_ratio = 1.0;
    std::uint32_t viewport_width = 1;
    std::uint32_t viewport_height = 1;
};

struct GDSpatialSceneBindingSnapshot final {
    std::uint64_t device_domains = 0;
    std::uint64_t world_runtimes = 0;
    std::uint64_t leases = 0;
    std::uint64_t published_views = 0;
};

[[nodiscard]] bool gdspatial_acquire_scene_lease(
    const godot::Ref<godot::World3D>& world,
    GDSpatialSceneLease& lease,
    godot::StringName& failure_code);

[[nodiscard]] bool gdspatial_acquire_scene_lease(
    const godot::Ref<godot::World3D>& world,
    const SpatialBudgetConfig& budget_config,
    GDSpatialSceneLease& lease,
    godot::StringName& failure_code);

[[nodiscard]] bool gdspatial_release_scene_lease(
    GDSpatialSceneLease& lease,
    godot::StringName& failure_code);

[[nodiscard]] SpatialViewInput gdspatial_camera_input(
    godot::Camera3D& camera,
    godot::Viewport& viewport);

[[nodiscard]] GDSpatialPublicViewSample gdspatial_view_sample(
    std::uint64_t view_owner_id,
    std::uint64_t world_owner_id,
    const godot::NodePath& view_path,
    godot::Camera3D& camera,
    godot::Viewport& viewport);

void gdspatial_publish_view(const GDSpatialPublicViewSample& sample);
void gdspatial_unpublish_view(
    std::uint64_t world_owner_id,
    std::uint64_t view_owner_id);
[[nodiscard]] std::vector<GDSpatialPublicViewSample>
gdspatial_view_samples(std::uint64_t world_owner_id);
[[nodiscard]] GDSpatialSceneBindingSnapshot
gdspatial_scene_binding_snapshot();

} // namespace gdspatial::api
