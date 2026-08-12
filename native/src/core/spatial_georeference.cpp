#include <gdspatial/core/spatial_georeference.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <utility>

#ifndef GDSPATIAL_GEOREFERENCE_ID
#error "GDSPATIAL_GEOREFERENCE_ID must come from the checked Core contract"
#endif

#ifndef GDSPATIAL_GEOREFERENCE_MAX_BINDING_PATH_BYTES
#error "GDSPATIAL_GEOREFERENCE_MAX_BINDING_PATH_BYTES must come from the checked Core contract"
#endif

#ifndef GDSPATIAL_GEOREFERENCE_MAX_HEIGHT_M
#error "GDSPATIAL_GEOREFERENCE_MAX_HEIGHT_M must come from the checked Core contract"
#endif

#ifndef GDSPATIAL_GEOREFERENCE_MAX_LOCAL_ORIGIN_M
#error "GDSPATIAL_GEOREFERENCE_MAX_LOCAL_ORIGIN_M must come from the checked Core contract"
#endif

namespace gdspatial {
namespace {

constexpr double wgs84_a = 6378137.0;
constexpr double wgs84_f = 1.0 / 298.257223563;
constexpr double wgs84_b = wgs84_a * (1.0 - wgs84_f);
constexpr double wgs84_e2 = wgs84_f * (2.0 - wgs84_f);
constexpr double pi = 3.141592653589793238462643383279502884;
constexpr double degrees_to_radians = pi / 180.0;
constexpr double radians_to_degrees = 180.0 / pi;

[[nodiscard]] bool finite(double value) noexcept {
    return std::isfinite(value);
}

[[nodiscard]] bool finite_point(const SpatialCartesian3d& point) noexcept {
    return finite(point.x) && finite(point.y) && finite(point.z);
}

[[nodiscard]] bool finite_matrix(const SpatialMatrix4d& matrix) noexcept {
    return std::all_of(matrix.begin(), matrix.end(), finite);
}

[[nodiscard]] bool affine_matrix(const SpatialMatrix4d& matrix) noexcept {
    return finite_matrix(matrix) && matrix[3] == 0.0 && matrix[7] == 0.0 &&
        matrix[11] == 0.0 && matrix[15] == 1.0;
}

[[nodiscard]] bool valid_geodetic(
    const SpatialGeodeticPosition& position) noexcept {
    return finite(position.longitude_degrees) &&
        finite(position.latitude_degrees) &&
        finite(position.ellipsoidal_height_m) &&
        position.longitude_degrees >= -180.0 &&
        position.longitude_degrees <= 180.0 &&
        position.latitude_degrees >= -90.0 &&
        position.latitude_degrees <= 90.0 &&
        std::abs(position.ellipsoidal_height_m) <=
            static_cast<double>(GDSPATIAL_GEOREFERENCE_MAX_HEIGHT_M);
}

[[nodiscard]] bool valid_local_origin(
    const SpatialCartesian3d& point) noexcept {
    const double limit =
        static_cast<double>(GDSPATIAL_GEOREFERENCE_MAX_LOCAL_ORIGIN_M);
    return finite_point(point) && std::abs(point.x) <= limit &&
        std::abs(point.y) <= limit && std::abs(point.z) <= limit;
}

[[nodiscard]] bool valid_binding_path(std::string_view path) noexcept {
    if (path.empty() ||
        path.size() > GDSPATIAL_GEOREFERENCE_MAX_BINDING_PATH_BYTES) {
        return false;
    }
    return std::all_of(path.begin(), path.end(), [](unsigned char value) {
        return value >= 0x20U && value != 0x7fU;
    });
}

[[nodiscard]] SpatialCartesian3d subtract(
    const SpatialCartesian3d& left,
    const SpatialCartesian3d& right) noexcept {
    return {left.x - right.x, left.y - right.y, left.z - right.z};
}

[[nodiscard]] SpatialCartesian3d negate(
    const SpatialCartesian3d& value) noexcept {
    return {-value.x, -value.y, -value.z};
}

[[nodiscard]] SpatialMatrix4d enu_to_ecef_matrix(
    const SpatialGeodeticPosition& origin,
    const SpatialCartesian3d& ecef) noexcept {
    const double longitude = origin.longitude_degrees * degrees_to_radians;
    const double latitude = origin.latitude_degrees * degrees_to_radians;
    const double sin_latitude = std::sin(latitude);
    const double cos_latitude = std::cos(latitude);
    const double sin_longitude = std::sin(longitude);
    const double cos_longitude = std::cos(longitude);
    return {
        -sin_longitude,
        cos_longitude,
        0.0,
        0.0,
        -sin_latitude * cos_longitude,
        -sin_latitude * sin_longitude,
        cos_latitude,
        0.0,
        cos_latitude * cos_longitude,
        cos_latitude * sin_longitude,
        sin_latitude,
        0.0,
        ecef.x,
        ecef.y,
        ecef.z,
        1.0,
    };
}

[[nodiscard]] SpatialMatrix4d ecef_to_base_local_matrix(
    const SpatialGeodeticPosition& origin,
    const SpatialCartesian3d& ecef) noexcept {
    const double longitude = origin.longitude_degrees * degrees_to_radians;
    const double latitude = origin.latitude_degrees * degrees_to_radians;
    const double sin_latitude = std::sin(latitude);
    const double cos_latitude = std::cos(latitude);
    const double sin_longitude = std::sin(longitude);
    const double cos_longitude = std::cos(longitude);
    const SpatialCartesian3d east{
        -sin_longitude,
        cos_longitude,
        0.0,
    };
    const SpatialCartesian3d north{
        -sin_latitude * cos_longitude,
        -sin_latitude * sin_longitude,
        cos_latitude,
    };
    const SpatialCartesian3d up{
        cos_latitude * cos_longitude,
        cos_latitude * sin_longitude,
        sin_latitude,
    };
    const double east_translation =
        -(east.x * ecef.x + east.y * ecef.y + east.z * ecef.z);
    const double up_translation =
        -(up.x * ecef.x + up.y * ecef.y + up.z * ecef.z);
    const double negative_north_translation =
        north.x * ecef.x + north.y * ecef.y + north.z * ecef.z;
    return {
        east.x,
        up.x,
        -north.x,
        0.0,
        east.y,
        up.y,
        -north.y,
        0.0,
        east.z,
        up.z,
        -north.z,
        0.0,
        east_translation,
        up_translation,
        negative_north_translation,
        1.0,
    };
}

} // namespace

SpatialMatrix4d spatial_identity_matrix4d() noexcept {
    return {
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0,
    };
}

SpatialMatrix4d spatial_multiply_matrix4d(
    const SpatialMatrix4d& left,
    const SpatialMatrix4d& right) noexcept {
    SpatialMatrix4d result{};
    for (std::size_t column = 0; column < 4; ++column) {
        for (std::size_t row = 0; row < 4; ++row) {
            double value = 0.0;
            for (std::size_t index = 0; index < 4; ++index) {
                value += left[index * 4 + row] * right[column * 4 + index];
            }
            result[column * 4 + row] = value;
        }
    }
    return result;
}

SpatialCartesian3d spatial_transform_point(
    const SpatialMatrix4d& matrix,
    const SpatialCartesian3d& point) noexcept {
    return {
        matrix[0] * point.x + matrix[4] * point.y + matrix[8] * point.z +
            matrix[12],
        matrix[1] * point.x + matrix[5] * point.y + matrix[9] * point.z +
            matrix[13],
        matrix[2] * point.x + matrix[6] * point.y + matrix[10] * point.z +
            matrix[14],
    };
}

std::optional<SpatialCartesian3d> spatial_wgs84_to_ecef(
    const SpatialGeodeticPosition& position) noexcept {
    if (!valid_geodetic(position)) {
        return std::nullopt;
    }
    const double longitude = position.longitude_degrees * degrees_to_radians;
    const double latitude = position.latitude_degrees * degrees_to_radians;
    const double sin_latitude = std::sin(latitude);
    const double cos_latitude = std::cos(latitude);
    const double prime_vertical =
        wgs84_a /
        std::sqrt(1.0 - wgs84_e2 * sin_latitude * sin_latitude);
    return SpatialCartesian3d{
        (prime_vertical + position.ellipsoidal_height_m) * cos_latitude *
            std::cos(longitude),
        (prime_vertical + position.ellipsoidal_height_m) * cos_latitude *
            std::sin(longitude),
        (prime_vertical * (1.0 - wgs84_e2) +
         position.ellipsoidal_height_m) *
            sin_latitude,
    };
}

std::optional<SpatialGeodeticPosition> spatial_ecef_to_wgs84(
    const SpatialCartesian3d& ecef_m) noexcept {
    if (!finite_point(ecef_m)) {
        return std::nullopt;
    }
    const double horizontal = std::hypot(ecef_m.x, ecef_m.y);
    if (horizontal < 1e-12 && std::abs(ecef_m.z) < 1e-12) {
        return std::nullopt;
    }
    const double longitude = std::atan2(ecef_m.y, ecef_m.x);
    if (horizontal < 1e-9) {
        return SpatialGeodeticPosition{
            longitude * radians_to_degrees,
            std::copysign(90.0, ecef_m.z),
            std::abs(ecef_m.z) - wgs84_b,
        };
    }

    double latitude =
        std::atan2(ecef_m.z, horizontal * (1.0 - wgs84_e2));
    double height = 0.0;
    for (int iteration = 0; iteration < 15; ++iteration) {
        const double sin_latitude = std::sin(latitude);
        const double prime_vertical =
            wgs84_a /
            std::sqrt(1.0 - wgs84_e2 * sin_latitude * sin_latitude);
        height = horizontal / std::cos(latitude) - prime_vertical;
        const double denominator =
            horizontal *
            (1.0 - wgs84_e2 * prime_vertical /
                       (prime_vertical + height));
        const double next = std::atan2(ecef_m.z, denominator);
        if (std::abs(next - latitude) < 1e-14) {
            latitude = next;
            break;
        }
        latitude = next;
    }
    const double sin_latitude = std::sin(latitude);
    const double prime_vertical =
        wgs84_a /
        std::sqrt(1.0 - wgs84_e2 * sin_latitude * sin_latitude);
    height = horizontal / std::cos(latitude) - prime_vertical;
    SpatialGeodeticPosition result{
        longitude * radians_to_degrees,
        latitude * radians_to_degrees,
        height,
    };
    return valid_geodetic(result)
        ? std::optional<SpatialGeodeticPosition>(result)
        : std::nullopt;
}

class SpatialGeoreference::Impl final {
public:
    Impl(
        std::uint64_t georeference_id,
        std::uint64_t world_id,
        std::string explicit_binding_path)
        : georeference_owner_id(georeference_id),
          world_owner_id(world_id),
          binding_path(std::move(explicit_binding_path)),
          georeference_to_world(spatial_identity_matrix4d()) {
        valid = georeference_owner_id != 0 && world_owner_id != 0 &&
            georeference_owner_id != world_owner_id &&
            valid_binding_path(binding_path);
    }

