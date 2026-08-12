#include <gdspatial/gaussian/gdspatial_gaussian_streaming_profile.h>

#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/array.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string_view>

namespace gdspatial::api {
namespace {

constexpr std::string_view profile_id =
    "gdspatial.gaussian.streaming_profile.v1";
constexpr std::string_view profile_id_v2 =
    "gdspatial.gaussian.streaming_profile.v2";
constexpr std::string_view profile_id_v3 =
    "gdspatial.gaussian.streaming_profile.v3";
constexpr std::string_view profile_id_v4 =
    "gdspatial.gaussian.streaming_profile.v4";
constexpr std::string_view approved_v3_candidate_sha256 =
    "e6871ec6f0df986020aa560c1b899c8bdc41dc16edfc65e0438acb63da26326d";
constexpr std::string_view approved_v4_candidate_sha256 =
    "18efe479fad2c2586de43bd74396a7d6e7cd9a37dbf66526e13832e8b29f8197";
constexpr double default_interactive_maximum_screen_space_error = 16.0;
constexpr double default_quality_settle_delay_seconds = 0.25;
constexpr double default_interactive_render_scale = 1.0;
constexpr std::uint64_t default_page_upload_slice_bytes =
    4ULL * 1024ULL * 1024ULL;
constexpr std::uint32_t default_loading_descendant_limit = 32;
constexpr bool default_enable_interactive_enhancement = false;
constexpr double default_hierarchical_interactive_error_pixels = 16.0;
constexpr double default_hierarchical_settled_error_pixels = 1.0;
constexpr std::uint32_t default_hierarchical_interactive_maximum_lod_index = 1;
constexpr std::uint32_t default_hierarchical_maximum_active_splats_per_view =
    4'194'304;
constexpr std::uint32_t default_hierarchical_maximum_count_chunks_per_frame = 4;
constexpr std::uint32_t default_hierarchical_maximum_upgrade_chunks_per_frame = 2;
constexpr std::uint32_t
    default_hierarchical_maximum_presented_camera_age_frames = 4;
constexpr std::int64_t default_hierarchical_transition_policy =
    GDSpatialGaussianStreamingProfile::ATOMIC_PREFIX_SWAP;
constexpr std::string_view
select_profile_identity(
    std::int64_t publication_policy,
    bool forbid_holes,
    bool enable_frustum_culling,
    double culled_screen_space_error,
    bool enforce_culled_screen_space_error,
    double tile_cache_unload_time_limit_seconds,
    std::uint32_t resident_retire_grace_frames,
    double internal_render_scale,
    bool adaptive_render_scale,
    double adaptive_render_scale_floor) noexcept {
    if (publication_policy ==
        GDSpatialGaussianStreamingProfile::HIERARCHICAL_CHUNK_FRONTIER) {
        return profile_id_v4;
    }
    if (publication_policy ==
        GDSpatialGaussianStreamingProfile::PAGE_READY_FRONTIER) {
        return profile_id_v3;
    }
    // A profile whose v2 fields all hold their defaults resolves to the v1
    // identity and the exact v1 runtime options.
    const bool v2_engaged =
        !forbid_holes || publication_policy !=
            GDSpatialGaussianStreamingProfile::ATOMIC_SELECTED_SET ||
        enable_frustum_culling ||
        culled_screen_space_error != 64.0 ||
        enforce_culled_screen_space_error ||
        tile_cache_unload_time_limit_seconds != 0.0 ||
        resident_retire_grace_frames != 0 ||
        internal_render_scale != 1.0 ||
        adaptive_render_scale ||
        adaptive_render_scale_floor != 0.5;
    return v2_engaged ? profile_id_v2 : profile_id;
}

[[nodiscard]] bool has_non_default_v4_fields(
    const GDSpatialGaussianStreamingProfile& profile) noexcept {
    return profile.get_hierarchical_interactive_error_pixels() !=
            default_hierarchical_interactive_error_pixels ||
        profile.get_hierarchical_settled_error_pixels() !=
            default_hierarchical_settled_error_pixels ||
        static_cast<std::uint32_t>(
            profile.get_hierarchical_interactive_maximum_lod_index()) !=
            default_hierarchical_interactive_maximum_lod_index ||
        static_cast<std::uint32_t>(
            profile.get_hierarchical_maximum_active_splats_per_view()) !=
            default_hierarchical_maximum_active_splats_per_view ||
        static_cast<std::uint32_t>(
            profile.get_hierarchical_maximum_count_chunks_per_frame()) !=
            default_hierarchical_maximum_count_chunks_per_frame ||
        static_cast<std::uint32_t>(
            profile.get_hierarchical_maximum_upgrade_chunks_per_frame()) !=
            default_hierarchical_maximum_upgrade_chunks_per_frame ||
        static_cast<std::uint32_t>(
            profile.get_hierarchical_maximum_presented_camera_age_frames()) !=
            default_hierarchical_maximum_presented_camera_age_frames ||
        profile.get_hierarchical_transition_policy() !=
            default_hierarchical_transition_policy;
}

[[nodiscard]] bool has_non_default_v3_fields(
    const GDSpatialGaussianStreamingProfile& profile) noexcept {
    return profile.get_interactive_maximum_screen_space_error() !=
            default_interactive_maximum_screen_space_error ||
        profile.get_quality_settle_delay_seconds() !=
            default_quality_settle_delay_seconds ||
        profile.get_interactive_render_scale() !=
            default_interactive_render_scale ||
        static_cast<std::uint64_t>(profile.get_page_upload_slice_bytes()) !=
            default_page_upload_slice_bytes ||
        static_cast<std::uint32_t>(profile.get_loading_descendant_limit()) !=
            default_loading_descendant_limit ||
        profile.get_enable_interactive_enhancement() !=
            default_enable_interactive_enhancement;
}
constexpr std::uint64_t kibibyte = 1024ULL;
constexpr std::uint64_t mebibyte = 1024ULL * kibibyte;
constexpr std::uint64_t gibibyte = 1024ULL * mebibyte;
constexpr std::uint64_t allocation_alignment_bytes = 256ULL;
constexpr std::uint64_t minimum_page_class_bytes = 256ULL * kibibyte;
constexpr std::uint64_t renderer_maximum_workspace_bytes = 2ULL * gibibyte;
constexpr std::uint64_t renderer_maximum_page_bytes = 256ULL * mebibyte;
constexpr std::uint32_t balanced_active_views = 2;
constexpr std::uint32_t balanced_maximum_pending_uploads = 32;
constexpr std::uint32_t fragmentation_ratio_scaled = 500'000;
constexpr std::uint64_t overlap_pair_accounting_bytes = 64ULL;
constexpr std::uint64_t engine_reserve_denominator = 4ULL;
constexpr std::uint64_t plugin_budget_numerator = 3ULL;
constexpr std::uint64_t plugin_budget_denominator = 4ULL;
constexpr std::uint64_t resident_budget_denominator = 2ULL;
constexpr std::uint64_t staging_budget_denominator = 24ULL;
constexpr std::uint64_t upload_per_frame_denominator = 4ULL;
constexpr std::uint64_t workspace_per_view_denominator = 12ULL;
constexpr std::uint64_t quarantine_budget_denominator = 12ULL;
constexpr std::uint64_t maximum_page_resident_denominator = 8ULL;
constexpr std::uint64_t incremental_workspace_denominator = 32ULL;

[[nodiscard]] std::uint64_t positive_u64(std::int64_t value) noexcept {
    return value > 0 ? static_cast<std::uint64_t>(value) : 0;
}

[[nodiscard]] std::uint32_t positive_u32(std::int64_t value) noexcept {
    return value > 0 &&
            static_cast<std::uint64_t>(value) <=
                std::numeric_limits<std::uint32_t>::max()
        ? static_cast<std::uint32_t>(value)
        : 0;
}

[[nodiscard]] std::int64_t godot_int(std::uint64_t value) noexcept {
    return value <=
            static_cast<std::uint64_t>(
                std::numeric_limits<std::int64_t>::max())
        ? static_cast<std::int64_t>(value)
        : std::numeric_limits<std::int64_t>::max();
}

[[nodiscard]] std::uint64_t align_down(
    std::uint64_t value,
    std::uint64_t alignment) noexcept {
    return alignment == 0 ? 0 : value - value % alignment;
}

[[nodiscard]] bool is_power_of_two(std::uint64_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

[[nodiscard]] std::uint64_t floor_power_of_two(
    std::uint64_t value) noexcept {
    if (value == 0) {
        return 0;
    }
    std::uint64_t result = 1;
    while (result <= value / 2) {
        result *= 2;
    }
    return result;
}

void set_failure(
    GDSpatialGaussianStreamingProfile& profile,
    godot::StringName& code,
    godot::String& message,
    const char* stable_code,
    const char* stable_message,
    godot::Dictionary details = {}) {
    code = godot::StringName(stable_code);
    message = godot::String(stable_message);
    const std::string_view requested_identity =
        profile.get_publication_policy() ==
                GDSpatialGaussianStreamingProfile::HIERARCHICAL_CHUNK_FRONTIER
        ? profile_id_v4
        : profile.get_publication_policy() ==
                  GDSpatialGaussianStreamingProfile::PAGE_READY_FRONTIER
            ? profile_id_v3
            : profile_id;
    details["profile_identity"] = godot::String::utf8(
        requested_identity.data(),
        requested_identity.size());
    details["resolved"] = false;
    details["fallback_or_failure_reason"] = code;
    profile.set_meta(
        godot::StringName("_gdspatial_last_profile_failure"),
        details);
}

[[nodiscard]] godot::Dictionary device_limits(
    godot::RenderingDevice& device) {
    godot::Dictionary result;
    result["maximum_storage_buffers_per_uniform_set"] =
        godot_int(device.limit_get(
            godot::RenderingDevice::
                LIMIT_MAX_STORAGE_BUFFERS_PER_UNIFORM_SET));
    result["maximum_storage_buffers_per_shader_stage"] =
        godot_int(device.limit_get(
            godot::RenderingDevice::
                LIMIT_MAX_STORAGE_BUFFERS_PER_SHADER_STAGE));
    result["maximum_uniform_buffer_bytes"] =
        godot_int(device.limit_get(
            godot::RenderingDevice::LIMIT_MAX_UNIFORM_BUFFER_SIZE));
    result["maximum_compute_shared_memory_bytes"] =
        godot_int(device.limit_get(
            godot::RenderingDevice::
                LIMIT_MAX_COMPUTE_SHARED_MEMORY_SIZE));
    result["maximum_compute_workgroup_invocations"] =
        godot_int(device.limit_get(
            godot::RenderingDevice::
                LIMIT_MAX_COMPUTE_WORKGROUP_INVOCATIONS));
    result["maximum_viewport_width"] =
        godot_int(device.limit_get(
            godot::RenderingDevice::
                LIMIT_MAX_VIEWPORT_DIMENSIONS_X));
    result["maximum_viewport_height"] =
        godot_int(device.limit_get(
            godot::RenderingDevice::
                LIMIT_MAX_VIEWPORT_DIMENSIONS_Y));
    result["storage_buffer_range_source"] =
        "Godot 4.7 does not expose maxStorageBufferRange; the renderer "
        "applies its documented portable scratch-buffer floor independently";
    return result;
}

[[nodiscard]] bool populate_page_classes(
    std::uint64_t maximum_page_bytes,
    gaussian::GaussianRendererBudgetConfig& renderer) noexcept {
    if (!is_power_of_two(maximum_page_bytes) ||
        maximum_page_bytes < minimum_page_class_bytes ||
        maximum_page_bytes > renderer_maximum_page_bytes) {
        return false;
    }
    std::uint64_t first = maximum_page_bytes;
    std::uint32_t count = 1;
    while (first > minimum_page_class_bytes &&
           count <
               gaussian::gaussian_renderer_budget_page_class_capacity) {
        first /= 2;
        ++count;
    }
    renderer.page_size_class_count = count;
    for (std::uint32_t index = 0; index < count; ++index) {
        renderer.page_size_classes_bytes[index] =
            first << index;
    }
    return renderer.page_size_classes_bytes[count - 1] ==
        maximum_page_bytes;
}

[[nodiscard]] bool validate_relationships(
    const gaussian::GaussianRendererBudgetConfig& renderer,
    const SpatialBudgetConfig& core) noexcept {
    if (gaussian::validate_gaussian_renderer_budget(renderer) !=
            gaussian::GaussianRendererBudgetResult::accepted ||
        core.device_gpu_bytes != renderer.resident_bytes ||
        core.device_staging_bytes != renderer.staging_bytes ||
        core.world_transition_bytes !=
            renderer.transition_reserve_limit_bytes ||
        core.view_workspace_bytes !=
            renderer.sort_workspace_bytes_per_view ||
        core.world_decoded_bytes == 0 ||
        core.cesium_maximum_cached_bytes == 0 ||
        core.maximum_simultaneous_tile_loads == 0) {
        return false;
    }
    return true;
}

void populate_runtime_profile(
    const gaussian::GaussianRendererBudgetConfig& renderer,
    double maximum_screen_space_error,
    bool preload_ancestors,
    bool preload_siblings,
    const GDSpatialGaussianStreamingProfile& profile,
    SpatialGaussianRuntimeProfile& runtime) {
    runtime.enabled = true;
    runtime.profile_identity = std::string(select_profile_identity(
        profile.get_publication_policy(),
        profile.get_forbid_holes(),
        profile.get_enable_frustum_culling(),
        profile.get_culled_screen_space_error(),
        profile.get_enforce_culled_screen_space_error(),
        profile.get_tile_cache_unload_time_limit_seconds(),
        static_cast<std::uint32_t>(
            profile.get_resident_retire_grace_frames()),
        profile.get_internal_render_scale(),
        profile.get_adaptive_render_scale(),
        profile.get_adaptive_render_scale_floor()));
    runtime.maximum_screen_space_error = maximum_screen_space_error;
    runtime.preload_ancestors = preload_ancestors;
    runtime.preload_siblings = preload_siblings;
    runtime.forbid_holes = profile.get_forbid_holes();
    runtime.total_device_budget_bytes =
        renderer.total_device_budget_bytes;
    runtime.resident_bytes = renderer.resident_bytes;
    runtime.staging_bytes = renderer.staging_bytes;
    runtime.upload_bytes_per_frame =
        renderer.upload_bytes_per_frame;
    runtime.overlap_pairs_per_view =
        renderer.overlap_pairs_per_view;
    runtime.sort_workspace_bytes_per_view =
        renderer.sort_workspace_bytes_per_view;
    runtime.incremental_transition_workspace_bytes_per_view =
        renderer.incremental_transition_workspace_bytes_per_view;
    runtime.transition_reserve_limit_bytes =
        renderer.transition_reserve_limit_bytes;
    runtime.quarantined_bytes = renderer.quarantined_bytes;
    runtime.maximum_page_bytes = renderer.maximum_page_bytes;
    runtime.maximum_active_views = renderer.maximum_active_views;
    runtime.maximum_pending_uploads =
        renderer.maximum_pending_uploads;
    runtime.allocation_alignment_bytes =
        renderer.allocation_alignment_bytes;
    runtime.page_size_class_count = renderer.page_size_class_count;
    runtime.external_fragmentation_ratio_limit_scaled =
        renderer.external_fragmentation_ratio_limit_scaled;
    for (std::uint32_t index = 0;
         index < renderer.page_size_class_count;
         ++index) {
        runtime.page_size_classes_bytes[index] =
            renderer.page_size_classes_bytes[index];
    }
    runtime.publication_policy =
        static_cast<std::int32_t>(profile.get_publication_policy());
    runtime.enable_frustum_culling =
        profile.get_enable_frustum_culling();
    runtime.culled_screen_space_error =
        profile.get_culled_screen_space_error();
    runtime.enforce_culled_screen_space_error =
        profile.get_enforce_culled_screen_space_error();
    runtime.tile_cache_unload_time_limit_seconds =
        profile.get_tile_cache_unload_time_limit_seconds();
    runtime.resident_retire_grace_frames = static_cast<std::uint32_t>(
        profile.get_resident_retire_grace_frames());
    runtime.internal_render_scale =
        profile.get_internal_render_scale();
    runtime.adaptive_render_scale =
        profile.get_adaptive_render_scale();
    runtime.adaptive_render_scale_floor =
        profile.get_adaptive_render_scale_floor();
    runtime.interactive_maximum_screen_space_error =
        profile.get_interactive_maximum_screen_space_error();
    runtime.quality_settle_delay_seconds =
        profile.get_quality_settle_delay_seconds();
    runtime.interactive_render_scale =
        profile.get_interactive_render_scale();
    runtime.page_upload_slice_bytes = static_cast<std::uint64_t>(
        profile.get_page_upload_slice_bytes());
    runtime.loading_descendant_limit = static_cast<std::uint32_t>(
        profile.get_loading_descendant_limit());
    runtime.enable_interactive_enhancement =
        profile.get_enable_interactive_enhancement();
    runtime.hierarchical_interactive_error_pixels =
        profile.get_hierarchical_interactive_error_pixels();
    runtime.hierarchical_settled_error_pixels =
        profile.get_hierarchical_settled_error_pixels();
    runtime.hierarchical_interactive_maximum_lod_index =
        static_cast<std::uint32_t>(
            profile.get_hierarchical_interactive_maximum_lod_index());
    runtime.hierarchical_maximum_active_splats_per_view =
        static_cast<std::uint32_t>(
            profile.get_hierarchical_maximum_active_splats_per_view());
    runtime.hierarchical_maximum_count_chunks_per_frame =
        static_cast<std::uint32_t>(
            profile.get_hierarchical_maximum_count_chunks_per_frame());
    runtime.hierarchical_maximum_upgrade_chunks_per_frame =
        static_cast<std::uint32_t>(
            profile.get_hierarchical_maximum_upgrade_chunks_per_frame());
    runtime.hierarchical_maximum_presented_camera_age_frames =
        static_cast<std::uint32_t>(
            profile.get_hierarchical_maximum_presented_camera_age_frames());
    runtime.hierarchical_transition_policy =
        static_cast<std::int32_t>(
            profile.get_hierarchical_transition_policy());
}

[[nodiscard]] godot::Dictionary make_snapshot(
    godot::RenderingDevice& device,
    std::int64_t resource_mode,
    const SpatialBudgetConfig& core,
    const gaussian::GaussianRendererBudgetConfig& renderer,
    double maximum_screen_space_error,
    bool preload_ancestors,
    bool preload_siblings,
    std::uint64_t engine_reserve_bytes,
    const GDSpatialGaussianStreamingProfile& profile) {
    godot::Array page_classes;
    for (std::uint32_t index = 0;
         index < renderer.page_size_class_count;
         ++index) {
        page_classes.push_back(
            godot_int(renderer.page_size_classes_bytes[index]));
    }
    godot::Dictionary quality;
    quality["maximum_screen_space_error"] =
        maximum_screen_space_error;
    quality["preload_ancestors"] = preload_ancestors;
    quality["preload_siblings"] = preload_siblings;
    quality["forbid_holes"] = profile.get_forbid_holes();

    godot::Dictionary budgets;
    budgets["total_device_budget_bytes"] =
        godot_int(renderer.total_device_budget_bytes);
    budgets["resident_bytes"] =
        godot_int(renderer.resident_bytes);
    budgets["staging_bytes"] =
        godot_int(renderer.staging_bytes);
    budgets["upload_bytes_per_frame"] =
        godot_int(renderer.upload_bytes_per_frame);
    budgets["overlap_pairs_per_view"] =
        godot_int(renderer.overlap_pairs_per_view);
    budgets["sort_workspace_bytes_per_view"] =
        godot_int(renderer.sort_workspace_bytes_per_view);
    budgets["incremental_transition_workspace_bytes_per_view"] =
        godot_int(
            renderer.incremental_transition_workspace_bytes_per_view);
    budgets["transition_reserve_limit_bytes"] =
        godot_int(renderer.transition_reserve_limit_bytes);
    budgets["quarantine_bytes"] =
        godot_int(renderer.quarantined_bytes);
    budgets["maximum_page_bytes"] =
        godot_int(renderer.maximum_page_bytes);
    budgets["maximum_active_views"] =
        static_cast<std::int64_t>(renderer.maximum_active_views);
    budgets["maximum_pending_uploads"] =
        static_cast<std::int64_t>(renderer.maximum_pending_uploads);
    budgets["allocation_alignment_bytes"] =
        static_cast<std::int64_t>(
            renderer.allocation_alignment_bytes);
    budgets["page_size_classes_bytes"] = page_classes;
    budgets["external_fragmentation_ratio_limit_scaled"] =
        static_cast<std::int64_t>(
            renderer.external_fragmentation_ratio_limit_scaled);
    budgets["decoded_cpu_bytes"] =
        godot_int(core.world_decoded_bytes);
    budgets["cesium_maximum_cached_bytes"] =
        godot_int(core.cesium_maximum_cached_bytes);
    budgets["maximum_simultaneous_tile_loads"] =
        static_cast<std::int64_t>(
            core.maximum_simultaneous_tile_loads);

    godot::Dictionary policy;
    if (resource_mode ==
        GDSpatialGaussianStreamingProfile::DEVICE_BALANCED) {
        policy["id"] =
            "gdspatial.gaussian.device_balanced_policy.v1";
        policy["source"] = "godot_rendering_device";
        policy["engine_reserve_fraction"] = "1/4";
        policy["plugin_fraction_after_engine_reserve"] = "3/4";
        policy["resident_fraction_of_plugin_budget"] = "1/2";
        policy["staging_fraction_of_plugin_budget"] = "1/24";
        policy["workspace_per_view_fraction_of_plugin_budget"] = "1/12";
        policy["quarantine_fraction_of_plugin_budget"] = "1/12";
        policy["engine_reserve_bytes"] =
            godot_int(engine_reserve_bytes);
    } else {
        policy["id"] =
            "gdspatial.gaussian.manual_policy.v1";
        policy["source"] = "explicit_user_values";
        policy["engine_reserve_bytes"] = godot_int(0);
    }
    policy["transition_reserve_rule"] = "complete resident ceiling";

    const std::string_view identity = select_profile_identity(
        profile.get_publication_policy(),
        profile.get_forbid_holes(),
        profile.get_enable_frustum_culling(),
        profile.get_culled_screen_space_error(),
        profile.get_enforce_culled_screen_space_error(),
        profile.get_tile_cache_unload_time_limit_seconds(),
        static_cast<std::uint32_t>(
            profile.get_resident_retire_grace_frames()),
        profile.get_internal_render_scale(),
        profile.get_adaptive_render_scale(),
        profile.get_adaptive_render_scale_floor());
    const bool v3_profile = identity == profile_id_v3;
    const bool v4_profile = identity == profile_id_v4;
    if (v3_profile || v4_profile) {
        quality["interactive_maximum_screen_space_error"] =
            profile.get_interactive_maximum_screen_space_error();
        quality["quality_settle_delay_seconds"] =
            profile.get_quality_settle_delay_seconds();
        quality["interactive_render_scale"] =
            profile.get_interactive_render_scale();
        quality["enable_interactive_enhancement"] =
            profile.get_enable_interactive_enhancement();
        budgets["page_upload_slice_bytes"] =
            profile.get_page_upload_slice_bytes();
        budgets["loading_descendant_limit"] =
            profile.get_loading_descendant_limit();
    }

    godot::Dictionary v2_policy;
    const char* publication_policy_name = "ATOMIC_SELECTED_SET";
    if (profile.get_publication_policy() ==
        GDSpatialGaussianStreamingProfile::PARENT_COVERED_GROUPS) {
        publication_policy_name = "PARENT_COVERED_GROUPS";
    } else if (profile.get_publication_policy() ==
               GDSpatialGaussianStreamingProfile::PAGE_READY_FRONTIER) {
        publication_policy_name = "PAGE_READY_FRONTIER";
    } else if (profile.get_publication_policy() ==
               GDSpatialGaussianStreamingProfile::HIERARCHICAL_CHUNK_FRONTIER) {
        publication_policy_name = "HIERARCHICAL_CHUNK_FRONTIER";
    }
    v2_policy["publication_policy"] = publication_policy_name;
    v2_policy["hole_tolerant_initial_publication"] =
        !profile.get_forbid_holes();
    v2_policy["enable_frustum_culling"] =
        profile.get_enable_frustum_culling();
    v2_policy["culled_screen_space_error"] =
        profile.get_culled_screen_space_error();
    v2_policy["enforce_culled_screen_space_error"] =
        profile.get_enforce_culled_screen_space_error();
    v2_policy["tile_cache_unload_time_limit_seconds"] =
        profile.get_tile_cache_unload_time_limit_seconds();
    v2_policy["resident_retire_grace_frames"] =
        profile.get_resident_retire_grace_frames();
    v2_policy["internal_render_scale"] =
        profile.get_internal_render_scale();
    v2_policy["adaptive_render_scale"] =
        profile.get_adaptive_render_scale();
    v2_policy["adaptive_render_scale_floor"] =
        profile.get_adaptive_render_scale_floor();

    godot::Dictionary v3_policy;
    if (v3_profile || v4_profile) {
        v3_policy["publication_policy"] = "PAGE_READY_FRONTIER";
        v3_policy["interactive_maximum_screen_space_error"] =
            profile.get_interactive_maximum_screen_space_error();
        v3_policy["settled_maximum_screen_space_error"] =
            profile.get_maximum_screen_space_error();
        v3_policy["quality_settle_delay_seconds"] =
            profile.get_quality_settle_delay_seconds();
        v3_policy["interactive_render_scale"] =
            profile.get_interactive_render_scale();
        v3_policy["page_upload_slice_bytes"] =
            profile.get_page_upload_slice_bytes();
        v3_policy["loading_descendant_limit"] =
            profile.get_loading_descendant_limit();
        v3_policy["enable_interactive_enhancement"] =
            profile.get_enable_interactive_enhancement();
        v3_policy["base_layout_identity"] =
            "gdspatial.gaussian.base.f32x16.v1";
        v3_policy["enhancement_layout_identity"] =
            "gdspatial.gaussian.enhancement.sh_rest_f32.v1";
        v3_policy["compositor_identity"] =
            "gdspatial.gaussian.compositor.page_tile_kway.v1";
        v3_policy["compositor_tile_size"] = 16;
        v3_policy["compositor_maximum_pages_per_tile"] = 32;
        v3_policy["compositor_maximum_pairs_per_tile"] = 8192;
        v3_policy["compositor_maximum_pairs_per_view"] = 8'388'608;
    }

    godot::Dictionary v4_policy;
    if (v4_profile) {
        v4_policy["publication_policy"] = "HIERARCHICAL_CHUNK_FRONTIER";
        v4_policy["hierarchical_interactive_error_pixels"] =
            profile.get_hierarchical_interactive_error_pixels();
        v4_policy["hierarchical_settled_error_pixels"] =
            profile.get_hierarchical_settled_error_pixels();
        v4_policy["hierarchical_interactive_maximum_lod_index"] =
            profile.get_hierarchical_interactive_maximum_lod_index();
        v4_policy["hierarchical_maximum_active_splats_per_view"] =
            profile.get_hierarchical_maximum_active_splats_per_view();
        v4_policy["hierarchical_maximum_count_chunks_per_frame"] =
            profile.get_hierarchical_maximum_count_chunks_per_frame();
        v4_policy["hierarchical_maximum_upgrade_chunks_per_frame"] =
            profile.get_hierarchical_maximum_upgrade_chunks_per_frame();
        v4_policy["hierarchical_maximum_presented_camera_age_frames"] =
            profile.get_hierarchical_maximum_presented_camera_age_frames();
        v4_policy["hierarchical_transition_policy"] = "ATOMIC_PREFIX_SWAP";
        v4_policy["sidecar_schema"] =
            "gdspatial.gaussian.hierarchical_tileset_sidecar.v1";
        v4_policy["base_layout_identity"] =
            "gdspatial.gaussian.base.f32x16.v1";
    }

    godot::Dictionary result;
    result["schema"] = v4_profile
        ? "gdspatial-gaussian-streaming-profile-snapshot-v4"
        : v3_profile
            ? "gdspatial-gaussian-streaming-profile-snapshot-v3"
            : "gdspatial-gaussian-streaming-profile-snapshot-v1";
    result["profile_identity"] =
        godot::String::utf8(identity.data(), identity.size());
    result["resource_mode"] =
        resource_mode == GDSpatialGaussianStreamingProfile::MANUAL
        ? "MANUAL"
        : "DEVICE_BALANCED";
    result["resolved"] = true;
    result["device_total_memory_bytes"] =
        godot_int(device.get_device_total_memory());
    result["driver_total_memory_bytes"] =
        godot_int(device.get_driver_total_memory());
    result["device_memory_used_at_resolution_bytes"] =
        godot_int(device.get_memory_usage(
            godot::RenderingDevice::MEMORY_TOTAL));
    result["device_limits"] = device_limits(device);
    result["quality"] = quality;
    result["budgets"] = budgets;
    result["policy"] = policy;
    result["v2_policy"] = v2_policy;
    if (v3_profile || v4_profile) {
        result["v3_policy"] = v3_policy;
    }
    if (v4_profile) {
        result["v4_policy"] = v4_policy;
    }
    result["fallback_or_failure_reason"] = "";
    return result;
}

[[nodiscard]] bool resolve_values(
    GDSpatialGaussianStreamingProfile& profile,
    godot::RenderingDevice& device,
    std::int64_t mode,
    double maximum_screen_space_error,
    bool preload_ancestors,
    bool preload_siblings,
    bool forbid_holes,
    std::uint64_t total_device_budget_bytes,
    std::uint64_t resident_bytes,
    std::uint64_t staging_bytes,
    std::uint64_t upload_bytes_per_frame,
    std::uint64_t sort_workspace_bytes_per_view,
    std::uint64_t transition_reserve_limit_bytes,
    std::uint64_t quarantine_bytes,
    std::uint64_t maximum_page_bytes,
    std::uint32_t maximum_active_views,
    std::uint32_t maximum_pending_uploads,
    std::uint64_t decoded_cpu_bytes,
    std::uint64_t cesium_maximum_cached_bytes,
    std::uint32_t maximum_simultaneous_tile_loads,
    GDSpatialGaussianResolvedProfile& resolved,
    godot::StringName& failure_code,
    godot::String& failure_message) {
    failure_code = godot::StringName();
    failure_message = godot::String();
    if (!std::isfinite(maximum_screen_space_error) ||
        maximum_screen_space_error <= 0.0) {
        set_failure(
            profile,
            failure_code,
            failure_message,
            "GAUSSIAN_QUALITY_PROFILE_INVALID",
            "Gaussian screen-space error must be positive and finite.");
        return false;
    }
    if (!forbid_holes &&
        profile.get_publication_policy() !=
            GDSpatialGaussianStreamingProfile::
                PARENT_COVERED_GROUPS &&
        profile.get_publication_policy() !=
            GDSpatialGaussianStreamingProfile::
                PAGE_READY_FRONTIER &&
        profile.get_publication_policy() !=
            GDSpatialGaussianStreamingProfile::
                HIERARCHICAL_CHUNK_FRONTIER) {
        set_failure(
            profile,
            failure_code,
            failure_message,
            "GAUSSIAN_HOLE_TOLERANCE_POLICY_INVALID",
            "forbid_holes=false requires PARENT_COVERED_GROUPS, "
            "PAGE_READY_FRONTIER, or HIERARCHICAL_CHUNK_FRONTIER.");
        return false;
    }
    if (profile.get_publication_policy() !=
            GDSpatialGaussianStreamingProfile::ATOMIC_SELECTED_SET &&
        profile.get_publication_policy() !=
            GDSpatialGaussianStreamingProfile::PARENT_COVERED_GROUPS &&
        profile.get_publication_policy() !=
            GDSpatialGaussianStreamingProfile::PAGE_READY_FRONTIER &&
        profile.get_publication_policy() !=
            GDSpatialGaussianStreamingProfile::HIERARCHICAL_CHUNK_FRONTIER) {
        set_failure(
            profile,
            failure_code,
            failure_message,
            "GAUSSIAN_PUBLICATION_POLICY_INVALID",
            "Gaussian publication policy is not supported.");
        return false;
    }
    const bool v3_profile =
        profile.get_publication_policy() ==
        GDSpatialGaussianStreamingProfile::PAGE_READY_FRONTIER;
    const bool v4_profile =
        profile.get_publication_policy() ==
        GDSpatialGaussianStreamingProfile::HIERARCHICAL_CHUNK_FRONTIER;
    const bool paged_profile = v3_profile || v4_profile;
    if (!paged_profile && has_non_default_v3_fields(profile)) {
        set_failure(
            profile,
            failure_code,
            failure_message,
            "GAUSSIAN_V3_ACTIVATION_REQUIRED",
            "Non-default v3 fields require the PAGE_READY_FRONTIER "
            "publication policy.");
        return false;
    }
    if (!v4_profile && has_non_default_v4_fields(profile)) {
        set_failure(
            profile,
            failure_code,
            failure_message,
            "GAUSSIAN_V4_ACTIVATION_REQUIRED",
            "Non-default v4 fields require HIERARCHICAL_CHUNK_FRONTIER.");
        return false;
    }
    if (!std::isfinite(profile.get_culled_screen_space_error()) ||
        profile.get_culled_screen_space_error() <= 0.0 ||
        !std::isfinite(
            profile.get_tile_cache_unload_time_limit_seconds()) ||
        profile.get_tile_cache_unload_time_limit_seconds() < 0.0 ||
        !std::isfinite(profile.get_internal_render_scale()) ||
        profile.get_internal_render_scale() < 0.25 ||
        profile.get_internal_render_scale() > 1.0 ||
        !std::isfinite(profile.get_adaptive_render_scale_floor()) ||
        profile.get_adaptive_render_scale_floor() < 0.25 ||
        profile.get_adaptive_render_scale_floor() > 1.0) {
        set_failure(
            profile,
            failure_code,
            failure_message,
            "GAUSSIAN_V2_POLICY_INVALID",
            "Culled SSE must be positive and finite, the cache unload time "
            "limit must be non-negative and finite, and render-scale values "
            "must stay within 0.25..1.0.");
        return false;
    }
    if (paged_profile && forbid_holes) {
        set_failure(
            profile,
            failure_code,
            failure_message,
            v4_profile
                ? "GAUSSIAN_V4_HOLE_POLICY_INVALID"
                : "GAUSSIAN_V3_HOLE_POLICY_INVALID",
            "Paged and hierarchical frontiers require forbid_holes=false so "
            "coarse-ready content is not blocked by unrelated selected content.");
        return false;
    }
    if (paged_profile &&
        (!std::isfinite(
             profile.get_interactive_maximum_screen_space_error()) ||
         profile.get_interactive_maximum_screen_space_error() <= 0.0 ||
         !std::isfinite(profile.get_quality_settle_delay_seconds()) ||
         profile.get_quality_settle_delay_seconds() < 0.0 ||
         profile.get_quality_settle_delay_seconds() > 2.0 ||
         !std::isfinite(profile.get_interactive_render_scale()) ||
         profile.get_interactive_render_scale() < 0.25 ||
         profile.get_interactive_render_scale() > 1.0 ||
         profile.get_page_upload_slice_bytes() <= 0 ||
         profile.get_page_upload_slice_bytes() %
                 static_cast<std::int64_t>(allocation_alignment_bytes) !=
             0 ||
         profile.get_loading_descendant_limit() < 1 ||
         profile.get_loading_descendant_limit() > 4096)) {
        set_failure(
            profile,
            failure_code,
            failure_message,
            "GAUSSIAN_V3_POLICY_INVALID",
            "Interactive SSE must be positive and finite, settle delay must "
            "stay within 0..2 seconds, interactive scale within 0.25..1.0, "
            "the page upload slice must be positive and 256-byte aligned, "
            "and loading descendants must stay within 1..4096.");
        return false;
    }
    if (v4_profile &&
        (!std::isfinite(profile.get_hierarchical_interactive_error_pixels()) ||
         profile.get_hierarchical_interactive_error_pixels() < 0.25 ||
         profile.get_hierarchical_interactive_error_pixels() > 64.0 ||
         !std::isfinite(profile.get_hierarchical_settled_error_pixels()) ||
         profile.get_hierarchical_settled_error_pixels() < 0.1 ||
         profile.get_hierarchical_settled_error_pixels() > 16.0 ||
         profile.get_hierarchical_interactive_maximum_lod_index() < 0 ||
         profile.get_hierarchical_interactive_maximum_lod_index() > 4 ||
         profile.get_hierarchical_maximum_active_splats_per_view() < 1 ||
         profile.get_hierarchical_maximum_active_splats_per_view() > 4'194'304 ||
         profile.get_hierarchical_maximum_count_chunks_per_frame() < 1 ||
         profile.get_hierarchical_maximum_count_chunks_per_frame() > 64 ||
         profile.get_hierarchical_maximum_upgrade_chunks_per_frame() < 1 ||
         profile.get_hierarchical_maximum_upgrade_chunks_per_frame() > 16 ||
         profile.get_hierarchical_maximum_presented_camera_age_frames() < 1 ||
         profile.get_hierarchical_maximum_presented_camera_age_frames() > 16 ||
         profile.get_hierarchical_transition_policy() !=
             GDSpatialGaussianStreamingProfile::ATOMIC_PREFIX_SWAP)) {
        set_failure(
            profile,
            failure_code,
            failure_message,
            "GAUSSIAN_V4_POLICY_INVALID",
            "Hierarchical error, LOD, splat, work-unit, visual-age, or "
            "transition fields are outside the approved v4 ranges.");
        return false;
    }

    std::uint64_t engine_reserve_bytes = 0;
    if (mode == GDSpatialGaussianStreamingProfile::DEVICE_BALANCED) {
        const std::uint64_t device_total =
            device.get_device_total_memory();
        if (device_total == 0) {
            set_failure(
                profile,
                failure_code,
                failure_message,
                "DEVICE_MEMORY_UNAVAILABLE",
                "Godot did not report device memory; select MANUAL mode and "
                "supply explicit budgets.");
            return false;
        }
        // Policy v1 is expressed entirely as named ratios over Godot's
        // reported device total. Current usage is captured in telemetry but is
        // not used as a moving configuration input, so View and Tileset nodes
        // resolve the same device domain deterministically.
        engine_reserve_bytes =
            align_down(
                device_total / engine_reserve_denominator,
                allocation_alignment_bytes);
        const std::uint64_t after_engine_reserve =
            device_total - engine_reserve_bytes;
        total_device_budget_bytes = align_down(
            after_engine_reserve /
                plugin_budget_denominator *
                plugin_budget_numerator,
            allocation_alignment_bytes);
        resident_bytes = align_down(
            total_device_budget_bytes /
                resident_budget_denominator,
            allocation_alignment_bytes);
        staging_bytes = align_down(
            total_device_budget_bytes /
                staging_budget_denominator,
            allocation_alignment_bytes);
        upload_bytes_per_frame = align_down(
            staging_bytes / upload_per_frame_denominator,
            allocation_alignment_bytes);
        sort_workspace_bytes_per_view = std::min(
            align_down(
                total_device_budget_bytes /
                    workspace_per_view_denominator,
                allocation_alignment_bytes),
            renderer_maximum_workspace_bytes);
        transition_reserve_limit_bytes = resident_bytes;
        quarantine_bytes = align_down(
            total_device_budget_bytes /
                quarantine_budget_denominator,
            allocation_alignment_bytes);
        maximum_page_bytes = floor_power_of_two(std::min(
            {staging_bytes,
             resident_bytes /
                 maximum_page_resident_denominator,
             renderer_maximum_page_bytes}));
        maximum_active_views = balanced_active_views;
        maximum_pending_uploads =
            balanced_maximum_pending_uploads;
        decoded_cpu_bytes = resident_bytes;
        cesium_maximum_cached_bytes = std::min(
            decoded_cpu_bytes,
            align_down(
                total_device_budget_bytes /
                    plugin_budget_denominator,
                allocation_alignment_bytes));
        maximum_simultaneous_tile_loads =
            balanced_maximum_pending_uploads;
    } else if (mode != GDSpatialGaussianStreamingProfile::MANUAL) {
        set_failure(
            profile,
            failure_code,
            failure_message,
            "GAUSSIAN_RESOURCE_MODE_INVALID",
            "Gaussian resource mode is not supported.");
        return false;
    }
    if (paged_profile &&
        (static_cast<std::uint64_t>(
             profile.get_page_upload_slice_bytes()) >
             upload_bytes_per_frame ||
         static_cast<std::uint64_t>(
             profile.get_page_upload_slice_bytes()) > staging_bytes)) {
        set_failure(
            profile,
            failure_code,
            failure_message,
            v4_profile
                ? "GAUSSIAN_V4_UPLOAD_SLICE_INVALID"
                : "GAUSSIAN_V3_UPLOAD_SLICE_INVALID",
            "The page upload slice cannot exceed the aggregate upload "
            "allowance or staging budget.");
        return false;
    }

    gaussian::GaussianRendererBudgetConfig renderer;
    renderer.total_device_budget_bytes =
        total_device_budget_bytes;
    renderer.resident_bytes = resident_bytes;
    renderer.staging_bytes = staging_bytes;
    renderer.upload_bytes_per_frame = upload_bytes_per_frame;
    renderer.sort_workspace_bytes_per_view =
        sort_workspace_bytes_per_view;
    renderer.incremental_transition_workspace_bytes_per_view =
        align_down(
            std::max(
                minimum_page_class_bytes,
                sort_workspace_bytes_per_view /
                    incremental_workspace_denominator),
            allocation_alignment_bytes);
    renderer.transition_reserve_limit_bytes =
        transition_reserve_limit_bytes;
    renderer.quarantined_bytes = quarantine_bytes;
    renderer.maximum_page_bytes = maximum_page_bytes;
    renderer.maximum_active_views = maximum_active_views;
    renderer.maximum_pending_uploads = maximum_pending_uploads;
    renderer.allocation_alignment_bytes =
        static_cast<std::uint32_t>(allocation_alignment_bytes);
    renderer.external_fragmentation_ratio_limit_scaled =
        fragmentation_ratio_scaled;
    renderer.overlap_pairs_per_view = std::max<std::uint64_t>(
        1,
        std::min<std::uint64_t>(
            std::numeric_limits<std::uint32_t>::max(),
            sort_workspace_bytes_per_view /
                overlap_pair_accounting_bytes));
    if (!populate_page_classes(maximum_page_bytes, renderer)) {
        set_failure(
            profile,
            failure_code,
            failure_message,
            "GAUSSIAN_PAGE_PROFILE_INVALID",
            "maximum_page_bytes must be a supported power-of-two page "
            "ceiling between 256 KiB and 256 MiB.");
        return false;
    }

    SpatialBudgetConfig core{
        resident_bytes,
        staging_bytes,
        decoded_cpu_bytes,
        transition_reserve_limit_bytes,
        sort_workspace_bytes_per_view,
        cesium_maximum_cached_bytes,
        maximum_simultaneous_tile_loads,
    };
    if (!validate_relationships(renderer, core)) {
        set_failure(
            profile,
            failure_code,
            failure_message,
            "GAUSSIAN_BUDGET_PROFILE_INVALID",
            "The resolved Gaussian budgets violate a renderer or Core "
            "relationship.");
        return false;
    }

    resolved.core_budget = core;
    resolved.renderer_budget = renderer;
    populate_runtime_profile(
        renderer,
        maximum_screen_space_error,
        preload_ancestors,
        preload_siblings,
        profile,
        resolved.runtime_profile);
    resolved.implementation_candidate_sha256 = v4_profile
        ? approved_v4_candidate_sha256
        : v3_profile ? approved_v3_candidate_sha256 : std::string_view{};
    resolved.snapshot = make_snapshot(
        device,
        mode,
        core,
        renderer,
        maximum_screen_space_error,
        preload_ancestors,
        preload_siblings,
        engine_reserve_bytes,
        profile);
    return true;
}

} // namespace

void GDSpatialGaussianStreamingProfile::set_resource_mode(
    std::int64_t value) {
    resource_mode_ = value;
    invalidate_resolution();
    emit_changed();
}

std::int64_t
GDSpatialGaussianStreamingProfile::get_resource_mode() const noexcept {
    return resource_mode_;
}

void GDSpatialGaussianStreamingProfile::set_maximum_screen_space_error(
    double value) {
    maximum_screen_space_error_ = value;
    invalidate_resolution();
    emit_changed();
}

double GDSpatialGaussianStreamingProfile::
get_maximum_screen_space_error() const noexcept {
    return maximum_screen_space_error_;
}

void GDSpatialGaussianStreamingProfile::set_preload_ancestors(
    bool value) noexcept {
    preload_ancestors_ = value;
    invalidate_resolution();
    emit_changed();
}

bool GDSpatialGaussianStreamingProfile::get_preload_ancestors() const noexcept {
    return preload_ancestors_;
}

void GDSpatialGaussianStreamingProfile::set_preload_siblings(
    bool value) noexcept {
    preload_siblings_ = value;
    invalidate_resolution();
    emit_changed();
}

bool GDSpatialGaussianStreamingProfile::get_preload_siblings() const noexcept {
    return preload_siblings_;
}

void GDSpatialGaussianStreamingProfile::set_forbid_holes(
    bool value) noexcept {
    forbid_holes_ = value;
    invalidate_resolution();
    emit_changed();
}

bool GDSpatialGaussianStreamingProfile::get_forbid_holes() const noexcept {
    return forbid_holes_;
}

#define GDSPATIAL_DEFINE_U64_PROPERTY(Name, Member)                         \
    void GDSpatialGaussianStreamingProfile::set_##Name(                    \
        std::int64_t value) noexcept {                                     \
        Member = positive_u64(value);                                      \
        invalidate_resolution();                                           \
        emit_changed();                                                    \
    }                                                                      \
    std::int64_t GDSpatialGaussianStreamingProfile::get_##Name()           \
        const noexcept {                                                   \
        return godot_int(Member);                                          \
    }

#define GDSPATIAL_DEFINE_U32_PROPERTY(Name, Member)                         \
    void GDSpatialGaussianStreamingProfile::set_##Name(                    \
        std::int64_t value) noexcept {                                     \
        Member = positive_u32(value);                                      \
        invalidate_resolution();                                           \
        emit_changed();                                                    \
    }                                                                      \
    std::int64_t GDSpatialGaussianStreamingProfile::get_##Name()           \
        const noexcept {                                                   \
        return static_cast<std::int64_t>(Member);                           \
    }

