#pragma once

#include <gdspatial/core/gdspatial_public_api.h>

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/node_path.hpp>

#include <cstdint>

namespace gdspatial::api {

class GDSpatialGeoreference3D;

class GDSpatialAnchor3D final : public godot::Node3D {
    GDCLASS(GDSpatialAnchor3D, godot::Node3D)

public:
    enum CoordinateSpace : std::int64_t {
        WGS84 = 0,
        ECEF = 1,
    };

    GDSpatialAnchor3D();
    ~GDSpatialAnchor3D() override;

    void _process(double delta) override;
    void _exit_tree() override;

    void set_georeference_path(const godot::NodePath& path);
    [[nodiscard]] godot::NodePath get_georeference_path() const;
    void set_coordinate_space(std::int64_t value);
    [[nodiscard]] std::int64_t get_coordinate_space() const noexcept;
    void set_longitude_degrees(double value);
    [[nodiscard]] double get_longitude_degrees() const noexcept;
    void set_latitude_degrees(double value);
    [[nodiscard]] double get_latitude_degrees() const noexcept;
    void set_ellipsoidal_height_m(double value);
    [[nodiscard]] double get_ellipsoidal_height_m() const noexcept;
    void set_ecef_x_m(double value);
    [[nodiscard]] double get_ecef_x_m() const noexcept;
    void set_ecef_y_m(double value);
    [[nodiscard]] double get_ecef_y_m() const noexcept;
    void set_ecef_z_m(double value);
    [[nodiscard]] double get_ecef_z_m() const noexcept;
    [[nodiscard]] bool is_registered() const noexcept;

    [[nodiscard]] bool register_anchor();
    [[nodiscard]] bool unregister_anchor();
    [[nodiscard]] godot::Dictionary get_anchor_snapshot() const;
    [[nodiscard]] godot::Dictionary get_last_error() const;

protected:
    static void _bind_methods();

private:
    friend class GDSpatialGeoreference3D;

    [[nodiscard]] GDSpatialGeoreference3D*
    resolve_georeference() const;
    [[nodiscard]] GDSpatialGeoreference3D*
    registered_georeference() const;
    void sync_anchor(bool emit_update);
    void report_error(
        GDSpatialErrorCategory category,
        const char* code,
        const char* message,
        bool retryable);
    [[nodiscard]] bool configuration_mutable(
        const char* code,
        const char* message);

    godot::NodePath georeference_path_;
    std::int64_t coordinate_space_ = WGS84;
    double longitude_degrees_ = 0.0;
    double latitude_degrees_ = 0.0;
    double ellipsoidal_height_m_ = 0.0;
    double ecef_x_m_ = 0.0;
    double ecef_y_m_ = 0.0;
    double ecef_z_m_ = 0.0;
    bool registered_ = false;
    std::uint64_t registered_georeference_node_id_ = 0;
    std::uint64_t observed_origin_rebase_generation_ = 0;
    std::uint64_t observed_world_transform_generation_ = 0;
    GDSpatialPublicError last_error_;
};

} // namespace gdspatial::api
