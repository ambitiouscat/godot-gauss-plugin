#pragma once

#include <godot_cpp/classes/compositor_effect.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/classes/render_data.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/node_path.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <atomic>
#include <cstdint>
#include <memory>

namespace gdspatial {
class SpatialGeoreference;
class SpatialViewContext;
} // namespace gdspatial

namespace gdspatial::bootstrap {

class EditionSkeletonProbe final : public godot::RefCounted {
    GDCLASS(EditionSkeletonProbe, godot::RefCounted)

public:
    [[nodiscard]] godot::Dictionary get_contract_snapshot() const;
    [[nodiscard]] bool verify_restart_only_policy();

protected:
    static void _bind_methods();
};

class EditionSkeletonCompositorProbe final : public godot::CompositorEffect {
    GDCLASS(EditionSkeletonCompositorProbe, godot::CompositorEffect)

public:
    EditionSkeletonCompositorProbe();

    void _render_callback(
        int32_t effect_callback_type,
        godot::RenderData* render_data) override;

    [[nodiscard]] std::int64_t get_callback_count() const noexcept;
    [[nodiscard]] bool get_rendering_device_available() const noexcept;
    [[nodiscard]] bool get_render_thread_confirmed() const noexcept;
    [[nodiscard]] bool get_storage_buffer_round_trip() const noexcept;

protected:
    static void _bind_methods();

private:
    std::atomic<std::uint64_t> callback_count_{0};
    std::atomic<bool> rendering_device_available_{false};
    std::atomic<bool> render_thread_confirmed_{false};
    std::atomic<bool> storage_buffer_round_trip_{false};
};

// Script-visible validation shell for the eventual scene bindings. The
// EditionSkeleton prefix and explicit contract keep this type provisional: it
// must not be used as, or renamed in place to, the final public Spatial* API.
class EditionSkeletonSceneBindingProbe final : public godot::Node3D {
    GDCLASS(EditionSkeletonSceneBindingProbe, godot::Node3D)

public:
    EditionSkeletonSceneBindingProbe();
    ~EditionSkeletonSceneBindingProbe() override;

    void _exit_tree() override;

    void set_camera_path(const godot::NodePath& path);
    [[nodiscard]] godot::NodePath get_camera_path() const;
    void set_georeference_path(const godot::NodePath& path);
    [[nodiscard]] godot::NodePath get_georeference_path() const;
    void set_origin_wgs84(const godot::Vector3& origin);
    [[nodiscard]] godot::Vector3 get_origin_wgs84() const;
    void set_workspace_bytes(std::int64_t bytes);
    [[nodiscard]] std::int64_t get_workspace_bytes() const noexcept;

    [[nodiscard]] bool request_bind();
    [[nodiscard]] bool update_binding();
    [[nodiscard]] bool rebase_origin(const godot::Vector3& local_origin_m);
    [[nodiscard]] bool request_unbind();
    [[nodiscard]] godot::Dictionary get_binding_snapshot() const;

protected:
    static void _bind_methods();

private:
    [[nodiscard]] bool has_partial_binding() const noexcept;

    godot::NodePath camera_path_;
    godot::NodePath georeference_path_;
    godot::Vector3 origin_wgs84_;
    std::uint64_t workspace_bytes_ = 256ULL * 1024ULL;
    std::uint64_t rendering_device_owner_id_ = 0;
    std::uint64_t world_owner_id_ = 0;
    std::uint64_t view_owner_id_ = 0;
    std::uint64_t camera_owner_id_ = 0;
    std::uint64_t viewport_owner_id_ = 0;
    std::uint64_t georeference_owner_id_ = 0;
    bool device_registered_ = false;
    bool world_registered_ = false;
    bool view_registered_ = false;
    bool bound_ = false;
    std::unique_ptr<SpatialViewContext> view_context_;
    std::unique_ptr<SpatialGeoreference> georeference_;
};

} // namespace gdspatial::bootstrap
