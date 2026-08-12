#pragma once

#include <gdspatial/core/spatial_ownership_registry.h>
#include <gdspatial/core/spatial_tileset_lifecycle.h>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Cesium3DTilesSelection {
class TileOcclusionRendererProxyPool;
} // namespace Cesium3DTilesSelection

namespace gdspatial {

class CesiumSelectedSetAdapter;
class SpatialBudgetCoordinator;
class SpatialGeoreference;
class SpatialTilesetWorkLedger;

// Immutable, resolved Gaussian renderer settings carried through the existing
// per-tileset feature context. Core interprets only the explicit publication
// safety policy needed by its readiness overlay; Mesh adapters ignore these
// values. Keeping the resolved values on the one Cesium tileset context avoids
// a process-global quality switch and avoids creating a second selection,
// cache, or cancellation authority.
struct SpatialGaussianRuntimeProfile final {
    static constexpr std::size_t maximum_page_size_classes = 11;

    // Publication policies approved by
    // v2 streaming-profile contract. The
    // atomic selected set remains the default v1 behavior.
    static constexpr std::int32_t publication_policy_atomic_selected_set = 0;
    static constexpr std::int32_t publication_policy_parent_covered_groups =
        1;
    static constexpr std::int32_t publication_policy_page_ready_frontier = 2;
    static constexpr std::int32_t
        publication_policy_hierarchical_chunk_frontier = 3;

    bool enabled = false;
    std::string profile_identity;
    double maximum_screen_space_error = 0.0;
    bool preload_ancestors = false;
    bool preload_siblings = false;
    // false is valid only for the v2 parent-covered-groups profile and opens
    // the bounded initial-page publication path. The v1 default stays true.
    bool forbid_holes = true;
    std::uint64_t total_device_budget_bytes = 0;
    std::uint64_t resident_bytes = 0;
    std::uint64_t staging_bytes = 0;
    std::uint64_t upload_bytes_per_frame = 0;
    std::uint64_t overlap_pairs_per_view = 0;
    std::uint64_t sort_workspace_bytes_per_view = 0;
    std::uint64_t incremental_transition_workspace_bytes_per_view = 0;
    std::uint64_t transition_reserve_limit_bytes = 0;
    std::uint64_t quarantined_bytes = 0;
    std::uint64_t maximum_page_bytes = 0;
    std::uint32_t maximum_active_views = 0;
    std::uint32_t maximum_pending_uploads = 0;
    std::uint32_t allocation_alignment_bytes = 0;
    std::array<std::uint64_t, maximum_page_size_classes>
        page_size_classes_bytes{};
    std::uint32_t page_size_class_count = 0;
    std::uint32_t external_fragmentation_ratio_limit_scaled = 0;

    // v2 fields. Every default reproduces the exact v1 behavior so a profile
    // that never touches them resolves to the v1 identity and options.
    std::int32_t publication_policy = publication_policy_atomic_selected_set;
    bool enable_frustum_culling = false;
    double culled_screen_space_error = 64.0;
    bool enforce_culled_screen_space_error = false;
    double tile_cache_unload_time_limit_seconds = 0.0;
    std::uint32_t resident_retire_grace_frames = 0;
    double internal_render_scale = 1.0;
    bool adaptive_render_scale = false;
    double adaptive_render_scale_floor = 0.5;

    // v3 fields. They are consumed only when profile_identity is v3 and the
    // publication policy is PAGE_READY_FRONTIER.
    double interactive_maximum_screen_space_error = 16.0;
    double quality_settle_delay_seconds = 0.25;
    double interactive_render_scale = 1.0;
    std::uint64_t page_upload_slice_bytes = 4ULL * 1024ULL * 1024ULL;
    std::uint32_t loading_descendant_limit = 32;
    bool enable_interactive_enhancement = false;

