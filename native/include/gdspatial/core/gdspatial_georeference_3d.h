#pragma once

#include <gdspatial/core/gdspatial_public_api.h>

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>

#include <cstdint>
#include <memory>
#include <unordered_set>

namespace gdspatial {
class SpatialGeoreference;
}

namespace gdspatial::api {

class GDSpatialAnchor3D;
class GDSpatialTileset3D;

class GDSpatialGeoreference3D final : public godot::Node3D {
    GDCLASS(GDSpatialGeoreference3D, godot::Node3D)

public:
    GDSpatialGeoreference3D();
    ~GDSpatialGeoreference3D() override;

    void _process(double delta) override;
    void _exit_tree() override;

    void set_origin_longitude_degrees(double value);
    [[nodiscard]] double get_origin_longitude_degrees() const noexcept;
    void set_origin_latitude_degrees(double value);
    [[nodiscard]] double get_origin_latitude_degrees() const noexcept;
    void set_origin_ellipsoidal_height_m(double value);
    [[nodiscard]] double get_origin_ellipsoidal_height_m() const noexcept;

    [[nodiscard]] bool is_configured() const noexcept;
    [[nodiscard]] std::int64_t get_georeference_generation() const noexcept;
    [[nodiscard]] std::int64_t get_origin_rebase_generation() const noexcept;
    [[nodiscard]] std::int64_t get_world_transform_generation() const noexcept;

    [[nodiscard]] bool apply_origin();
    [[nodiscard]] bool rebase_origin(
        double east_m,
        double up_m,
        double south_m);
    [[nodiscard]] godot::Dictionary get_origin_snapshot() const;
    [[nodiscard]] godot::Dictionary get_last_error() const;

protected:
    static void _bind_methods();

private:
    friend class GDSpatialAnchor3D;
    friend class GDSpatialTileset3D;

    [[nodiscard]] SpatialGeoreference* internal_georeference() noexcept;
    [[nodiscard]] const SpatialGeoreference*
    internal_georeference() const noexcept;
    [[nodiscard]] std::uint64_t configured_world_owner_id() const noexcept;
    void note_anchor_registered(std::uint64_t anchor_node_id);
    void note_anchor_unregistered(std::uint64_t anchor_node_id);
    void note_tileset_registered(std::uint64_t tileset_node_id);
    void note_tileset_unregistered(std::uint64_t tileset_node_id);
    void report_error(
        GDSpatialErrorCategory category,
        const char* code,
        const char* message,
        bool retryable);
    void shutdown_dependents_and_owner();
    void update_world_transform();

    double origin_longitude_degrees_ = 0.0;
    double origin_latitude_degrees_ = 0.0;
    double origin_ellipsoidal_height_m_ = 0.0;
    bool configured_ = false;
    std::uint64_t world_owner_id_ = 0;
    godot::Transform3D observed_global_transform_;
    std::unique_ptr<SpatialGeoreference> georeference_;
    std::unordered_set<std::uint64_t> anchor_nodes_;
    std::unordered_set<std::uint64_t> tileset_nodes_;
    GDSpatialPublicError last_error_;
};

} // namespace gdspatial::api
