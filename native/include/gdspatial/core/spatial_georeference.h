#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial {

using SpatialMatrix4d = std::array<double, 16>;

struct SpatialCartesian3d final {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;

    bool operator==(const SpatialCartesian3d&) const = default;
};

struct SpatialGeodeticPosition final {
    double longitude_degrees = 0.0;
    double latitude_degrees = 0.0;
    double ellipsoidal_height_m = 0.0;

    bool operator==(const SpatialGeodeticPosition&) const = default;
};

enum class SpatialGeoreferenceState : std::uint8_t {
    unconfigured,
    ready,
    stopping,
    stopped,
};

enum class SpatialGeoreferenceResult : std::uint8_t {
    accepted,
    unchanged,
    registered,
    removed,
    shutdown_started,
    shutdown_complete,
    invalid_input,
    unconfigured,
    not_found,
    identity_conflict,
    duplicate_transform_application,
    drain_pending,
    stopping,
};

struct SpatialResolvedContentTransform final {
    SpatialMatrix4d content_to_ecef{};
    std::uint64_t content_generation = 0;
    std::uint8_t tile_transform_applications = 1;
    std::uint8_t content_transform_applications = 0;
    std::uint8_t rtc_transform_applications = 0;
    std::uint8_t georeference_applications = 0;
};

struct SpatialTransformCompositionTrace final {
    std::uint8_t tile_transform_applications = 0;
    std::uint8_t content_transform_applications = 0;
    std::uint8_t rtc_transform_applications = 0;
    std::uint8_t georeference_applications = 0;
    std::uint8_t georeference_to_world_applications = 0;
    bool feature_geospatial_transform_complete = false;
};

struct SpatialComposedWorldTransform final {
    SpatialGeoreferenceResult result = SpatialGeoreferenceResult::invalid_input;
    SpatialMatrix4d content_to_world{};
    std::uint64_t composition_generation = 0;
    std::uint64_t georeference_generation = 0;
    std::uint64_t origin_rebase_generation = 0;
    std::uint64_t world_transform_generation = 0;
    std::uint64_t content_generation = 0;
    SpatialTransformCompositionTrace trace;
};

struct SpatialAnchorSnapshot final {
    std::uint64_t anchor_owner_id = 0;
    SpatialCartesian3d authoritative_ecef_m;
    SpatialGeodeticPosition wgs84;
    SpatialCartesian3d rebased_local_m;
    SpatialCartesian3d world_position_m;
    std::uint64_t origin_rebase_generation = 0;
    std::uint64_t world_transform_generation = 0;
};

enum class SpatialGeoreferenceEventKind : std::uint8_t {
    origin_rebased,
};

struct SpatialGeoreferenceEvent final {
    SpatialGeoreferenceEventKind kind =
        SpatialGeoreferenceEventKind::origin_rebased;
    std::uint64_t sequence = 0;
    std::uint64_t origin_rebase_generation = 0;
    SpatialCartesian3d previous_local_origin_m;
    SpatialCartesian3d current_local_origin_m;
    SpatialCartesian3d rebase_delta_m;
    SpatialCartesian3d visible_local_motion_m;
    std::size_t authoritative_anchor_count = 0;
};

struct SpatialGeoreferenceSnapshot final {
    bool valid = false;
    SpatialGeoreferenceState state = SpatialGeoreferenceState::unconfigured;
    std::uint64_t georeference_owner_id = 0;
    std::uint64_t world_owner_id = 0;
    std::string binding_path;
    SpatialGeodeticPosition origin_wgs84;
    SpatialCartesian3d origin_ecef_m;
    SpatialCartesian3d local_origin_m;
    SpatialMatrix4d enu_to_ecef{};
    SpatialMatrix4d ecef_to_rebased_local{};
    SpatialMatrix4d georeference_to_world{};
    std::uint64_t georeference_generation = 0;
    std::uint64_t origin_rebase_generation = 0;
    std::uint64_t world_transform_generation = 0;
    std::uint64_t composition_generation = 0;
    std::size_t anchors = 0;
    std::size_t pending_events = 0;
};