GDSPATIAL_DEFINE_U64_PROPERTY(
    total_device_budget_bytes,
    total_device_budget_bytes_)
GDSPATIAL_DEFINE_U64_PROPERTY(resident_bytes, resident_bytes_)
GDSPATIAL_DEFINE_U64_PROPERTY(staging_bytes, staging_bytes_)
GDSPATIAL_DEFINE_U64_PROPERTY(
    upload_bytes_per_frame,
    upload_bytes_per_frame_)
GDSPATIAL_DEFINE_U64_PROPERTY(
    sort_workspace_bytes_per_view,
    sort_workspace_bytes_per_view_)
GDSPATIAL_DEFINE_U64_PROPERTY(
    transition_reserve_limit_bytes,
    transition_reserve_limit_bytes_)
GDSPATIAL_DEFINE_U64_PROPERTY(quarantine_bytes, quarantine_bytes_)
GDSPATIAL_DEFINE_U64_PROPERTY(maximum_page_bytes, maximum_page_bytes_)
GDSPATIAL_DEFINE_U32_PROPERTY(
    maximum_active_views,
    maximum_active_views_)
GDSPATIAL_DEFINE_U32_PROPERTY(
    maximum_pending_uploads,
    maximum_pending_uploads_)
GDSPATIAL_DEFINE_U64_PROPERTY(decoded_cpu_bytes, decoded_cpu_bytes_)
GDSPATIAL_DEFINE_U64_PROPERTY(
    cesium_maximum_cached_bytes,
    cesium_maximum_cached_bytes_)
