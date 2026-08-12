#pragma once

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/node_path.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <cstdint>
#include <memory>

namespace gdspatial {
class SpatialGeoreference;
class SpatialViewContext;
} // namespace gdspatial

namespace gdspatial::core {

// Experimental public-API draft; it is intentionally excluded from the
// production target and ClassDB until task 1.4 freezes the product ABI.
// The eventual georeference node binds an internal
// renderer-neutral SpatialGeoreference to the scene through an explicit
// georeference_path. No parent inference or automatic scene binding is
// permitted; every transform change must be initiated by explicit API calls.
class SpatialGeoreference3D final : public godot::Node3D {
    GDCLASS(SpatialGeoreference3D, godot::Node3D)

public:
    SpatialGeoreference3D();
    ~SpatialGeoreference3D() override;

    void _exit_tree() override;

    // Explicit binding path to the internal georeference target. Required
    // before any origin or anchor operations are accepted.
    void set_georeference_path(const godot::NodePath& path);
    [[nodiscard]] godot::NodePath get_georeference_path() const;

    // WGS84 origin configuration. Must be called before anchors or rebases.
    void set_origin_wgs84(const godot::Vector3& origin_degrees_m);
    [[nodiscard]] godot::Vector3 get_origin_wgs84() const;

    // Explicit anchor registration. Anchor positions are authoritative in
    // ECEF and are never mutated by origin rebases.
    [[nodiscard]] bool register_anchor_wgs84(
        std::int64_t anchor_id,
        const godot::Vector3& position_degrees_m);
    [[nodiscard]] bool register_anchor_ecef(
        std::int64_t anchor_id,
        const godot::Vector3& position_m);
    [[nodiscard]] bool remove_anchor(std::int64_t anchor_id);
    [[nodiscard]] godot::Dictionary get_anchor_snapshot(std::int64_t anchor_id) const;

    // Origin rebase. Emits an origin_rebase event and updates the local
    // frame without touching authoritative anchor positions.
    [[nodiscard]] bool rebase_origin(const godot::Vector3& new_local_origin_m);

    // Explicit georeference-to-world transform composition. The composed
    // transform is returned as a dictionary for script consumption.
    [[nodiscard]] godot::Dictionary compose_content_transform(
        const godot::Dictionary& resolved_content) const;

    // Snapshot of the current georeference state for validation and debug.
    [[nodiscard]] godot::Dictionary get_snapshot() const;

    // Explicit shutdown. Drains pending events and transitions to stopped.
    [[nodiscard]] bool begin_shutdown();
    [[nodiscard]] bool finish_shutdown();

protected:
    static void _bind_methods();

private:
    [[nodiscard]] bool resolve_internal_georeference();
    [[nodiscard]] bool is_bound() const noexcept;

    godot::NodePath georeference_path_;
    godot::Vector3 origin_wgs84_;
    std::unique_ptr<SpatialGeoreference> internal_georeference_;
    std::uint64_t georeference_owner_id_ = 0;
    std::uint64_t world_owner_id_ = 0;
    bool configured_ = false;
    bool bound_ = false;
};

} // namespace gdspatial::core
