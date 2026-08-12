#pragma once

#include <gdspatial/core/gdspatial_public_api.h>

#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/node_path.hpp>

#include <cstdint>
#include <memory>

namespace gdspatial {
class SpatialViewContext;
}

namespace gdspatial::api {

class GDSpatialView3D final : public godot::Node {
    GDCLASS(GDSpatialView3D, godot::Node)

public:
    GDSpatialView3D();
    ~GDSpatialView3D() override;

    void _process(double delta) override;
    void _exit_tree() override;

    void set_camera_path(const godot::NodePath& path);
    [[nodiscard]] godot::NodePath get_camera_path() const;
    [[nodiscard]] bool is_registered() const noexcept;
    [[nodiscard]] bool has_valid_input() const noexcept;
    [[nodiscard]] std::int64_t get_generation() const noexcept;

    [[nodiscard]] bool register_view();
    [[nodiscard]] bool unregister_view();
    [[nodiscard]] godot::Dictionary get_view_snapshot() const;
    [[nodiscard]] godot::Dictionary get_last_error() const;

protected:
    static void _bind_methods();

private:
    [[nodiscard]] bool update_view_input(bool emit_change);
    void report_error(
        GDSpatialErrorCategory category,
        const char* code,
        const char* message,
        bool retryable);
    void force_unregister();

    godot::NodePath camera_path_;
    bool registered_ = false;
    bool valid_input_ = false;
    std::uint64_t view_owner_id_ = 0;
    std::uint64_t camera_owner_id_ = 0;
    std::uint64_t viewport_owner_id_ = 0;
    GDSpatialSceneLease scene_lease_;
    std::unique_ptr<SpatialViewContext> view_context_;
    GDSpatialPublicError last_error_;
};

} // namespace gdspatial::api