GDSPATIAL_DEFINE_U32_PROPERTY(
    maximum_simultaneous_tile_loads,
    maximum_simultaneous_tile_loads_)

#undef GDSPATIAL_DEFINE_U64_PROPERTY
#undef GDSPATIAL_DEFINE_U32_PROPERTY

void GDSpatialGaussianStreamingProfile::set_publication_policy(
    std::int64_t value) noexcept {
    publication_policy_ = value;
    invalidate_resolution();
    emit_changed();
}

std::int64_t
GDSpatialGaussianStreamingProfile::get_publication_policy() const noexcept {
    return publication_policy_;
}

void GDSpatialGaussianStreamingProfile::set_enable_frustum_culling(
    bool value) noexcept {
    enable_frustum_culling_ = value;
    invalidate_resolution();
    emit_changed();
}

bool GDSpatialGaussianStreamingProfile::get_enable_frustum_culling()
    const noexcept {
    return enable_frustum_culling_;
}

void GDSpatialGaussianStreamingProfile::set_culled_screen_space_error(
    double value) noexcept {
    culled_screen_space_error_ = value;
    invalidate_resolution();
    emit_changed();
}

double GDSpatialGaussianStreamingProfile::get_culled_screen_space_error()
    const noexcept {
    return culled_screen_space_error_;
}