struct SpatialGeoreferenceIdentity final {
    std::string_view id;
    std::string_view geodetic_frame;
    std::string_view fixed_frame;
    std::string_view godot_axes;
    std::string_view units;
    std::string_view matrix_order;
    std::string_view composition_order;
    bool explicit_binding_path_required;
    bool parent_inference_allowed;
    bool origin_rebase_mutates_authoritative_anchor;
};

// Renderer-neutral, double-precision georeference. It is deliberately not a
// Godot Node/ClassDB type; the eventual ABI-approved SpatialGeoreference3D node
// will bind to it through an explicit georeference_path.
class SpatialGeoreference final {
public:
    SpatialGeoreference(
        std::uint64_t georeference_owner_id,
        std::uint64_t world_owner_id,
        std::string binding_path);
    ~SpatialGeoreference();

    SpatialGeoreference(const SpatialGeoreference&) = delete;
    SpatialGeoreference& operator=(const SpatialGeoreference&) = delete;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] SpatialGeoreferenceResult configure_wgs84_origin(
        const SpatialGeodeticPosition& origin);
    [[nodiscard]] SpatialGeoreferenceResult set_georeference_to_world(
        const SpatialMatrix4d& georeference_to_world);
    [[nodiscard]] SpatialGeoreferenceResult rebase_origin(
        const SpatialCartesian3d& new_local_origin_m);

    [[nodiscard]] SpatialGeoreferenceResult register_anchor_ecef(
        std::uint64_t anchor_owner_id,
        const SpatialCartesian3d& authoritative_ecef_m);
    [[nodiscard]] SpatialGeoreferenceResult register_anchor_wgs84(
        std::uint64_t anchor_owner_id,
        const SpatialGeodeticPosition& position);
    [[nodiscard]] SpatialGeoreferenceResult remove_anchor(
        std::uint64_t anchor_owner_id);
    [[nodiscard]] std::optional<SpatialAnchorSnapshot> anchor_snapshot(
        std::uint64_t anchor_owner_id) const;

    [[nodiscard]] SpatialComposedWorldTransform compose_resolved_content(
        const SpatialResolvedContentTransform& resolved_content);
    [[nodiscard]] SpatialCartesian3d ecef_to_rebased_local(
        const SpatialCartesian3d& ecef_m) const;
    [[nodiscard]] SpatialCartesian3d rebased_local_to_ecef(
        const SpatialCartesian3d& rebased_local_m) const;

    [[nodiscard]] std::vector<SpatialGeoreferenceEvent> consume_events();
    [[nodiscard]] SpatialGeoreferenceResult begin_shutdown();
    [[nodiscard]] SpatialGeoreferenceResult finish_shutdown();
    [[nodiscard]] SpatialGeoreferenceSnapshot snapshot() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] SpatialMatrix4d spatial_identity_matrix4d() noexcept;
[[nodiscard]] SpatialMatrix4d spatial_multiply_matrix4d(
    const SpatialMatrix4d& left,
    const SpatialMatrix4d& right) noexcept;
[[nodiscard]] SpatialCartesian3d spatial_transform_point(
    const SpatialMatrix4d& matrix,
    const SpatialCartesian3d& point) noexcept;
[[nodiscard]] std::optional<SpatialCartesian3d> spatial_wgs84_to_ecef(
    const SpatialGeodeticPosition& position) noexcept;
[[nodiscard]] std::optional<SpatialGeodeticPosition> spatial_ecef_to_wgs84(
    const SpatialCartesian3d& ecef_m) noexcept;

[[nodiscard]] const SpatialGeoreferenceIdentity&
spatial_georeference_identity() noexcept;
[[nodiscard]] std::string_view spatial_georeference_result_name(
    SpatialGeoreferenceResult result) noexcept;

} // namespace gdspatial
