#pragma once

#include <gdspatial/core/spatial_budget_coordinator.h>
#include <gdspatial/core/spatial_feature_prepare_contract.h>
#include <gdspatial/gaussian/gaussian_renderer_budget.h>

#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/string_name.hpp>

#include <cstdint>
#include <string_view>

namespace gdspatial::api {

struct GDSpatialGaussianResolvedProfile final {
    SpatialBudgetConfig core_budget;
    gaussian::GaussianRendererBudgetConfig renderer_budget;
    SpatialGaussianRuntimeProfile runtime_profile;
    // Internal provenance only. This is intentionally absent from the public
    // v1/v2/v3 snapshot so existing serialized and observable profile data do
    // not change when the optional occlusion capability is unassigned.
    std::string_view implementation_candidate_sha256;
    godot::Dictionary snapshot;
};

class GDSpatialGaussianStreamingProfile final : public godot::Resource {
    GDCLASS(GDSpatialGaussianStreamingProfile, godot::Resource)

public:
    enum ResourceMode : std::int64_t {
        DEVICE_BALANCED = 0,
        MANUAL = 1,
    };

    void set_resource_mode(std::int64_t value);
    [[nodiscard]] std::int64_t get_resource_mode() const noexcept;

    void set_maximum_screen_space_error(double value);
    [[nodiscard]] double get_maximum_screen_space_error() const noexcept;
    void set_preload_ancestors(bool value) noexcept;
    [[nodiscard]] bool get_preload_ancestors() const noexcept;
    void set_preload_siblings(bool value) noexcept;
    [[nodiscard]] bool get_preload_siblings() const noexcept;
    // false opts into the v2 hole-tolerant initial-publication path and is
    // accepted only together with PARENT_COVERED_GROUPS.
    void set_forbid_holes(bool value) noexcept;
    [[nodiscard]] bool get_forbid_holes() const noexcept;