void GDSpatialGaussianStreamingProfile::
    set_enforce_culled_screen_space_error(bool value) noexcept {
    enforce_culled_screen_space_error_ = value;
    invalidate_resolution();
    emit_changed();
}

bool GDSpatialGaussianStreamingProfile::
    get_enforce_culled_screen_space_error() const noexcept {
    return enforce_culled_screen_space_error_;
}

void GDSpatialGaussianStreamingProfile::
    set_tile_cache_unload_time_limit_seconds(double value) noexcept {
    tile_cache_unload_time_limit_seconds_ = value;
    invalidate_resolution();
    emit_changed();
}

double GDSpatialGaussianStreamingProfile::
    get_tile_cache_unload_time_limit_seconds() const noexcept {
    return tile_cache_unload_time_limit_seconds_;
}

void GDSpatialGaussianStreamingProfile::set_resident_retire_grace_frames(
    std::int64_t value) noexcept {
    resident_retire_grace_frames_ = positive_u32(value);
    invalidate_resolution();
    emit_changed();
}

std::int64_t
GDSpatialGaussianStreamingProfile::get_resident_retire_grace_frames()
    const noexcept {
    return static_cast<std::int64_t>(resident_retire_grace_frames_);
}

void GDSpatialGaussianStreamingProfile::set_internal_render_scale(
    double value) noexcept {
    internal_render_scale_ = value;
    invalidate_resolution();
    emit_changed();
}

