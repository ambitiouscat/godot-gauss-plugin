#pragma once

#include <gdspatial/core/gdspatial_public_api.h>
#if GDSPATIAL_WITH_GAUSSIAN
#include <gdspatial/gaussian/gdspatial_gaussian_occlusion_profile.h>
#include <gdspatial/gaussian/gdspatial_gaussian_streaming_profile.h>
#endif

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/node_path.hpp>
#include <godot_cpp/variant/string.hpp>

#include <cstdint>
#include <memory>
#include <unordered_set>

namespace gdspatial {
class SpatialTilesetInstance;
#if GDSPATIAL_WITH_GAUSSIAN
namespace gaussian {
class GaussianOcclusionProxyPool;
class GaussianOcclusionRuntimeBridge;
}
#endif
}

namespace gdspatial::api {

class GDSpatialGeoreference3D;

class GDSpatialTileset3D final : public godot::Node3D {
    GDCLASS(GDSpatialTileset3D, godot::Node3D)

public:
    enum StreamingState : std::int64_t {
        UNLOADED = 0,
        LOADING_ROOT = 1,
        STREAMING = 2,
        STOPPING = 3,
        FAILED = 4,
    };

    GDSpatialTileset3D();
    ~GDSpatialTileset3D() override;

    void _process(double delta) override;
    void _exit_tree() override;

    void set_source_uri(const godot::String& value);
    [[nodiscard]] godot::String get_source_uri() const;
    void set_georeference_path(const godot::NodePath& value);
    [[nodiscard]] godot::NodePath get_georeference_path() const;
#if GDSPATIAL_WITH_GAUSSIAN
    void set_gaussian_streaming_profile(
        const godot::Ref<GDSpatialGaussianStreamingProfile>& value);
    [[nodiscard]] godot::Ref<GDSpatialGaussianStreamingProfile>
    get_gaussian_streaming_profile() const;
    void set_gaussian_occlusion_profile(
        const godot::Ref<GDSpatialGaussianOcclusionProfile>& value);
    [[nodiscard]] godot::Ref<GDSpatialGaussianOcclusionProfile>
    get_gaussian_occlusion_profile() const;
#endif

    [[nodiscard]] std::int64_t get_streaming_state() const noexcept;
    [[nodiscard]] std::int64_t get_generation() const noexcept;
    [[nodiscard]] bool is_root_ready() const noexcept;
    [[nodiscard]] bool is_first_content_ready() const noexcept;
    [[nodiscard]] bool is_streaming_paused() const noexcept;

    [[nodiscard]] bool request_load();
    [[nodiscard]] bool pause_streaming();
    [[nodiscard]] bool resume_streaming();
    [[nodiscard]] bool unload();
    [[nodiscard]] godot::Dictionary get_streaming_stats() const;
    [[nodiscard]] godot::Dictionary get_last_error() const;

protected:
    static void _bind_methods();

private:
    friend class GDSpatialGeoreference3D;

    [[nodiscard]] GDSpatialGeoreference3D*
    resolve_georeference() const;
    [[nodiscard]] GDSpatialGeoreference3D*
    active_georeference() const;
    [[nodiscard]] bool prepare_internal_tileset(
        GDSpatialGeoreference3D& georeference);
    void pump_streaming();
    void sync_lifecycle_events();
    void emit_stats_if_changed();
    void set_state(std::int64_t state);
    void report_error(
        GDSpatialErrorCategory category,
        const char* code,
        const char* message,
        bool retryable);
    void drain_internal(
        bool emit_unloaded_signal,
        bool preserve_public_state = false);
    void force_shutdown_from_georeference();
    [[nodiscard]] bool configuration_mutable(
        const char* code,
        const char* message);

    godot::String source_uri_;
    godot::NodePath georeference_path_;
#if GDSPATIAL_WITH_GAUSSIAN
    godot::Ref<GDSpatialGaussianStreamingProfile>
        gaussian_streaming_profile_;
    GDSpatialGaussianResolvedProfile resolved_gaussian_profile_;
    bool resolved_gaussian_profile_valid_ = false;
    godot::Ref<GDSpatialGaussianOcclusionProfile>
        gaussian_occlusion_profile_;
    GDSpatialGaussianResolvedOcclusionProfile
        resolved_gaussian_occlusion_profile_;
    bool resolved_gaussian_occlusion_profile_valid_ = false;
    bool gaussian_occlusion_profile_runtime_use_active_ = false;
    std::shared_ptr<gaussian::GaussianOcclusionProxyPool>
        gaussian_occlusion_proxy_pool_;
    std::shared_ptr<gaussian::GaussianOcclusionRuntimeBridge>
        gaussian_occlusion_runtime_bridge_;
    // The public generation advances when unload begins, while the render
    // registry entry must keep the generation that was accepted at load.
    std::uint32_t gaussian_occlusion_render_owner_generation_ = 0;
#endif
    std::int64_t streaming_state_ = UNLOADED;
    std::uint64_t generation_ = 0;
    bool root_ready_ = false;
    bool first_content_ready_ = false;
    bool first_content_failure_active_ = false;
    godot::StringName first_content_failure_code_;
    std::uint64_t reported_replacement_budget_denials_ = 0;
    bool streaming_paused_ = false;
    std::uint64_t active_georeference_node_id_ = 0;
    std::uint64_t composite_owner_id_ = 0;
    GDSpatialSceneLease scene_lease_;
    std::unique_ptr<SpatialTilesetInstance> tileset_;
    godot::Dictionary last_emitted_stats_;
    std::unordered_set<std::uint64_t> quiescent_view_ids_;
    GDSpatialPublicError last_error_;
};

} // namespace gdspatial::api