    // v4 fields. Consumed only by the explicitly activated hierarchical
    // chunk path; earlier profiles retain their exact data flow.
    double hierarchical_interactive_error_pixels = 16.0;
    double hierarchical_settled_error_pixels = 1.0;
    std::uint32_t hierarchical_interactive_maximum_lod_index = 1;
    std::uint32_t hierarchical_maximum_active_splats_per_view = 4'194'304;
    std::uint32_t hierarchical_maximum_count_chunks_per_frame = 4;
    std::uint32_t hierarchical_maximum_upgrade_chunks_per_frame = 2;
    std::uint32_t hierarchical_maximum_presented_camera_age_frames = 4;
    std::int32_t hierarchical_transition_policy = 0;
};

// Renderer-facing copy of the exact load-local occlusion policy. Core carries
// these immutable values without interpreting Gaussian pixels; the Gaussian
// adapter validates the approved identity before passing them to the paged
// compositor. The nonzero token is wire identity only, never a replacement
// for validating the full candidate SHA and resolved fields on the host.
struct SpatialGaussianOcclusionRuntimeProfile final {
    bool enabled = false;
    std::string profile_identity;
    std::string approved_candidate_sha256;
    std::uint32_t policy_identity_token = 0;
    std::uint32_t macro_cell_size_pixels = 0;
    float opaque_threshold = 0.0F;
    float depth_bias_view_units = 0.0F;
    float depth_epsilon_view_units = 0.0F;
    std::uint32_t maximum_result_age_presented_frames = 0;
    std::uint32_t maximum_live_proxies = 0;
    std::uint32_t maximum_queries_per_frame = 0;
    std::uint32_t maximum_pending_result_batches = 0;
    std::uint32_t maximum_main_thread_results_per_frame = 0;
    std::uint32_t maximum_internal_render_dimension = 0;
    std::uint64_t gpu_transient_bytes_max = 0;
    std::uint64_t callback_staging_bytes_max = 0;
    std::uint64_t combined_transient_bytes_max = 0;
};

// Optional, tileset-load-owned renderer evidence injected into Cesium. The
// normal path is the all-default disabled value. The approved v1 contract
// never enables delayed refinement because missing evidence must fail open.
struct SpatialTileOcclusionBinding final {
    std::shared_ptr<
        Cesium3DTilesSelection::TileOcclusionRendererProxyPool> proxy_pool;
    bool enable_occlusion_culling = false;
    bool delay_refinement_for_occlusion = false;
    SpatialGaussianOcclusionRuntimeProfile runtime_profile;

    [[nodiscard]] bool valid() const noexcept;
};

struct SpatialFeatureSceneBinding final {
    SpatialOwnerId rendering_device_owner_id = 0;
    std::int64_t scenario_id = 0;
    SpatialGeoreference* georeference = nullptr;
    std::string security_partition_id;
    // Godot ObjectID of the public tileset node. Optional for renderer-neutral
    // adapters; Gaussian requires it to parent its internal page references.
    std::uint64_t tileset_node_id = 0;
    SpatialGaussianRuntimeProfile gaussian_profile;
    SpatialTileOcclusionBinding tile_occlusion;

    [[nodiscard]] bool valid() const noexcept;
};

struct SpatialFeaturePrepareContext final {
    SpatialTilesetOwnerId tileset_owner_id = 0;
    SpatialOwnerId world_owner_id = 0;
    SpatialAdapterOwnerId composite_owner_id = 0;
    SpatialAdapterOwnerId feature_adapter_owner_id = 0;
    SpatialGeneration tileset_generation = 0;
    SpatialTilesetWorkLedger* work_ledger = nullptr;
    SpatialReadinessOverlay* readiness = nullptr;
    CesiumSelectedSetAdapter* selected_set_adapter = nullptr;
    SpatialBudgetCoordinator* budget_coordinator = nullptr;
    SpatialFeatureSceneBinding scene_binding;