double GDSpatialGaussianStreamingProfile::get_internal_render_scale()
    const noexcept {
    return internal_render_scale_;
}

void GDSpatialGaussianStreamingProfile::set_adaptive_render_scale(
    bool value) noexcept {
    adaptive_render_scale_ = value;
    invalidate_resolution();
    emit_changed();
}

bool GDSpatialGaussianStreamingProfile::get_adaptive_render_scale()
    const noexcept {
    return adaptive_render_scale_;
}

void GDSpatialGaussianStreamingProfile::set_adaptive_render_scale_floor(
    double value) noexcept {
    adaptive_render_scale_floor_ = value;
    invalidate_resolution();
    emit_changed();
}

double GDSpatialGaussianStreamingProfile::get_adaptive_render_scale_floor()
    const noexcept {
    return adaptive_render_scale_floor_;
}

void GDSpatialGaussianStreamingProfile::
    set_interactive_maximum_screen_space_error(double value) noexcept {
    interactive_maximum_screen_space_error_ = value;
    invalidate_resolution();
    emit_changed();
}

double GDSpatialGaussianStreamingProfile::
    get_interactive_maximum_screen_space_error() const noexcept {
    return interactive_maximum_screen_space_error_;
}

void GDSpatialGaussianStreamingProfile::set_quality_settle_delay_seconds(
    double value) noexcept {
    quality_settle_delay_seconds_ = value;
    invalidate_resolution();
    emit_changed();
}

