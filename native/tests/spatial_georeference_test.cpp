#include <gdspatial/core/spatial_georeference.h>

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string_view>

namespace {

class CheckContext final {
public:
    void expect(bool condition, std::string_view label) {
        ++checks_;
        if (!condition) {
            ++failures_;
            std::cerr << "FAIL: " << label << '\n';
        }
    }

    [[nodiscard]] int finish() const {
        if (failures_ != 0) {
            std::cerr << "[gdspatial-georeference] FAIL (" << failures_ << "/"
                      << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-georeference] PASS (" << checks_
                  << " checks; WGS84/ECEF/Godot axes, anchors, three rebases, one composition)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

[[nodiscard]] double distance(
    const gdspatial::SpatialCartesian3d& left,
    const gdspatial::SpatialCartesian3d& right) {
    return std::hypot(
        std::hypot(left.x - right.x, left.y - right.y),
        left.z - right.z);
}

[[nodiscard]] bool near(
    const gdspatial::SpatialCartesian3d& actual,
    const gdspatial::SpatialCartesian3d& expected,
    double tolerance = 1e-6) {
    return distance(actual, expected) <= tolerance;
}

[[nodiscard]] gdspatial::SpatialMatrix4d translated(
    double x,
    double y,
    double z) {
    gdspatial::SpatialMatrix4d result = gdspatial::spatial_identity_matrix4d();
    result[12] = x;
    result[13] = y;
    result[14] = z;
    return result;
}

} // namespace

int main() {
    using namespace gdspatial;

    CheckContext check;
    const SpatialGeoreferenceIdentity& identity = spatial_georeference_identity();
    check.expect(
        identity.id == "gdspatial.core.georeference.internal.v1" &&
            identity.geodetic_frame ==
                "WGS84_longitude_latitude_ellipsoidal_height" &&
            identity.fixed_frame == "WGS84_Earth_centered_Earth_fixed",
        "georeference identity freezes WGS84 geodetic and ECEF frames");
    check.expect(
        identity.godot_axes == "X=east,Y=up,Z=-north" &&
            identity.units == "meters" && identity.matrix_order == "column_major" &&
            identity.explicit_binding_path_required &&
            !identity.parent_inference_allowed &&
            !identity.origin_rebase_mutates_authoritative_anchor,
        "DG-3 Godot axes, units, binding, and anchor invariance are frozen");

    SpatialGeoreference invalid_path(10, 20, "");
    check.expect(!invalid_path.valid(), "empty georeference_path fails closed");
    SpatialGeoreference georeference(10, 20, "../SpatialGeoreference3D");
    check.expect(
        georeference.valid() &&
            georeference.snapshot().state == SpatialGeoreferenceState::unconfigured,
        "explicit binding is valid but performs no implicit configuration");
    check.expect(
        georeference.rebase_origin({1.0, 2.0, 3.0}) ==
                SpatialGeoreferenceResult::unconfigured &&
            georeference.register_anchor_ecef(30, {1.0, 2.0, 3.0}) ==
                SpatialGeoreferenceResult::unconfigured,
        "unconfigured georeference admits no anchors or rebases");

    const SpatialGeodeticPosition ldg_origin{
        116.18418608646236,
        40.232498008481,
        0.0,
    };
    const SpatialCartesian3d ldg_expected_ecef{
        -2151607.3199450253,
        4375691.70101426,
        4097727.9383945013,
    };
    check.expect(
        georeference.configure_wgs84_origin(ldg_origin) ==
                SpatialGeoreferenceResult::accepted &&
            georeference.configure_wgs84_origin(ldg_origin) ==
                SpatialGeoreferenceResult::unchanged,
        "approved LDG WGS84 origin configures exactly once");
    check.expect(
        georeference.configure_wgs84_origin({0.0, 0.0, 0.0}) ==
            SpatialGeoreferenceResult::identity_conflict,
        "configured WGS84 origin cannot silently change identity");
    const SpatialGeoreferenceSnapshot configured = georeference.snapshot();
    check.expect(
        near(configured.origin_ecef_m, ldg_expected_ecef, 1e-6) &&
            configured.georeference_generation == 1 &&
            configured.origin_rebase_generation == 0,
        "LDG ECEF origin matches the approved double-precision golden");
    check.expect(
        std::abs(configured.enu_to_ecef[0] - -0.897380193257386) < 1e-12 &&
            std::abs(configured.enu_to_ecef[5] - -0.5796096171015752) <
                1e-12 &&
            std::abs(configured.enu_to_ecef[10] - 0.6458908068804812) <
                1e-12,
        "ENU-to-ECEF basis matches the approved DG-3 matrix");

    const SpatialCartesian3d enu_point{10.0, 20.0, 30.0};
    const SpatialCartesian3d point_ecef =
        spatial_transform_point(configured.enu_to_ecef, enu_point);
    check.expect(
        near(
            georeference.ecef_to_rebased_local(point_ecef),
            {10.0, 30.0, -20.0},
            1e-6),
        "ENU maps to Godot X=east Y=up Z=-north");
    check.expect(
        near(
            georeference.rebased_local_to_ecef({10.0, 30.0, -20.0}),
            point_ecef,
            1e-6),
        "Godot local converts back to the same ECEF point");

    const std::optional<SpatialGeodeticPosition> round_trip =
        spatial_ecef_to_wgs84(ldg_expected_ecef);
    check.expect(
        round_trip &&
            std::abs(round_trip->longitude_degrees -
                     ldg_origin.longitude_degrees) < 1e-10 &&
            std::abs(round_trip->latitude_degrees - ldg_origin.latitude_degrees) <
                1e-10 &&
            std::abs(round_trip->ellipsoidal_height_m) < 1e-5,
        "ECEF-to-WGS84 round trip preserves the approved origin");
    check.expect(
        !spatial_wgs84_to_ecef({181.0, 0.0, 0.0}) &&
            !spatial_wgs84_to_ecef({0.0, 91.0, 0.0}) &&
            !spatial_ecef_to_wgs84({0.0, 0.0, 0.0}),
        "invalid geodetic ranges and Earth center fail closed");

    check.expect(
        georeference.register_anchor_ecef(30, point_ecef) ==
                SpatialGeoreferenceResult::registered &&
            georeference.register_anchor_ecef(30, point_ecef) ==
                SpatialGeoreferenceResult::unchanged &&
            georeference.register_anchor_ecef(30, ldg_expected_ecef) ==
                SpatialGeoreferenceResult::identity_conflict,
        "anchor IDs bind idempotently to one authoritative ECEF position");
    const SpatialAnchorSnapshot anchor_initial = *georeference.anchor_snapshot(30);
    check.expect(
        near(anchor_initial.authoritative_ecef_m, point_ecef, 1e-9) &&
            near(anchor_initial.rebased_local_m, {10.0, 30.0, -20.0}, 1e-6),
        "anchor snapshot separates authoritative ECEF from visible local state");

    check.expect(
        georeference.set_georeference_to_world(translated(100.0, 200.0, 300.0)) ==
                SpatialGeoreferenceResult::accepted &&
            near(
                georeference.anchor_snapshot(30)->world_position_m,
                {110.0, 230.0, 280.0},
                1e-6),
        "explicit georeference-to-world transform applies once");

    const SpatialCartesian3d rebase_origins[] = {
        {5.0, 6.0, 7.0},
        {-10.0, 20.0, -30.0},
        {125.0, -75.0, 250.0},
    };
    SpatialCartesian3d previous_local = anchor_initial.rebased_local_m;
    SpatialCartesian3d previous_origin{};
    bool rebases_ok = true;
    for (std::uint64_t index = 0; index < 3; ++index) {
        rebases_ok = rebases_ok &&
            georeference.rebase_origin(rebase_origins[index]) ==
                SpatialGeoreferenceResult::accepted;
        const SpatialAnchorSnapshot anchor = *georeference.anchor_snapshot(30);
        const SpatialCartesian3d delta{
            rebase_origins[index].x - previous_origin.x,
            rebase_origins[index].y - previous_origin.y,
            rebase_origins[index].z - previous_origin.z,
        };
        rebases_ok = rebases_ok &&
            near(anchor.authoritative_ecef_m, point_ecef, 1e-9) &&
            near(
                anchor.rebased_local_m,
                {
                    previous_local.x - delta.x,
                    previous_local.y - delta.y,
                    previous_local.z - delta.z,
                },
                1e-6) &&
            anchor.origin_rebase_generation == index + 1;
        previous_local = anchor.rebased_local_m;
        previous_origin = rebase_origins[index];
    }
    check.expect(
        rebases_ok,
        "three origin rebases preserve ECEF anchors and apply negative visible delta");
    const std::vector<SpatialGeoreferenceEvent> rebase_events =
        georeference.consume_events();
    check.expect(
        rebase_events.size() == 3 && rebase_events[0].sequence == 1 &&
            rebase_events[2].origin_rebase_generation == 3 &&
            near(
                rebase_events[0].visible_local_motion_m,
                {-5.0, -6.0, -7.0},
                1e-12) &&
            rebase_events[2].authoritative_anchor_count == 1,
        "origin-rebase events expose ordered generation, delta, and anchor count");

    SpatialResolvedContentTransform resolved;
    resolved.content_to_ecef = configured.enu_to_ecef;
    resolved.content_generation = 7;
    resolved.tile_transform_applications = 1;
    resolved.content_transform_applications = 1;
    resolved.rtc_transform_applications = 1;
    const SpatialComposedWorldTransform composed =
        georeference.compose_resolved_content(resolved);
    const SpatialCartesian3d composed_point =
        spatial_transform_point(composed.content_to_world, enu_point);
    check.expect(
        composed.result == SpatialGeoreferenceResult::accepted &&
            composed.composition_generation == 1 &&
            composed.content_generation == 7 &&
            composed.origin_rebase_generation == 3,
        "resolved content composes against the current generations");
    check.expect(
        composed.trace.tile_transform_applications == 1 &&
            composed.trace.content_transform_applications == 1 &&
            composed.trace.rtc_transform_applications == 1 &&
            composed.trace.georeference_applications == 1 &&
            composed.trace.georeference_to_world_applications == 1 &&
            composed.trace.feature_geospatial_transform_complete,
        "feature receives one geospatially complete transform trace");
    check.expect(
        near(composed_point, georeference.anchor_snapshot(30)->world_position_m, 1e-6),
        "composed content and authoritative anchor resolve to one world position");

    resolved.tile_transform_applications = 2;
    check.expect(
        georeference.compose_resolved_content(resolved).result ==
            SpatialGeoreferenceResult::duplicate_transform_application,
        "second tile transform application is rejected");
    resolved.tile_transform_applications = 1;
    resolved.georeference_applications = 1;
    check.expect(
        georeference.compose_resolved_content(resolved).result ==
            SpatialGeoreferenceResult::duplicate_transform_application,
        "pre-applied georeference cannot be applied a second time");
    resolved.georeference_applications = 0;
    resolved.content_to_ecef[0] = std::numeric_limits<double>::quiet_NaN();
    check.expect(
        georeference.compose_resolved_content(resolved).result ==
            SpatialGeoreferenceResult::invalid_input,
        "non-finite resolved transform fails closed");

    check.expect(
        georeference.begin_shutdown() ==
                SpatialGeoreferenceResult::shutdown_started &&
            georeference.finish_shutdown() ==
                SpatialGeoreferenceResult::drain_pending,
        "live authoritative anchors block georeference shutdown");
    check.expect(
        georeference.remove_anchor(30) == SpatialGeoreferenceResult::removed &&
            georeference.finish_shutdown() ==
                SpatialGeoreferenceResult::shutdown_complete &&
            georeference.snapshot().anchors == 0,
        "anchor-first reverse teardown reaches exact zero");

    return check.finish();
}
