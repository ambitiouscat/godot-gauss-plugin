#pragma once

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/node_path.hpp>

#include <cstdint>
#include <memory>

namespace gdspatial {
class SpatialViewContext;
} // namespace gdspatial

namespace gdspatial::core {

// Experimental public-API draft; it is intentionally excluded from the
// production target and ClassDB until task 1.4 freezes the product ABI.
// The eventual view-context node is one per explicitly registered view and
// owns camera/viewport identity, transform, resolution, and workspace budget.
class SpatialViewContext3D final : public godot::Node3D {
    GDCLASS(SpatialViewContext3D, godot::Node3D)

public:
    SpatialViewContext3D();
    ~SpatialViewContext3D() override;

    void _exit_tree() override;

    // View identity
    void set_view_id(std::int64_t id);
    [[nodiscard]] std::int64_t get_view_id() const noexcept;

    // Camera binding
    void set_camera_path(const godot::NodePath& path);
    [[nodiscard]] godot::NodePath get_camera_path() const;

    // Resolution
    void set_resolution(const godot::Vector2& resolution);
    [[nodiscard]] godot::Vector2 get_resolution() const;

    // Budget
    void set_workspace_bytes(std::int64_t bytes);
    [[nodiscard]] std::int64_t get_workspace_bytes() const noexcept;

    // Transform and state
    [[nodiscard]] godot::Dictionary get_snapshot() const;
    [[nodiscard]] bool is_valid() const noexcept;
    [[nodiscard]] bool has_camera() const noexcept;

protected:
    static void _bind_methods();

private:
    std::int64_t view_id_ = 0;
    godot::NodePath camera_path_;
    godot::Vector2 resolution_{1920.0, 1080.0};
    std::int64_t workspace_bytes_ = 64ULL * 1024ULL * 1024ULL; // 64 MiB
    std::unique_ptr<SpatialViewContext> internal_view_;
};

} // namespace gdspatial::core