double GDSpatialGaussianStreamingProfile::get_quality_settle_delay_seconds()
    const noexcept {
    return quality_settle_delay_seconds_;
}

void GDSpatialGaussianStreamingProfile::set_interactive_render_scale(
    double value) noexcept {
    interactive_render_scale_ = value;
    invalidate_resolution();
    emit_changed();
}

double GDSpatialGaussianStreamingProfile::get_interactive_render_scale()
    const noexcept {
    return interactive_render_scale_;
}

void GDSpatialGaussianStreamingProfile::set_page_upload_slice_bytes(
    std::int64_t value) noexcept {
    page_upload_slice_bytes_ = positive_u64(value);
    invalidate_resolution();
    emit_changed();
}

std::int64_t GDSpatialGaussianStreamingProfile::get_page_upload_slice_bytes()
    const noexcept {
    return godot_int(page_upload_slice_bytes_);
}

void GDSpatialGaussianStreamingProfile::set_loading_descendant_limit(
    std::int64_t value) noexcept {
    loading_descendant_limit_ = positive_u32(value);
    invalidate_resolution();
    emit_changed();
}

std::int64_t GDSpatialGaussianStreamingProfile::get_loading_descendant_limit()
    const noexcept {
    return static_cast<std::int64_t>(loading_descendant_limit_);
}

void GDSpatialGaussianStreamingProfile::set_enable_interactive_enhancement(
    bool value) noexcept {
    enable_interactive_enhancement_ = value;
    invalidate_resolution();
    emit_changed();
}

bool GDSpatialGaussianStreamingProfile::get_enable_interactive_enhancement()
    const noexcept {
    return enable_interactive_enhancement_;
}

void GDSpatialGaussianStreamingProfile::
    set_hierarchical_interactive_error_pixels(double value) noexcept {
    hierarchical_interactive_error_pixels_ = value;
    invalidate_resolution();
    emit_changed();
}

double GDSpatialGaussianStreamingProfile::
    get_hierarchical_interactive_error_pixels() const noexcept {
    return hierarchical_interactive_error_pixels_;
}

void GDSpatialGaussianStreamingProfile::
    set_hierarchical_settled_error_pixels(double value) noexcept {
    hierarchical_settled_error_pixels_ = value;
    invalidate_resolution();
    emit_changed();
}

double GDSpatialGaussianStreamingProfile::
    get_hierarchical_settled_error_pixels() const noexcept {
    return hierarchical_settled_error_pixels_;
}