    void update_rebased_matrix() {
        ecef_to_rebased_local = ecef_to_base_local;
        ecef_to_rebased_local[12] -= local_origin_m.x;
        ecef_to_rebased_local[13] -= local_origin_m.y;
        ecef_to_rebased_local[14] -= local_origin_m.z;
    }

    [[nodiscard]] SpatialCartesian3d local_to_ecef(
        const SpatialCartesian3d& rebased) const noexcept {
        const SpatialCartesian3d base{
            rebased.x + local_origin_m.x,
            rebased.y + local_origin_m.y,
            rebased.z + local_origin_m.z,
        };
        const SpatialCartesian3d enu{base.x, -base.z, base.y};
        return spatial_transform_point(enu_to_ecef, enu);
    }

    std::uint64_t georeference_owner_id = 0;
    std::uint64_t world_owner_id = 0;
    std::string binding_path;
    bool valid = false;
    SpatialGeoreferenceState state = SpatialGeoreferenceState::unconfigured;
    SpatialGeodeticPosition origin_wgs84;
    SpatialCartesian3d origin_ecef_m;
    SpatialCartesian3d local_origin_m;
    SpatialMatrix4d enu_to_ecef{};
    SpatialMatrix4d ecef_to_base_local{};
    SpatialMatrix4d ecef_to_rebased_local{};
    SpatialMatrix4d georeference_to_world{};
    std::uint64_t georeference_generation = 0;
    std::uint64_t origin_rebase_generation = 0;
    std::uint64_t world_transform_generation = 0;
    std::uint64_t composition_generation = 0;
    std::uint64_t next_event_sequence = 1;
    std::unordered_map<std::uint64_t, SpatialCartesian3d> anchors;
    std::vector<SpatialGeoreferenceEvent> events;
};

SpatialGeoreference::SpatialGeoreference(
    std::uint64_t georeference_owner_id,
    std::uint64_t world_owner_id,
    std::string binding_path)
    : impl_(std::make_unique<Impl>(
          georeference_owner_id,
          world_owner_id,
          std::move(binding_path))) {}

SpatialGeoreference::~SpatialGeoreference() = default;

bool SpatialGeoreference::valid() const noexcept { return impl_->valid; }

SpatialGeoreferenceResult SpatialGeoreference::configure_wgs84_origin(
    const SpatialGeodeticPosition& origin) {
    if (impl_->state == SpatialGeoreferenceState::stopping ||
        impl_->state == SpatialGeoreferenceState::stopped) {
        return SpatialGeoreferenceResult::stopping;
    }
    const std::optional<SpatialCartesian3d> ecef = spatial_wgs84_to_ecef(origin);
    if (!impl_->valid || !ecef) {
        return SpatialGeoreferenceResult::invalid_input;
    }
    if (impl_->state == SpatialGeoreferenceState::ready) {
        return impl_->origin_wgs84 == origin
            ? SpatialGeoreferenceResult::unchanged
            : SpatialGeoreferenceResult::identity_conflict;
    }
    impl_->origin_wgs84 = origin;
    impl_->origin_ecef_m = *ecef;
    impl_->enu_to_ecef = enu_to_ecef_matrix(origin, *ecef);
    impl_->ecef_to_base_local = ecef_to_base_local_matrix(origin, *ecef);
    impl_->update_rebased_matrix();
    impl_->georeference_generation = 1;
    impl_->state = SpatialGeoreferenceState::ready;
    return SpatialGeoreferenceResult::accepted;
}

SpatialGeoreferenceResult SpatialGeoreference::set_georeference_to_world(
    const SpatialMatrix4d& georeference_to_world) {
    if (impl_->state == SpatialGeoreferenceState::stopping ||
        impl_->state == SpatialGeoreferenceState::stopped) {
        return SpatialGeoreferenceResult::stopping;
    }
    if (impl_->state != SpatialGeoreferenceState::ready) {
        return SpatialGeoreferenceResult::unconfigured;
    }
    if (!affine_matrix(georeference_to_world) ||
        impl_->world_transform_generation ==
            std::numeric_limits<std::uint64_t>::max()) {
        return SpatialGeoreferenceResult::invalid_input;
    }
    if (impl_->georeference_to_world == georeference_to_world) {
        return SpatialGeoreferenceResult::unchanged;
    }
    impl_->georeference_to_world = georeference_to_world;
    ++impl_->world_transform_generation;
    return SpatialGeoreferenceResult::accepted;
}

SpatialGeoreferenceResult SpatialGeoreference::rebase_origin(
    const SpatialCartesian3d& new_local_origin_m) {
    if (impl_->state == SpatialGeoreferenceState::stopping ||
        impl_->state == SpatialGeoreferenceState::stopped) {
        return SpatialGeoreferenceResult::stopping;
    }
    if (impl_->state != SpatialGeoreferenceState::ready) {
        return SpatialGeoreferenceResult::unconfigured;
    }
    if (!valid_local_origin(new_local_origin_m) ||
        impl_->origin_rebase_generation ==
            std::numeric_limits<std::uint64_t>::max() ||
        impl_->next_event_sequence == std::numeric_limits<std::uint64_t>::max()) {
        return SpatialGeoreferenceResult::invalid_input;
    }
    if (impl_->local_origin_m == new_local_origin_m) {
        return SpatialGeoreferenceResult::unchanged;
    }
    const SpatialCartesian3d previous = impl_->local_origin_m;
    const SpatialCartesian3d delta = subtract(new_local_origin_m, previous);
    impl_->local_origin_m = new_local_origin_m;
    ++impl_->origin_rebase_generation;
    impl_->update_rebased_matrix();
    impl_->events.push_back({
        SpatialGeoreferenceEventKind::origin_rebased,
        impl_->next_event_sequence++,
        impl_->origin_rebase_generation,
        previous,
        new_local_origin_m,
        delta,
        negate(delta),
        impl_->anchors.size(),
    });
    return SpatialGeoreferenceResult::accepted;
}

SpatialGeoreferenceResult SpatialGeoreference::register_anchor_ecef(
    std::uint64_t anchor_owner_id,
    const SpatialCartesian3d& authoritative_ecef_m) {
    if (impl_->state == SpatialGeoreferenceState::stopping ||
        impl_->state == SpatialGeoreferenceState::stopped) {
        return SpatialGeoreferenceResult::stopping;
    }
    if (impl_->state != SpatialGeoreferenceState::ready) {
        return SpatialGeoreferenceResult::unconfigured;
    }
    if (anchor_owner_id == 0 ||
        anchor_owner_id == impl_->georeference_owner_id ||
        anchor_owner_id == impl_->world_owner_id ||
        !finite_point(authoritative_ecef_m) ||
        !spatial_ecef_to_wgs84(authoritative_ecef_m)) {
        return SpatialGeoreferenceResult::invalid_input;
    }
    const auto known = impl_->anchors.find(anchor_owner_id);
    if (known != impl_->anchors.end()) {
        return known->second == authoritative_ecef_m
            ? SpatialGeoreferenceResult::unchanged
            : SpatialGeoreferenceResult::identity_conflict;
    }
    impl_->anchors.emplace(anchor_owner_id, authoritative_ecef_m);
    return SpatialGeoreferenceResult::registered;
}

SpatialGeoreferenceResult SpatialGeoreference::register_anchor_wgs84(
    std::uint64_t anchor_owner_id,
    const SpatialGeodeticPosition& position) {
    const std::optional<SpatialCartesian3d> ecef = spatial_wgs84_to_ecef(position);
    return ecef
        ? register_anchor_ecef(anchor_owner_id, *ecef)
        : SpatialGeoreferenceResult::invalid_input;
}

SpatialGeoreferenceResult SpatialGeoreference::remove_anchor(
    std::uint64_t anchor_owner_id) {
    if (impl_->state == SpatialGeoreferenceState::stopped) {
        return SpatialGeoreferenceResult::stopping;
    }
    return impl_->anchors.erase(anchor_owner_id) == 1
        ? SpatialGeoreferenceResult::removed
        : SpatialGeoreferenceResult::not_found;
}

std::optional<SpatialAnchorSnapshot> SpatialGeoreference::anchor_snapshot(
    std::uint64_t anchor_owner_id) const {
    if (impl_->state == SpatialGeoreferenceState::unconfigured ||
        impl_->state == SpatialGeoreferenceState::stopped) {
        return std::nullopt;
    }
    const auto anchor = impl_->anchors.find(anchor_owner_id);
    if (anchor == impl_->anchors.end()) {
        return std::nullopt;
    }
    const std::optional<SpatialGeodeticPosition> wgs84 =
        spatial_ecef_to_wgs84(anchor->second);
    if (!wgs84) {
        return std::nullopt;
    }
    const SpatialCartesian3d local =
        spatial_transform_point(impl_->ecef_to_rebased_local, anchor->second);
    return SpatialAnchorSnapshot{
        anchor_owner_id,
        anchor->second,
        *wgs84,
        local,
        spatial_transform_point(impl_->georeference_to_world, local),
        impl_->origin_rebase_generation,
        impl_->world_transform_generation,
    };
}

SpatialComposedWorldTransform SpatialGeoreference::compose_resolved_content(
    const SpatialResolvedContentTransform& resolved_content) {
    SpatialComposedWorldTransform result;
    if (impl_->state == SpatialGeoreferenceState::stopping ||
        impl_->state == SpatialGeoreferenceState::stopped) {
        result.result = SpatialGeoreferenceResult::stopping;
        return result;
    }
    if (impl_->state != SpatialGeoreferenceState::ready) {
        result.result = SpatialGeoreferenceResult::unconfigured;
        return result;
    }
    if (resolved_content.content_generation == 0 ||
        !affine_matrix(resolved_content.content_to_ecef) ||
        impl_->composition_generation ==
            std::numeric_limits<std::uint64_t>::max()) {
        result.result = SpatialGeoreferenceResult::invalid_input;
        return result;
    }
    if (resolved_content.tile_transform_applications != 1 ||
        resolved_content.content_transform_applications > 1 ||
        resolved_content.rtc_transform_applications > 1 ||
        resolved_content.georeference_applications != 0) {
        result.result =
            SpatialGeoreferenceResult::duplicate_transform_application;
        return result;
    }
    const SpatialMatrix4d content_to_local = spatial_multiply_matrix4d(
        impl_->ecef_to_rebased_local,
        resolved_content.content_to_ecef);
    result.result = SpatialGeoreferenceResult::accepted;
    result.content_to_world = spatial_multiply_matrix4d(
        impl_->georeference_to_world,
        content_to_local);
    result.composition_generation = ++impl_->composition_generation;
    result.georeference_generation = impl_->georeference_generation;
    result.origin_rebase_generation = impl_->origin_rebase_generation;
    result.world_transform_generation = impl_->world_transform_generation;
    result.content_generation = resolved_content.content_generation;
    result.trace = {
        resolved_content.tile_transform_applications,
        resolved_content.content_transform_applications,
        resolved_content.rtc_transform_applications,
        1,
        1,
        true,
    };
    return result;
}

SpatialCartesian3d SpatialGeoreference::ecef_to_rebased_local(
    const SpatialCartesian3d& ecef_m) const {
    if (impl_->state != SpatialGeoreferenceState::ready ||
        !finite_point(ecef_m)) {
        const double nan = std::numeric_limits<double>::quiet_NaN();
        return {nan, nan, nan};
    }
    return spatial_transform_point(impl_->ecef_to_rebased_local, ecef_m);
}

SpatialCartesian3d SpatialGeoreference::rebased_local_to_ecef(
    const SpatialCartesian3d& rebased_local_m) const {
    if (impl_->state != SpatialGeoreferenceState::ready ||
        !finite_point(rebased_local_m)) {
        const double nan = std::numeric_limits<double>::quiet_NaN();
        return {nan, nan, nan};
    }
    return impl_->local_to_ecef(rebased_local_m);
}

std::vector<SpatialGeoreferenceEvent> SpatialGeoreference::consume_events() {
    std::vector<SpatialGeoreferenceEvent> result;
    result.swap(impl_->events);
    return result;
}

SpatialGeoreferenceResult SpatialGeoreference::begin_shutdown() {
    if (impl_->state == SpatialGeoreferenceState::stopped) {
        return SpatialGeoreferenceResult::shutdown_complete;
    }
    if (impl_->state == SpatialGeoreferenceState::stopping) {
        return SpatialGeoreferenceResult::stopping;
    }
    impl_->state = SpatialGeoreferenceState::stopping;
    return SpatialGeoreferenceResult::shutdown_started;
}

SpatialGeoreferenceResult SpatialGeoreference::finish_shutdown() {
    if (impl_->state == SpatialGeoreferenceState::stopped) {
        return SpatialGeoreferenceResult::shutdown_complete;
    }
    if (impl_->state != SpatialGeoreferenceState::stopping ||
        !impl_->anchors.empty()) {
        return SpatialGeoreferenceResult::drain_pending;
    }
    impl_->events.clear();
    impl_->state = SpatialGeoreferenceState::stopped;
    return SpatialGeoreferenceResult::shutdown_complete;
}

SpatialGeoreferenceSnapshot SpatialGeoreference::snapshot() const {
    return {
        impl_->valid,
        impl_->state,
        impl_->georeference_owner_id,
        impl_->world_owner_id,
        impl_->binding_path,
        impl_->origin_wgs84,
        impl_->origin_ecef_m,
        impl_->local_origin_m,
        impl_->enu_to_ecef,
        impl_->ecef_to_rebased_local,
        impl_->georeference_to_world,
        impl_->georeference_generation,
        impl_->origin_rebase_generation,
        impl_->world_transform_generation,
        impl_->composition_generation,
        impl_->anchors.size(),
        impl_->events.size(),
    };
}

const SpatialGeoreferenceIdentity& spatial_georeference_identity() noexcept {
    static constexpr SpatialGeoreferenceIdentity identity{
        GDSPATIAL_GEOREFERENCE_ID,
        "WGS84_longitude_latitude_ellipsoidal_height",
        "WGS84_Earth_centered_Earth_fixed",
        "X=east,Y=up,Z=-north",
        "meters",
        "column_major",
        "georeference_to_world * ecef_to_rebased_local * "
        "resolved_content_to_ecef",
        true,
        false,
        false,
    };
    return identity;
}

std::string_view spatial_georeference_result_name(
    SpatialGeoreferenceResult result) noexcept {
    switch (result) {
    case SpatialGeoreferenceResult::accepted:
        return "ACCEPTED";
    case SpatialGeoreferenceResult::unchanged:
        return "UNCHANGED";
    case SpatialGeoreferenceResult::registered:
        return "REGISTERED";
    case SpatialGeoreferenceResult::removed:
        return "REMOVED";
    case SpatialGeoreferenceResult::shutdown_started:
        return "SHUTDOWN_STARTED";
    case SpatialGeoreferenceResult::shutdown_complete:
        return "SHUTDOWN_COMPLETE";
    case SpatialGeoreferenceResult::invalid_input:
        return "INVALID_INPUT";
    case SpatialGeoreferenceResult::unconfigured:
        return "UNCONFIGURED";
    case SpatialGeoreferenceResult::not_found:
        return "NOT_FOUND";
    case SpatialGeoreferenceResult::identity_conflict:
        return "IDENTITY_CONFLICT";
    case SpatialGeoreferenceResult::duplicate_transform_application:
        return "DUPLICATE_TRANSFORM_APPLICATION";
    case SpatialGeoreferenceResult::drain_pending:
        return "DRAIN_PENDING";
    case SpatialGeoreferenceResult::stopping:
        return "STOPPING";
    }
    return "INVALID_INPUT";
}

} // namespace gdspatial