    void set_total_device_budget_bytes(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_total_device_budget_bytes() const noexcept;
    void set_resident_bytes(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_resident_bytes() const noexcept;
    void set_staging_bytes(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_staging_bytes() const noexcept;
    void set_upload_bytes_per_frame(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_upload_bytes_per_frame() const noexcept;
    void set_sort_workspace_bytes_per_view(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t
    get_sort_workspace_bytes_per_view() const noexcept;
    void set_transition_reserve_limit_bytes(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t
    get_transition_reserve_limit_bytes() const noexcept;
    void set_quarantine_bytes(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_quarantine_bytes() const noexcept;
    void set_maximum_page_bytes(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_maximum_page_bytes() const noexcept;
    void set_maximum_active_views(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_maximum_active_views() const noexcept;
    void set_maximum_pending_uploads(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_maximum_pending_uploads() const noexcept;
    void set_decoded_cpu_bytes(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_decoded_cpu_bytes() const noexcept;
    void set_cesium_maximum_cached_bytes(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t
    get_cesium_maximum_cached_bytes() const noexcept;
    void set_maximum_simultaneous_tile_loads(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t
    get_maximum_simultaneous_tile_loads() const noexcept;

    // v2 streaming-profile fields.
    // Every default reproduces the exact v1 behavior; touching any v2 field
    // resolves to the v2 profile identity.
    enum PublicationPolicy : std::int64_t {
        ATOMIC_SELECTED_SET = 0,
        PARENT_COVERED_GROUPS = 1,
        PAGE_READY_FRONTIER = 2,
        HIERARCHICAL_CHUNK_FRONTIER = 3,
    };

    void set_publication_policy(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_publication_policy() const noexcept;
    void set_enable_frustum_culling(bool value) noexcept;
    [[nodiscard]] bool get_enable_frustum_culling() const noexcept;
    void set_culled_screen_space_error(double value) noexcept;
    [[nodiscard]] double get_culled_screen_space_error() const noexcept;
    void set_enforce_culled_screen_space_error(bool value) noexcept;
    [[nodiscard]] bool get_enforce_culled_screen_space_error() const noexcept;
    void set_tile_cache_unload_time_limit_seconds(double value) noexcept;
    [[nodiscard]] double
    get_tile_cache_unload_time_limit_seconds() const noexcept;
    void set_resident_retire_grace_frames(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t
    get_resident_retire_grace_frames() const noexcept;
    void set_internal_render_scale(double value) noexcept;
    [[nodiscard]] double get_internal_render_scale() const noexcept;
    void set_adaptive_render_scale(bool value) noexcept;
    [[nodiscard]] bool get_adaptive_render_scale() const noexcept;
    void set_adaptive_render_scale_floor(double value) noexcept;
    [[nodiscard]] double get_adaptive_render_scale_floor() const noexcept;

    // v3 streaming-profile fields.
    // PAGE_READY_FRONTIER is the only v3 activation switch. Non-default v3
    // fields fail closed while a v1/v2 publication policy is selected.
    void set_interactive_maximum_screen_space_error(double value) noexcept;
    [[nodiscard]] double
    get_interactive_maximum_screen_space_error() const noexcept;
    void set_quality_settle_delay_seconds(double value) noexcept;
    [[nodiscard]] double get_quality_settle_delay_seconds() const noexcept;
    void set_interactive_render_scale(double value) noexcept;
    [[nodiscard]] double get_interactive_render_scale() const noexcept;
    void set_page_upload_slice_bytes(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_page_upload_slice_bytes() const noexcept;
    void set_loading_descendant_limit(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_loading_descendant_limit() const noexcept;
    void set_enable_interactive_enhancement(bool value) noexcept;
    [[nodiscard]] bool get_enable_interactive_enhancement() const noexcept;

    // v4 fields. HIERARCHICAL_CHUNK_FRONTIER is the only activation switch;
    // v1/v2/v3 keep their exact identity and ignore untouched defaults.
    enum HierarchicalTransitionPolicy : std::int64_t {
        ATOMIC_PREFIX_SWAP = 0,
    };

    void set_hierarchical_interactive_error_pixels(double value) noexcept;
    [[nodiscard]] double get_hierarchical_interactive_error_pixels() const noexcept;
    void set_hierarchical_settled_error_pixels(double value) noexcept;
    [[nodiscard]] double get_hierarchical_settled_error_pixels() const noexcept;
    void set_hierarchical_interactive_maximum_lod_index(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_hierarchical_interactive_maximum_lod_index() const noexcept;
    void set_hierarchical_maximum_active_splats_per_view(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_hierarchical_maximum_active_splats_per_view() const noexcept;
    void set_hierarchical_maximum_count_chunks_per_frame(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_hierarchical_maximum_count_chunks_per_frame() const noexcept;
    void set_hierarchical_maximum_upgrade_chunks_per_frame(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_hierarchical_maximum_upgrade_chunks_per_frame() const noexcept;
    void set_hierarchical_maximum_presented_camera_age_frames(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_hierarchical_maximum_presented_camera_age_frames() const noexcept;
    void set_hierarchical_transition_policy(std::int64_t value) noexcept;
    [[nodiscard]] std::int64_t get_hierarchical_transition_policy() const noexcept;

    [[nodiscard]] godot::Dictionary get_resolved_snapshot() const;

    [[nodiscard]] bool resolve(
        godot::RenderingDevice& rendering_device,
        GDSpatialGaussianResolvedProfile& resolved,
        godot::StringName& failure_code,
        godot::String& failure_message);

    [[nodiscard]] static bool resolve_device_balanced_defaults(
        godot::RenderingDevice& rendering_device,
        GDSpatialGaussianResolvedProfile& resolved,
        godot::StringName& failure_code,
        godot::String& failure_message);

protected:
    static void _bind_methods();

private:
    void invalidate_resolution() noexcept;

    static constexpr std::uint64_t default_manual_mib =
        1024ULL * 1024ULL;
    static constexpr std::uint64_t default_manual_gib =
        1024ULL * default_manual_mib;

    std::int64_t resource_mode_ = DEVICE_BALANCED;
    double maximum_screen_space_error_ = 16.0;
    bool preload_ancestors_ = false;
    bool preload_siblings_ = false;
    bool forbid_holes_ = true;

    // Manual values are explicit, editor-visible inputs. They are ignored in
    // DEVICE_BALANCED mode and intentionally mirror the approved high profile
    // except for the corrected full-resident transition ceiling.
    std::uint64_t total_device_budget_bytes_ =
        6ULL * default_manual_gib;
    std::uint64_t resident_bytes_ =
        3ULL * default_manual_gib;
    std::uint64_t staging_bytes_ =
        256ULL * default_manual_mib;
    std::uint64_t upload_bytes_per_frame_ =
        64ULL * default_manual_mib;
    std::uint64_t sort_workspace_bytes_per_view_ =
        512ULL * default_manual_mib;
    std::uint64_t transition_reserve_limit_bytes_ =
        3ULL * default_manual_gib;
    std::uint64_t quarantine_bytes_ =
        512ULL * default_manual_mib;
    std::uint64_t maximum_page_bytes_ =
        256ULL * default_manual_mib;
    std::uint32_t maximum_active_views_ = 2;
    std::uint32_t maximum_pending_uploads_ = 16;
    std::uint64_t decoded_cpu_bytes_ =
        3ULL * default_manual_gib;
    std::uint64_t cesium_maximum_cached_bytes_ =
        default_manual_gib;
    std::uint32_t maximum_simultaneous_tile_loads_ = 16;

    // v2 fields. Defaults reproduce the exact v1 runtime options so an
    // untouched profile still resolves to the v1 identity.
    std::int64_t publication_policy_ = ATOMIC_SELECTED_SET;
    bool enable_frustum_culling_ = false;
    double culled_screen_space_error_ = 64.0;
    bool enforce_culled_screen_space_error_ = false;
    double tile_cache_unload_time_limit_seconds_ = 0.0;
    std::uint32_t resident_retire_grace_frames_ = 0;
    double internal_render_scale_ = 1.0;
    bool adaptive_render_scale_ = false;
    double adaptive_render_scale_floor_ = 0.5;

    // v3 fields. Defaults are inert unless PAGE_READY_FRONTIER is selected.
    double interactive_maximum_screen_space_error_ = 16.0;
    double quality_settle_delay_seconds_ = 0.25;
    double interactive_render_scale_ = 1.0;
    std::uint64_t page_upload_slice_bytes_ =
        4ULL * default_manual_mib;
    std::uint32_t loading_descendant_limit_ = 32;
    bool enable_interactive_enhancement_ = false;

    // v4 fields. Candidate defaults are inert until policy value 3 is
    // selected; modifying them under an older policy fails closed.
    double hierarchical_interactive_error_pixels_ = 16.0;
    double hierarchical_settled_error_pixels_ = 1.0;
    std::uint32_t hierarchical_interactive_maximum_lod_index_ = 1;
    std::uint32_t hierarchical_maximum_active_splats_per_view_ = 4'194'304;
    std::uint32_t hierarchical_maximum_count_chunks_per_frame_ = 4;
    std::uint32_t hierarchical_maximum_upgrade_chunks_per_frame_ = 2;
    std::uint32_t hierarchical_maximum_presented_camera_age_frames_ = 4;
    std::int64_t hierarchical_transition_policy_ = ATOMIC_PREFIX_SWAP;

    godot::Dictionary resolved_snapshot_;
};

} // namespace gdspatial::api