#define GDSPATIAL_DEFINE_V4_U32_PROPERTY(Name, Member)                    \
    void GDSpatialGaussianStreamingProfile::set_##Name(                   \
        std::int64_t value) noexcept {                                    \
        Member = positive_u32(value);                                     \
        invalidate_resolution();                                          \
        emit_changed();                                                   \
    }                                                                     \
    std::int64_t GDSpatialGaussianStreamingProfile::get_##Name()          \
        const noexcept {                                                  \
        return static_cast<std::int64_t>(Member);                          \
    }

GDSPATIAL_DEFINE_V4_U32_PROPERTY(
    hierarchical_interactive_maximum_lod_index,
    hierarchical_interactive_maximum_lod_index_)
GDSPATIAL_DEFINE_V4_U32_PROPERTY(
    hierarchical_maximum_active_splats_per_view,
    hierarchical_maximum_active_splats_per_view_)
GDSPATIAL_DEFINE_V4_U32_PROPERTY(
    hierarchical_maximum_count_chunks_per_frame,
    hierarchical_maximum_count_chunks_per_frame_)
GDSPATIAL_DEFINE_V4_U32_PROPERTY(
    hierarchical_maximum_upgrade_chunks_per_frame,
    hierarchical_maximum_upgrade_chunks_per_frame_)
GDSPATIAL_DEFINE_V4_U32_PROPERTY(
    hierarchical_maximum_presented_camera_age_frames,
    hierarchical_maximum_presented_camera_age_frames_)

#undef GDSPATIAL_DEFINE_V4_U32_PROPERTY

void GDSpatialGaussianStreamingProfile::set_hierarchical_transition_policy(
    std::int64_t value) noexcept {
    hierarchical_transition_policy_ = value;
    invalidate_resolution();
    emit_changed();
}

std::int64_t GDSpatialGaussianStreamingProfile::
    get_hierarchical_transition_policy() const noexcept {
    return hierarchical_transition_policy_;
}

godot::Dictionary
GDSpatialGaussianStreamingProfile::get_resolved_snapshot() const {
    if (!resolved_snapshot_.is_empty()) {
        return resolved_snapshot_.duplicate(true);
    }
    const godot::Variant failure = get_meta(
        godot::StringName("_gdspatial_last_profile_failure"),
        godot::Dictionary());
    return failure.get_type() == godot::Variant::DICTIONARY
        ? static_cast<godot::Dictionary>(failure).duplicate(true)
        : godot::Dictionary();
}

bool GDSpatialGaussianStreamingProfile::resolve(
    godot::RenderingDevice& rendering_device,
    GDSpatialGaussianResolvedProfile& resolved,
    godot::StringName& failure_code,
    godot::String& failure_message) {
    invalidate_resolution();
    const bool accepted = resolve_values(
        *this,
        rendering_device,
        resource_mode_,
        maximum_screen_space_error_,
        preload_ancestors_,
        preload_siblings_,
        forbid_holes_,
        total_device_budget_bytes_,
        resident_bytes_,
        staging_bytes_,
        upload_bytes_per_frame_,
        sort_workspace_bytes_per_view_,
        transition_reserve_limit_bytes_,
        quarantine_bytes_,
        maximum_page_bytes_,
        maximum_active_views_,
        maximum_pending_uploads_,
        decoded_cpu_bytes_,
        cesium_maximum_cached_bytes_,
        maximum_simultaneous_tile_loads_,
        resolved,
        failure_code,
        failure_message);
    resolved_snapshot_ = accepted
        ? resolved.snapshot.duplicate(true)
        : get_resolved_snapshot();
    return accepted;
}

bool GDSpatialGaussianStreamingProfile::resolve_device_balanced_defaults(
    godot::RenderingDevice& rendering_device,
    GDSpatialGaussianResolvedProfile& resolved,
    godot::StringName& failure_code,
    godot::String& failure_message) {
    godot::Ref<GDSpatialGaussianStreamingProfile> defaults;
    defaults.instantiate();
    if (defaults.is_null()) {
        failure_code =
            godot::StringName("GAUSSIAN_PROFILE_ALLOCATION_FAILED");
        failure_message =
            "The default Gaussian streaming profile could not be allocated.";
        return false;
    }
    const bool accepted = defaults->resolve(
        rendering_device,
        resolved,
        failure_code,
        failure_message);
    if (!accepted) {
        resolved.snapshot =
            defaults->get_resolved_snapshot();
    }
    return accepted;
}

void GDSpatialGaussianStreamingProfile::invalidate_resolution() noexcept {
    resolved_snapshot_.clear();
    if (has_meta(
            godot::StringName(
                "_gdspatial_last_profile_failure"))) {
        remove_meta(
            godot::StringName(
                "_gdspatial_last_profile_failure"));
    }
}

