#include <gdspatial/core/spatial_georeference.h>

#include <CesiumGeospatial/Cartographic.h>
#include <CesiumGeospatial/Ellipsoid.h>
#include <CesiumGeospatial/LocalHorizontalCoordinateSystem.h>
#include <CesiumUtility/Math.h>

#include <glm/vec3.hpp>

#include <cmath>
#include <cstdlib>
#include <iostream>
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
            std::cerr << "[gdspatial-georeference-oracle] FAIL (" << failures_
                      << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-georeference-oracle] PASS (" << checks_
                  << " checks; seven non-collinear points against pinned CesiumGeospatial)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

[[nodiscard]] double distance(
    const gdspatial::SpatialCartesian3d& left,
    const glm::dvec3& right) {
    return std::hypot(
        std::hypot(left.x - right.x, left.y - right.y),
        left.z - right.z);
}

} // namespace

int main() {
    using namespace gdspatial;
    using CesiumGeospatial::Cartographic;
    using CesiumGeospatial::Ellipsoid;
    using CesiumGeospatial::LocalHorizontalCoordinateSystem;

    CheckContext check;
    const SpatialGeodeticPosition origin{
        116.18418608646236,
        40.232498008481,
        0.0,
    };
    SpatialGeoreference georeference(10, 20, "../SpatialGeoreference3D");
    check.expect(
        georeference.configure_wgs84_origin(origin) ==
            SpatialGeoreferenceResult::accepted,
        "Core georeference configures the approved LDG origin");

    const Cartographic cesium_origin = Cartographic::fromDegrees(
        origin.longitude_degrees,
        origin.latitude_degrees,
        origin.ellipsoidal_height_m);
    const glm::dvec3 cesium_ecef =
        Ellipsoid::WGS84.cartographicToCartesian(cesium_origin);
    check.expect(
        distance(georeference.snapshot().origin_ecef_m, cesium_ecef) <= 0.01,
        "Core WGS84 origin matches pinned CesiumGeospatial within one centimeter");

    const LocalHorizontalCoordinateSystem cesium_enu(cesium_origin);
    const SpatialCartesian3d enu_points[] = {
        {0.0, 0.0, 0.0},
        {10.0, 0.0, 0.0},
        {0.0, 20.0, 0.0},
        {0.0, 0.0, 30.0},
        {100.0, -50.0, 25.0},
        {-250.0, 75.0, 400.0},
        {1234.0, 567.0, -890.0},
    };
    bool ecef_points_match = true;
    bool geodetic_round_trips_match = true;
    for (const SpatialCartesian3d& enu : enu_points) {
        const SpatialCartesian3d core_ecef = spatial_transform_point(
            georeference.snapshot().enu_to_ecef,
            enu);
        const glm::dvec3 cesium_point =
            cesium_enu.localPositionToEcef({enu.x, enu.y, enu.z});
        ecef_points_match =
            ecef_points_match && distance(core_ecef, cesium_point) <= 0.01;

        const std::optional<SpatialGeodeticPosition> core_geodetic =
            spatial_ecef_to_wgs84(core_ecef);
        if (!core_geodetic) {
            geodetic_round_trips_match = false;
            continue;
        }
        const glm::dvec3 core_round_trip =
            Ellipsoid::WGS84.cartographicToCartesian(Cartographic::fromDegrees(
                core_geodetic->longitude_degrees,
                core_geodetic->latitude_degrees,
                core_geodetic->ellipsoidal_height_m));
        geodetic_round_trips_match = geodetic_round_trips_match &&
            glm::distance(core_round_trip, cesium_point) <= 0.02;
    }
    check.expect(
        ecef_points_match,
        "center and six non-collinear ENU points match Cesium ECEF within 0.01 m");
    check.expect(
        geodetic_round_trips_match,
        "Core ECEF-to-geodetic round trips match Cesium within 0.02 m");

    const LocalHorizontalCoordinateSystem cesium_godot(
        cesium_origin,
        CesiumGeospatial::LocalDirection::East,
        CesiumGeospatial::LocalDirection::Up,
        CesiumGeospatial::LocalDirection::South);
    bool godot_axes_match = true;
    for (const SpatialCartesian3d& enu : enu_points) {
        const SpatialCartesian3d core_ecef =
            georeference.rebased_local_to_ecef({enu.x, enu.z, -enu.y});
        const glm::dvec3 cesium_point =
            cesium_godot.localPositionToEcef({enu.x, enu.z, -enu.y});
        godot_axes_match =
            godot_axes_match && distance(core_ecef, cesium_point) <= 0.01;
    }
    check.expect(
        godot_axes_match,
        "Godot East-Up-South local frame matches Cesium local-horizontal oracle");

    check.expect(
        georeference.begin_shutdown() ==
                SpatialGeoreferenceResult::shutdown_started &&
            georeference.finish_shutdown() ==
                SpatialGeoreferenceResult::shutdown_complete,
        "oracle fixture drains without anchors");
    return check.finish();
}