    [[nodiscard]] bool valid() const noexcept;
};

struct SpatialFeatureContentEvidence final {
    std::uint64_t ticket_id = 0;
    SpatialContentOwnerTag owner;
    std::string source_uri;
    std::string converter_content_identity;
    std::string content_identity;
    std::string request_cause;
    std::string source_profile;
    std::string normalizer_profile;
    std::string bridge_profile;
    std::string failure_stage;
    std::uint64_t source_io_count = 0;
    std::uint64_t converter_decode_count = 0;
    std::uint64_t load_prepare_count = 0;
    std::uint64_t main_prepare_count = 0;
    std::uint64_t upload_count = 0;
    SpatialGeneration selection_generation = 0;
    bool selected = false;
    bool prefetched = false;
    bool decoded = false;
    bool ready = false;
    bool resident = false;
    bool retiring = false;
    bool cancelled = false;
    bool failed = false;
    bool budget_denied = false;
    bool stale_completion_suppressed = false;
};

struct SpatialFeaturePrepareSnapshot final {
    SpatialAdapterOwnerId feature_adapter_owner_id = 0;
    bool context_bound = false;
    bool accepting_work = false;
    bool safe_to_release = true;
    std::uint64_t load_thread_calls = 0;
    std::uint64_t main_thread_calls = 0;
    std::uint64_t free_calls = 0;
    std::uint64_t live_renderer_resources = 0;
    std::uint64_t pending_render_retirements = 0;
    std::uint64_t geometry_bytes = 0;
    std::uint64_t index_bytes = 0;
    std::uint64_t material_metadata_bytes = 0;
    std::uint64_t decoded_texture_bytes = 0;
    std::uint64_t cpu_bytes = 0;
    std::uint64_t gpu_bytes = 0;
    std::uint64_t staging_bytes = 0;
    std::uint64_t transition_bytes = 0;
    std::uint64_t staging_high_water_lease_count = 0;
    std::uint64_t staging_high_water_lease_segment_count = 0;
    std::uint64_t transition_selected_set_lease_count = 0;
    SpatialGeneration transition_selected_set_generation = 0;
    std::uint64_t temporary_peak_bytes = 0;
    std::uint64_t shared_gpu_bytes = 0;
    std::uint64_t pending_retirement_bytes = 0;
    std::uint64_t cache_builds = 0;
    std::uint64_t cache_hits = 0;
    std::uint64_t cache_live_entries = 0;
    std::uint64_t ready_publications = 0;
    std::uint64_t budget_denials = 0;
    std::uint64_t manager_selected_set_failures = 0;
    std::uint64_t request_budget_denials = 0;
    std::uint64_t decode_budget_denials = 0;
    std::uint64_t predecode_profile_rejections = 0;
    std::uint64_t predecode_budget_claims = 0;
    std::uint64_t pending_predecode_budget_leases = 0;
    std::uint64_t request_concurrency_current = 0;
    std::uint64_t request_concurrency_peak = 0;
    std::uint64_t hierarchical_range_requests_started = 0;
    std::uint64_t hierarchical_range_requests_completed = 0;
    std::uint64_t hierarchical_range_requests_failed = 0;
    std::uint64_t hierarchical_range_stale_completions = 0;
    std::uint64_t hierarchical_range_concurrency_current = 0;
    std::uint64_t hierarchical_range_concurrency_peak = 0;
    std::uint64_t hierarchical_range_bytes_current = 0;
    std::uint64_t hierarchical_range_bytes_peak = 0;
    std::uint64_t hierarchical_active_chunks = 0;
    std::uint64_t hierarchical_active_splats = 0;
    std::uint64_t hierarchical_refinement_plans = 0;
    std::uint64_t hierarchical_swap_submissions = 0;
    std::uint64_t hierarchical_swap_commits = 0;
    std::uint64_t hierarchical_swap_rollbacks = 0;
    std::uint64_t hierarchical_pair_denials = 0;
    std::uint64_t hierarchical_refinement_budget_denials = 0;
    double hierarchical_pair_estimate_multiplier = 0.0;
    std::uint64_t core_physical_gpu_peak_bytes = 0;
    std::uint64_t core_staging_peak_bytes = 0;
    std::uint64_t core_decoded_cpu_peak_bytes = 0;
    std::uint64_t core_transition_peak_bytes = 0;
    std::uint64_t configured_device_gpu_bytes = 0;
    std::uint64_t configured_device_staging_bytes = 0;
    std::uint64_t configured_world_decoded_bytes = 0;
    std::uint64_t configured_world_transition_bytes = 0;
    std::uint64_t configured_view_workspace_bytes = 0;
    std::uint64_t configured_cesium_cached_bytes = 0;
    std::uint32_t configured_simultaneous_tile_loads = 0;
    std::uint64_t last_worker_prepare_us = 0;
    std::uint64_t max_worker_prepare_us = 0;
    std::uint64_t total_worker_prepare_us = 0;
    std::uint64_t last_main_prepare_us = 0;
    std::uint64_t max_main_prepare_us = 0;
    std::uint64_t total_main_prepare_us = 0;
    std::uint64_t last_upload_completion_us = 0;
    std::uint64_t max_upload_completion_us = 0;
    std::uint64_t total_upload_completion_us = 0;
    std::uint64_t last_cleanup_us = 0;
    std::uint64_t max_cleanup_us = 0;
    std::uint64_t total_cleanup_us = 0;
    std::string feature_contract_id;
    std::string source_profile;
    std::string normalizer_profile;
    std::string bridge_profile;
    SpatialGeneration tileset_generation = 0;
    SpatialGeneration selection_generation = 0;
    std::uint64_t root_requests = 0;
    std::uint64_t root_normalization_failures = 0;
    std::uint64_t content_requests = 0;
    std::uint64_t content_io_started = 0;
    std::uint64_t successful_content_io = 0;
    std::uint64_t rejected_before_io = 0;
    std::uint64_t duplicate_content_requests = 0;
    std::uint64_t converter_invocations = 0;
    std::uint64_t converter_successes = 0;
    std::vector<std::string> approved_content;
    std::vector<std::string> selected_content;
    std::vector<std::string> prefetch_content;
    std::vector<std::string> eligible_content;
    std::vector<std::string> requested_content;
    std::vector<std::string> decoded_content;
    std::vector<std::string> ready_content;
    std::vector<std::string> resident_content;
    std::vector<std::string> retiring_content;
    std::vector<SpatialFeatureContentEvidence> content_evidence;
    bool selected_set_content_failure_latched = false;
    // v2 PARENT_COVERED_GROUPS diagnostics (design decision 5). All
    // zero/empty on the v1 atomic path.
    std::uint64_t group_publication_commits = 0;
    std::uint64_t group_publication_failures = 0;
    std::uint64_t group_active_cover_count = 0;
    std::uint64_t group_transition_lease_count = 0;
    std::vector<std::string> publication_groups;
};

struct SpatialFeaturePrepareAdapterIdentity final {
    std::string_view id;
    bool public_classdb_api;
    bool renderer_neutral_interface;
    bool default_feature_registration;
    bool owns_payloads;
    bool consumes_instance_work_ledger;
    bool consumes_device_budget_domain;
};

[[nodiscard]] const SpatialFeaturePrepareAdapterIdentity&
spatial_feature_prepare_adapter_identity() noexcept;

} // namespace gdspatial