void GDSpatialGaussianStreamingProfile::_bind_methods() {
#define GDSPATIAL_BIND_PROPERTY(Name)                                      \
    godot::ClassDB::bind_method(                                           \
        godot::D_METHOD("set_" #Name, "value"),                           \
        &GDSpatialGaussianStreamingProfile::set_##Name);                   \
    godot::ClassDB::bind_method(                                           \
        godot::D_METHOD("get_" #Name),                                    \
        &GDSpatialGaussianStreamingProfile::get_##Name)

    GDSPATIAL_BIND_PROPERTY(resource_mode);
    GDSPATIAL_BIND_PROPERTY(maximum_screen_space_error);
    GDSPATIAL_BIND_PROPERTY(preload_ancestors);
    GDSPATIAL_BIND_PROPERTY(preload_siblings);
    GDSPATIAL_BIND_PROPERTY(forbid_holes);
    GDSPATIAL_BIND_PROPERTY(total_device_budget_bytes);
    GDSPATIAL_BIND_PROPERTY(resident_bytes);
    GDSPATIAL_BIND_PROPERTY(staging_bytes);
    GDSPATIAL_BIND_PROPERTY(upload_bytes_per_frame);
    GDSPATIAL_BIND_PROPERTY(sort_workspace_bytes_per_view);
    GDSPATIAL_BIND_PROPERTY(transition_reserve_limit_bytes);
    GDSPATIAL_BIND_PROPERTY(quarantine_bytes);
    GDSPATIAL_BIND_PROPERTY(maximum_page_bytes);
    GDSPATIAL_BIND_PROPERTY(maximum_active_views);
    GDSPATIAL_BIND_PROPERTY(maximum_pending_uploads);
    GDSPATIAL_BIND_PROPERTY(decoded_cpu_bytes);
    GDSPATIAL_BIND_PROPERTY(cesium_maximum_cached_bytes);
    GDSPATIAL_BIND_PROPERTY(maximum_simultaneous_tile_loads);
#undef GDSPATIAL_BIND_PROPERTY

    godot::ClassDB::bind_method(
        godot::D_METHOD("get_resolved_snapshot"),
        &GDSpatialGaussianStreamingProfile::get_resolved_snapshot);

    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "resource_mode",
            godot::PROPERTY_HINT_ENUM,
            "Device Balanced,Manual"),
        "set_resource_mode",
        "get_resource_mode");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "maximum_screen_space_error",
            godot::PROPERTY_HINT_RANGE,
            "0.01,4096.0,0.01,or_greater"),
        "set_maximum_screen_space_error",
        "get_maximum_screen_space_error");
    ADD_PROPERTY(
        godot::PropertyInfo(godot::Variant::BOOL, "preload_ancestors"),
        "set_preload_ancestors",
        "get_preload_ancestors");
    ADD_PROPERTY(
        godot::PropertyInfo(godot::Variant::BOOL, "preload_siblings"),
        "set_preload_siblings",
        "get_preload_siblings");
    ADD_PROPERTY(
        godot::PropertyInfo(godot::Variant::BOOL, "forbid_holes"),
        "set_forbid_holes",
        "get_forbid_holes");

#define GDSPATIAL_ADD_INT_PROPERTY(Name)                                   \
    ADD_PROPERTY(                                                          \
        godot::PropertyInfo(godot::Variant::INT, #Name),                   \
        "set_" #Name,                                                     \
        "get_" #Name)
    GDSPATIAL_ADD_INT_PROPERTY(total_device_budget_bytes);
    GDSPATIAL_ADD_INT_PROPERTY(resident_bytes);
    GDSPATIAL_ADD_INT_PROPERTY(staging_bytes);
    GDSPATIAL_ADD_INT_PROPERTY(upload_bytes_per_frame);
    GDSPATIAL_ADD_INT_PROPERTY(sort_workspace_bytes_per_view);
    GDSPATIAL_ADD_INT_PROPERTY(transition_reserve_limit_bytes);
    GDSPATIAL_ADD_INT_PROPERTY(quarantine_bytes);
    GDSPATIAL_ADD_INT_PROPERTY(maximum_page_bytes);
    GDSPATIAL_ADD_INT_PROPERTY(maximum_active_views);
    GDSPATIAL_ADD_INT_PROPERTY(maximum_pending_uploads);
    GDSPATIAL_ADD_INT_PROPERTY(decoded_cpu_bytes);
    GDSPATIAL_ADD_INT_PROPERTY(cesium_maximum_cached_bytes);
    GDSPATIAL_ADD_INT_PROPERTY(maximum_simultaneous_tile_loads);
#undef GDSPATIAL_ADD_INT_PROPERTY

#define GDSPATIAL_BIND_V2_PROPERTY(Name)                                   \
    godot::ClassDB::bind_method(                                           \
        godot::D_METHOD("set_" #Name, "value"),                           \
        &GDSpatialGaussianStreamingProfile::set_##Name);                   \
    godot::ClassDB::bind_method(                                           \
        godot::D_METHOD("get_" #Name),                                    \
        &GDSpatialGaussianStreamingProfile::get_##Name)
    GDSPATIAL_BIND_V2_PROPERTY(publication_policy);
    GDSPATIAL_BIND_V2_PROPERTY(enable_frustum_culling);
    GDSPATIAL_BIND_V2_PROPERTY(culled_screen_space_error);
    GDSPATIAL_BIND_V2_PROPERTY(enforce_culled_screen_space_error);
    GDSPATIAL_BIND_V2_PROPERTY(tile_cache_unload_time_limit_seconds);
    GDSPATIAL_BIND_V2_PROPERTY(resident_retire_grace_frames);
    GDSPATIAL_BIND_V2_PROPERTY(internal_render_scale);
    GDSPATIAL_BIND_V2_PROPERTY(adaptive_render_scale);
    GDSPATIAL_BIND_V2_PROPERTY(adaptive_render_scale_floor);
    GDSPATIAL_BIND_V2_PROPERTY(
        interactive_maximum_screen_space_error);
    GDSPATIAL_BIND_V2_PROPERTY(quality_settle_delay_seconds);
    GDSPATIAL_BIND_V2_PROPERTY(interactive_render_scale);
    GDSPATIAL_BIND_V2_PROPERTY(page_upload_slice_bytes);
    GDSPATIAL_BIND_V2_PROPERTY(loading_descendant_limit);
    GDSPATIAL_BIND_V2_PROPERTY(enable_interactive_enhancement);
    GDSPATIAL_BIND_V2_PROPERTY(hierarchical_interactive_error_pixels);
    GDSPATIAL_BIND_V2_PROPERTY(hierarchical_settled_error_pixels);
    GDSPATIAL_BIND_V2_PROPERTY(
        hierarchical_interactive_maximum_lod_index);
    GDSPATIAL_BIND_V2_PROPERTY(
        hierarchical_maximum_active_splats_per_view);
    GDSPATIAL_BIND_V2_PROPERTY(
        hierarchical_maximum_count_chunks_per_frame);
    GDSPATIAL_BIND_V2_PROPERTY(
        hierarchical_maximum_upgrade_chunks_per_frame);
    GDSPATIAL_BIND_V2_PROPERTY(
        hierarchical_maximum_presented_camera_age_frames);
    GDSPATIAL_BIND_V2_PROPERTY(hierarchical_transition_policy);
#undef GDSPATIAL_BIND_V2_PROPERTY

    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "publication_policy",
            godot::PROPERTY_HINT_ENUM,
            "Atomic Selected Set,Parent Covered Groups,Page Ready Frontier,"
            "Hierarchical Chunk Frontier"),
        "set_publication_policy",
        "get_publication_policy");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::BOOL,
            "enable_frustum_culling"),
        "set_enable_frustum_culling",
        "get_enable_frustum_culling");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "culled_screen_space_error",
            godot::PROPERTY_HINT_RANGE,
            "0.01,4096.0,0.01,or_greater"),
        "set_culled_screen_space_error",
        "get_culled_screen_space_error");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::BOOL,
            "enforce_culled_screen_space_error"),
        "set_enforce_culled_screen_space_error",
        "get_enforce_culled_screen_space_error");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "tile_cache_unload_time_limit_seconds",
            godot::PROPERTY_HINT_RANGE,
            "0.0,600.0,0.1,or_greater"),
        "set_tile_cache_unload_time_limit_seconds",
        "get_tile_cache_unload_time_limit_seconds");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "resident_retire_grace_frames",
            godot::PROPERTY_HINT_RANGE,
            "0,3600,1,or_greater"),
        "set_resident_retire_grace_frames",
        "get_resident_retire_grace_frames");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "internal_render_scale",
            godot::PROPERTY_HINT_RANGE,
            "0.25,1.0,0.01"),
        "set_internal_render_scale",
        "get_internal_render_scale");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::BOOL,
            "adaptive_render_scale"),
        "set_adaptive_render_scale",
        "get_adaptive_render_scale");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "adaptive_render_scale_floor",
            godot::PROPERTY_HINT_RANGE,
            "0.25,1.0,0.01"),
        "set_adaptive_render_scale_floor",
        "get_adaptive_render_scale_floor");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "interactive_maximum_screen_space_error",
            godot::PROPERTY_HINT_RANGE,
            "0.01,4096.0,0.01,or_greater"),
        "set_interactive_maximum_screen_space_error",
        "get_interactive_maximum_screen_space_error");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "quality_settle_delay_seconds",
            godot::PROPERTY_HINT_RANGE,
            "0.0,2.0,0.01"),
        "set_quality_settle_delay_seconds",
        "get_quality_settle_delay_seconds");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "interactive_render_scale",
            godot::PROPERTY_HINT_RANGE,
            "0.25,1.0,0.01"),
        "set_interactive_render_scale",
        "get_interactive_render_scale");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "page_upload_slice_bytes",
            godot::PROPERTY_HINT_RANGE,
            "256,268435456,256,or_greater"),
        "set_page_upload_slice_bytes",
        "get_page_upload_slice_bytes");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "loading_descendant_limit",
            godot::PROPERTY_HINT_RANGE,
            "1,4096,1"),
        "set_loading_descendant_limit",
        "get_loading_descendant_limit");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::BOOL,
            "enable_interactive_enhancement"),
        "set_enable_interactive_enhancement",
        "get_enable_interactive_enhancement");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "hierarchical_interactive_error_pixels",
            godot::PROPERTY_HINT_RANGE,
            "0.25,64.0,0.01"),
        "set_hierarchical_interactive_error_pixels",
        "get_hierarchical_interactive_error_pixels");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::FLOAT,
            "hierarchical_settled_error_pixels",
            godot::PROPERTY_HINT_RANGE,
            "0.1,16.0,0.01"),
        "set_hierarchical_settled_error_pixels",
        "get_hierarchical_settled_error_pixels");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "hierarchical_interactive_maximum_lod_index",
            godot::PROPERTY_HINT_RANGE,
            "0,4,1"),
        "set_hierarchical_interactive_maximum_lod_index",
        "get_hierarchical_interactive_maximum_lod_index");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "hierarchical_maximum_active_splats_per_view",
            godot::PROPERTY_HINT_RANGE,
            "1,4194304,1"),
        "set_hierarchical_maximum_active_splats_per_view",
        "get_hierarchical_maximum_active_splats_per_view");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "hierarchical_maximum_count_chunks_per_frame",
            godot::PROPERTY_HINT_RANGE,
            "1,64,1"),
        "set_hierarchical_maximum_count_chunks_per_frame",
        "get_hierarchical_maximum_count_chunks_per_frame");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "hierarchical_maximum_upgrade_chunks_per_frame",
            godot::PROPERTY_HINT_RANGE,
            "1,16,1"),
        "set_hierarchical_maximum_upgrade_chunks_per_frame",
        "get_hierarchical_maximum_upgrade_chunks_per_frame");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "hierarchical_maximum_presented_camera_age_frames",
            godot::PROPERTY_HINT_RANGE,
            "1,16,1"),
        "set_hierarchical_maximum_presented_camera_age_frames",
        "get_hierarchical_maximum_presented_camera_age_frames");
    ADD_PROPERTY(
        godot::PropertyInfo(
            godot::Variant::INT,
            "hierarchical_transition_policy",
            godot::PROPERTY_HINT_ENUM,
            "Atomic Prefix Swap"),
        "set_hierarchical_transition_policy",
        "get_hierarchical_transition_policy");

    const godot::StringName resource_mode_enum("ResourceMode");
    godot::ClassDB::bind_integer_constant(
        get_class_static(),
        resource_mode_enum,
        godot::StringName("DEVICE_BALANCED"),
        DEVICE_BALANCED);
    godot::ClassDB::bind_integer_constant(
        get_class_static(),
        resource_mode_enum,
        godot::StringName("MANUAL"),
        MANUAL);

    const godot::StringName publication_policy_enum("PublicationPolicy");
    godot::ClassDB::bind_integer_constant(
        get_class_static(),
        publication_policy_enum,
        godot::StringName("ATOMIC_SELECTED_SET"),
        ATOMIC_SELECTED_SET);
    godot::ClassDB::bind_integer_constant(
        get_class_static(),
        publication_policy_enum,
        godot::StringName("PARENT_COVERED_GROUPS"),
        PARENT_COVERED_GROUPS);
    godot::ClassDB::bind_integer_constant(
        get_class_static(),
        publication_policy_enum,
        godot::StringName("PAGE_READY_FRONTIER"),
        PAGE_READY_FRONTIER);
    godot::ClassDB::bind_integer_constant(
        get_class_static(),
        publication_policy_enum,
        godot::StringName("HIERARCHICAL_CHUNK_FRONTIER"),
        HIERARCHICAL_CHUNK_FRONTIER);

    const godot::StringName transition_policy_enum(
        "HierarchicalTransitionPolicy");
    godot::ClassDB::bind_integer_constant(
        get_class_static(),
        transition_policy_enum,
        godot::StringName("ATOMIC_PREFIX_SWAP"),
        ATOMIC_PREFIX_SWAP);
}

} // namespace gdspatial::api
