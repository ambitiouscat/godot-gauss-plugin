@tool
extends RefCounted
class_name GaussianPagedGpuStateCache

const RenderingDeviceContext := preload("res://addons/gdgs/runtime/render/gaussian_rendering_device_context.gd")
const Capacity := preload("res://addons/gdgs/runtime/render/gaussian_paged_projection_capacity.gd")

const FLOATS_PER_SPLAT := 60
const COMPACT_BASE_FLOATS_PER_SPLAT := 16
const FLOATS_PER_CULLED_SPLAT := 16
const BYTES_PER_FLOAT := 4
const PROJECTION_UNIFORM_BYTES := 40 * BYTES_PER_FLOAT
const PREFIX_CONSTANTS_BYTES := 8 * BYTES_PER_FLOAT
const INSTANCE_TRANSFORM_BYTES := 16 * BYTES_PER_FLOAT
const CULLED_SPLAT_BYTES := FLOATS_PER_CULLED_SPLAT * BYTES_PER_FLOAT
const TILE_SPLAT_POSITION_BYTES := 4 * BYTES_PER_FLOAT
# The paged path uses an RGBA16F colour/alpha target plus an R32F depth
# target. The legacy renderer deliberately keeps its existing RGBA32F target.
# Keeping the formats distinct avoids changing standalone output while making
# the frozen 512 MiB per-view contract compatible with its required 8K row.
const COLOR_TARGET_BYTES_PER_PIXEL := 4 * 2
const DEPTH_TARGET_BYTES_PER_PIXEL := BYTES_PER_FLOAT
const RENDER_TARGET_BYTES_PER_PIXEL := (
	COLOR_TARGET_BYTES_PER_PIXEL + DEPTH_TARGET_BYTES_PER_PIXEL
)
# One complete target remains visible while up to two frame-owned async
# telemetry copies resolve. Additional targets are admitted only from real
# post-layout budget headroom; this is a bounded publication topology, not an
# LOD or model-size policy.
const MAX_RENDER_TARGET_COUNT := 3
const TRANSITION_METADATA_BYTES := 32
# The active-view ceiling is deliberately NOT a constant here. It is derived
# from the approved native budget (`configured_maximum_active_views`) so the
# contract stays the single authority; re-declaring it locally is what let the
# gate drift to 4 while the approved value was 2.
const NATIVE_RUNTIME_SINGLETON := &"GDSpatialGaussianRuntimeInternal"
const NATIVE_DEVICE_IDENTITY := "GodotRenderingServer.main"
const OCCLUSION_PROFILE_IDENTITY := (
	"gdspatial.gaussian.occlusion_profile.v1"
)
const OCCLUSION_APPROVED_CANDIDATE_SHA256 := (
	"787c3d221bebe04af4cd1ccc8a4f7b76cf2e87c68bcbc9ab7804862761563059"
)
const OCCLUSION_MACRO_CELL_SIZE := 16
const OCCLUSION_MACRO_CELL_BYTES := 16
const OCCLUSION_MAXIMUM_LIVE_PROXIES := 4096
const OCCLUSION_MAXIMUM_QUERIES := 256
const OCCLUSION_MAXIMUM_PENDING_BATCHES := 2
const OCCLUSION_MAXIMUM_MAIN_RESULTS := 256
const OCCLUSION_MAXIMUM_INTERNAL_DIMENSION := 4096
const OCCLUSION_QUERY_RECORD_BYTES := 88
const OCCLUSION_RESULT_HEADER_BYTES := 64
const OCCLUSION_RESULT_RECORD_BYTES := 80
const OCCLUSION_QUERY_PUSH_CONSTANT_BYTES := 64
const OCCLUSION_GPU_TRANSIENT_BYTES_MAX := 3_231_872
const OCCLUSION_CALLBACK_STAGING_BYTES_MAX := 41_088
const OCCLUSION_COMBINED_TRANSIENT_BYTES_MAX := 3_272_960
const OCCLUSION_MAXIMUM_WIRE_TOKEN := 4_294_967_294
const PAGE_EMPTY := "empty"
const PAGE_UPLOADING := "uploading"
const PAGE_READY := "ready"
const PAGE_LAYOUT_LEGACY := 1
const PAGE_LAYOUT_COMPACT_BASE := 2
const PAGE_LAYOUT_COMPACT_ENHANCEMENT := 3
const PAGE_SHADER_LEGACY := 1
const PAGE_SHADER_COMPACT := 2
const FRONTIER_SNAPSHOT_SCHEMA := (
	"gdspatial.gaussian.frontier_snapshot.v1"
)
const UPLOAD_PRIORITY_CURRENT_BASE := "current_frontier_missing_base"
const UPLOAD_PRIORITY_REPLACEMENT_BASE := "covered_replacement_base"
const UPLOAD_PRIORITY_CURRENT_ENHANCEMENT := (
	"current_frontier_enhancement"
)
const UPLOAD_PRIORITY_PRELOAD := "approved_ancestor_preload"
const UPLOAD_PRIORITY_TIERS := [
	UPLOAD_PRIORITY_CURRENT_BASE,
	UPLOAD_PRIORITY_REPLACEMENT_BASE,
	UPLOAD_PRIORITY_CURRENT_ENHANCEMENT,
	UPLOAD_PRIORITY_PRELOAD,
]

const SHADER_PROJECTION := "res://addons/gdgs/runtime/render/shaders/compute/gsplat_paged_projection.glsl"
const SHADER_PROJECTION_COMPACT := "res://addons/gdgs/runtime/render/shaders/compute/gsplat_paged_projection_compact.glsl"
const SHADER_PREFIX_BLOCKS := "res://addons/gdgs/runtime/render/shaders/compute/gsplat_prefix_blocks.glsl"
const SHADER_PREFIX_BLOCK_SUMS := "res://addons/gdgs/runtime/render/shaders/compute/gsplat_paged_prefix_block_sums.glsl"
const SHADER_PAGE_PREFIX_BLOCK_SUMS := "res://addons/gdgs/runtime/render/shaders/compute/gsplat_page_prefix_block_sums.glsl"
const SHADER_GROUP_COMPLETE := "res://addons/gdgs/runtime/render/shaders/compute/gsplat_paged_group_complete.glsl"
const SHADER_ADMISSION := "res://addons/gdgs/runtime/render/shaders/compute/gsplat_paged_admission.glsl"
const SHADER_EMIT := "res://addons/gdgs/runtime/render/shaders/compute/gsplat_paged_emit.glsl"
const SHADER_PAGE_EMIT := "res://addons/gdgs/runtime/render/shaders/compute/gsplat_page_emit.glsl"
const SHADER_RADIX_UPSWEEP := "res://addons/gdgs/runtime/render/shaders/compute/radix_sort_paged_upsweep.glsl"
const SHADER_RADIX_SPINE := "res://addons/gdgs/runtime/render/shaders/compute/radix_sort_paged_spine.glsl"
const SHADER_RADIX_DOWNSWEEP := "res://addons/gdgs/runtime/render/shaders/compute/radix_sort_paged_downsweep.glsl"
const SHADER_PAGE_RADIX_UPSWEEP := "res://addons/gdgs/runtime/render/shaders/compute/radix_sort_page_upsweep.glsl"
const SHADER_PAGE_RADIX_DOWNSWEEP := "res://addons/gdgs/runtime/render/shaders/compute/radix_sort_page_downsweep.glsl"
const SHADER_BOUNDARIES := "res://addons/gdgs/runtime/render/shaders/compute/gsplat_paged_boundaries.glsl"
const SHADER_RENDER := "res://addons/gdgs/runtime/render/shaders/compute/gsplat_paged_render.glsl"
const SHADER_PAGE_COMPACT_RANGES := "res://addons/gdgs/runtime/render/shaders/compute/gsplat_page_compact_ranges.glsl"
const SHADER_PAGE_TILE_KWAY := "res://addons/gdgs/runtime/render/shaders/compute/gsplat_page_tile_kway.glsl"
const SHADER_OCCLUSION_QUERY := "res://addons/gdgs/runtime/render/shaders/compute/gsplat_occlusion_macro_grid_query.glsl"

class PageState:
	extends RefCounted

	var page_id := 0
	var content_identity := ""
	var content_hash := ""
	var point_count := 0
	var layout_version := PAGE_LAYOUT_LEGACY
	var shader_version := PAGE_SHADER_LEGACY
	var sh_degree := 0
	var unaligned_bytes := 0
	var class_bytes := 0
	var payload := PackedByteArray()
	var payload_source: Resource
	var descriptor
	var generation := 0
	var state := PAGE_EMPTY
	var upload_id := ""
	var uploaded_bytes := 0
	var final_submission_id := 0
	var desired_upload_priority_tier := UPLOAD_PRIORITY_PRELOAD
	var desired_upload_priority_generation := 0
	var applied_upload_priority_tier := UPLOAD_PRIORITY_PRELOAD
	var applied_upload_priority_generation := 0
	var readiness_recorded := false
	var proof_scheduled := false
	var proof_scheduled_frame := -1
	var ready_frame := -1
	var completion_liveness_marker_scheduled := false
	var enhancement_candidate: Dictionary = {}
	var enhancement

class ViewState:
	extends RefCounted

	var view_identity := ""
	var view_group_identity := 0
	var view_generation := 0
	var registry_revision := 0
	var selection_generation := 0
	var selection_signature := ""
	var texture_size := Vector2i.ONE
	var tile_dims := Vector2i.ONE
	var logical_point_count := 0
	var scratch_point_capacity := 0
	var render_batch_count := 0
	var raster_reference_count := 0
	var behind_camera_culled_reference_count := 0
	var raster_point_count := 0
	var active_references: Array[Dictionary] = []
	var context
	var shaders: Dictionary = {}
	var pipelines: Dictionary = {}
	var descriptors: Dictionary = {}
	var projection_sets: Dictionary = {}
	var projection_shader_names: Dictionary = {}
	var projection_sh_degrees: Dictionary = {}
	var projection_pipelines: Array[Callable] = []
	var page_tile_compositor_enabled := false
	var occlusion_summary_enabled := false
	var occlusion_summary_grid := Vector2i.ZERO
	var occlusion_summary_bytes := 0
	var occlusion_opaque_threshold := 0.0
	var occlusion_tileset_node_id := 0
	var occlusion_tileset_generation := 0
	var occlusion_policy_identity := 0
	# Each entry owns one query/result/uniform-set tuple until the async
	# result callback proves the GPU has stopped referencing it.
	var occlusion_query_readbacks: Dictionary = {}
	var occlusion_query_submission_count := 0
	var occlusion_query_completion_count := 0
	var occlusion_query_failure_count := 0
	var maximum_pending_occlusion_query_count := 0
	var workspace_layout: Dictionary = {}
	var accounted_workspace_bytes := 0
	var workspace_accounting: Dictionary = {}
	var camera_projection: Projection
	var camera_view: Projection
	var camera_matrices := PackedByteArray()
	var camera_world_position := Vector3.ZERO
	var depth_capture_alpha := 0.5
	var committed := false
	var has_complete_submission := false
	var speculative_render_target_enabled := false
	var render_target_count := 1
	var visible_render_target_index := 0
	var speculative_submission_count := 0
	var speculative_publication_count := 0
	var speculative_rejection_count := 0
	var last_published_group_serial := 0
	var last_published_camera_frame := -1
	var last_published_gpu_completion_token := 0
	var next_gpu_completion_token := 1
	var last_speculative_submission_serial := 0
	var maximum_publication_serial_lag := 0
	var maximum_pending_readback_count := 0
	var last_admission: Dictionary = {}
	var last_error: Dictionary = {}
	var group_next_serial := 1
	var group_active_serial := 0
	# The active submission generation is immutable even when v3 reuses the
	# same view workspace while the live camera advances to a newer generation.
	var group_active_view_generation := 0
	var group_active_frontier_payload_epoch := 0
	var group_active_selection_generation := 0
	var group_active_camera_frame := -1
	var group_expected_batch_count := 0
	var group_readback_pending := false
	var group_readback_serial := 0
	var group_readback_view_generation := 0
	var group_readback_expected_batch_count := 0
	var group_readback_camera_projection: Projection
	var group_readback_camera_view: Projection
	var group_readback_camera_world_position := Vector3.ZERO
	var group_readback_depth_capture_alpha := 0.5
	var group_readback_render_target_index := -1
	# Each entry owns immutable metadata for one frame-owned asynchronous
	# staging copy. The legacy scalar fields above mirror the oldest entry for
	# diagnostics and compatibility; they are not the ownership authority.
	var group_readbacks: Dictionary = {}
	var group_last_result: Dictionary = {}
	# Persistent diagnostic copy of the newest completed admission. Unlike
	# group_last_result, consumers do not clear it after handling the result.
	var last_group_completion_result: Dictionary = {}
	var group_cleanup_deferred := false
	# An uncommitted view builds one immutable candidate group over multiple
	# compositor calls. The renderer freezes the candidate camera for pixel
	# consistency and always freezes the selection identity. Hole-tolerant v2
	# may finish that camera snapshot while the live camera keeps moving.
	var candidate_build_phase := "idle"
	var candidate_build_batches: Array[Dictionary] = []
	var candidate_build_batch_index := 0
	var candidate_build_group_serial := 0
	var candidate_build_time_seconds := 0.0
	var candidate_build_camera_projection: Projection
	var candidate_build_camera_view: Projection
	var candidate_build_camera_matrices := PackedByteArray()
	var candidate_build_camera_world_position := Vector3.ZERO
	var candidate_build_depth_capture_alpha := 0.5
	var candidate_build_view_generation := 0
	var candidate_build_registry_revision := 0
	var candidate_build_selection_generation := 0
	var candidate_build_selection_signature := ""
	var candidate_build_frontier_payload_epoch := 0
	var candidate_build_frontier_selection_generation := 0
	var candidate_build_restart_required := false
	var candidate_build_completed_phase_units := 0
	var candidate_build_restart_count := 0
	var candidate_fallback_refresh_submitted := false
	var candidate_fallback_refresh_view_generation := 0
	var candidate_build_render_target_index := -1
	# A committed fallback is reusable only when its last complete texture was
	# rendered from the exact current camera/depth input.
	var last_complete_camera_valid := false
	var last_complete_camera_projection: Projection
	var last_complete_camera_view: Projection
	var last_complete_camera_world_position := Vector3.ZERO
	var last_complete_depth_capture_alpha := 0.5
	var last_complete_frontier_payload_epoch := 0
	var last_complete_selection_generation := 0

class TransitionState:
	extends RefCounted

	var identity := ""
	var view_identity := ""
	var registry_revision := 0
	var view_generation := 0
	var texture_size := Vector2i.ONE
	var selection_generation := 0
	var selection_signature := ""
	var stage := ""
	var outgoing_page_ids: Dictionary = {}
	var incoming_page_ids: Dictionary = {}
	var newly_admitted_page_ids: Dictionary = {}
	var retirement_keys: Dictionary = {}
	var measurement: Dictionary = {}
	var reservation: Dictionary = {}
	var reservation_native_before: Dictionary = {}
	var reservation_native_after: Dictionary = {}
	var pre_switch: Dictionary = {}
	var frame_boundary: Dictionary = {}
	var retirement: Dictionary = {}
	var retirement_errors: Array[Dictionary] = []
	var retirement_capacity_deferral_count := 0
	var last_retirement_capacity_deferral: Dictionary = {}
	var cancellation: Dictionary = {}

class QualityState:
	extends RefCounted

	var initialized := false
	var camera_transform := Transform3D.IDENTITY
	var camera_projection: Projection
	var physical_size := Vector2i.ONE
	var last_change_msec := 0
	var camera_generation := 0

var _native_runtime: Object
var _native_configured := false
var _streaming_profile: Dictionary = {}
var _v2_policy: Dictionary = {}
var _v3_policy: Dictionary = {}
var _v4_policy: Dictionary = {}
var _occlusion_profile: Dictionary = {}
var _page_descriptor_context
var _pages: Dictionary = {}
var _retiring_pages: Dictionary = {}
var _views: Dictionary = {}
var _candidate_views: Dictionary = {}
var _workspace_budget_bytes := Capacity.DEFAULT_WORKSPACE_BUDGET_BYTES
var _workspace_budget_explicit := false
# Per-view admission ceilings derived from the approved native budget rather
# than re-declared here. Zero means "not yet derived"; every gate that uses
# them fails closed in that state.
var _configured_maximum_active_views := 0
var _configured_sort_workspace_bytes_per_view := 0
var _configured_overlap_pairs_per_view := 0
var _configured_maximum_pending_uploads := 1
var _native_last_upload_frame := -1
var _native_last_upload_frame_bytes := 0
var _upload_scheduler_telemetry: Dictionary = {}
var _frontier_snapshot: Dictionary = {}
var _frontier_payload_epoch := 0
var _latest_telemetry: Dictionary = {}
var _atomic_group_rejection_count := 0
var _retained_submission_count := 0
var _transition: TransitionState
var _last_transition_snapshot: Dictionary = {}
var _transition_reservation_count := 0
var _transition_commit_count := 0
var _transition_completion_count := 0
var _transition_cancellation_count := 0
var _transition_failure_count := 0
var _failed_selections: Dictionary = {}
var _last_error: Dictionary = {}
var _deferred_view_cleanup: Dictionary = {}
var _quality_views: Dictionary = {}
var _occlusion_view_group_tokens: Dictionary = {}
var _occlusion_next_view_group_token := 1
var _group_shutdown_flush_active := false
var _shutting_down := false

func advance_resident_pages(candidates: Array) -> Error:
	var validated := _validate_candidates(candidates)
	if not bool(validated.get("valid", false)):
		return _record_error(
			String(validated.get("error_id", "GDGS_PAGED_PAGE_INVALID")),
			"advance_resident_pages",
			validated
		)
	if candidates.is_empty():
		_poll_native_runtime()
		return OK
	var runtime_error := _ensure_native_runtime()
	if runtime_error != OK:
		return runtime_error
	_poll_native_runtime()

	# Prepared Cesium content becomes a bounded GPU-cache candidate before it
	# is selected for display. This keeps resident preparation separate from
	# the later atomic REPLACE switch: maximum_pending_uploads still bounds
	# staging concurrency, while a selected set may contain any budget-fitting
	# number of already-ready pages.
	var waiting_for_retirement := false
	var page_ready_frontier := is_page_ready_frontier_enabled()
	var page_local_failure := OK
	var page_local_failure_detail: Dictionary = {}
	var maximum_live_uploads := (
		_configured_maximum_pending_uploads
		if page_ready_frontier
		else 1
	)
	var live_uploads := _uploading_base_page_count()
	if live_uploads < maximum_live_uploads:
		for candidate_value: Variant in candidates:
			var candidate: Dictionary = candidate_value
			var page_id := int(candidate["page_id"])
			var existing: PageState = _pages.get(page_id, null)
			if (
				existing != null
				and existing.content_hash
					== String(candidate["content_hash"])
			):
				continue
			if existing != null:
				return _record_error(
					"GDGS_PAGE_IDENTITY_CONFLICT",
					"advance_resident_pages",
					candidate
				)
			if _candidate_is_retiring(candidate):
				waiting_for_retirement = true
				continue
			var definition: Dictionary = {
				"content_identity": candidate["content_identity"],
				"content_hash": candidate["content_hash"],
				"layout_version": candidate["layout_version"],
				"shader_version": candidate["shader_version"],
				"unaligned_bytes": candidate["unaligned_bytes"]
			}
			var preflight: Dictionary = _native_runtime.call(
				&"preflight_page_group",
				[definition]
			)
			if not bool(preflight.get("accepted", false)):
				var preflight_error := _record_error(
					String(
						preflight.get(
							"status",
							"GDGS_PAGE_PREFLIGHT_FAILED"
						)
					),
					"advance_page_preflight",
					{
						"candidate": candidate,
						"preflight": preflight
					}
				)
				if page_ready_frontier:
					if page_local_failure == OK:
						page_local_failure = preflight_error
						page_local_failure_detail = (
							_last_error.duplicate(true)
						)
					continue
				return preflight_error
			var admission_error := _admit_page(candidate)
			if admission_error != OK:
				if page_ready_frontier:
					if page_local_failure == OK:
						page_local_failure = admission_error
						page_local_failure_detail = (
							_last_error.duplicate(true)
						)
					continue
				return admission_error
			live_uploads += 1
			if live_uploads >= maximum_live_uploads:
				break

	var upload_error := _pump_uploads()
	if upload_error != OK and upload_error != ERR_BUSY:
		return upload_error
	_poll_native_runtime()
	var completion_error := _ensure_submitted_candidate_completion(
		candidates
	)
	if completion_error != OK:
		return completion_error
	if page_local_failure != OK:
		_last_error = page_local_failure_detail
		return page_local_failure
	return ERR_BUSY if (
		_candidate_bases_pending(candidates)
		or waiting_for_retirement
	) else OK

func resident_pages_ready(candidates: Array) -> bool:
	var validated := _validate_candidates(candidates)
	if not bool(validated.get("valid", false)):
		return false
	for candidate_value: Variant in candidates:
		var candidate: Dictionary = candidate_value
		var page: PageState = _pages.get(
			int(candidate["page_id"]),
			null
		)
		if (
			page == null
			or page.content_hash
				!= String(candidate["content_hash"])
			or page.state != PAGE_READY
		):
			return false
	return true

func ensure_resident_pages(candidates: Array) -> Error:
	var validated := _validate_candidates(candidates)
	if not bool(validated.get("valid", false)):
		return _record_error(
			String(validated.get("error_id", "GDGS_PAGED_PAGE_INVALID")),
			"validate_candidates",
			validated
		)
	if candidates.is_empty():
		_poll_native_runtime()
		return OK
	var candidate_by_id: Dictionary = validated["candidate_by_id"]
	var runtime_error := _ensure_native_runtime()
	if runtime_error != OK:
		return runtime_error
	_poll_native_runtime()

	var incoming_candidates: Array[Dictionary] = []
	for candidate_value: Variant in candidates:
		var candidate: Dictionary = candidate_value
		var page_id := int(candidate["page_id"])
		var existing: PageState = _pages.get(page_id, null)
		if (
			existing != null
			and existing.content_hash
				== String(candidate["content_hash"])
		):
			continue
		if existing != null:
			return _record_error(
				"GDGS_PAGE_IDENTITY_CONFLICT",
				"ensure_resident_pages",
				candidate
			)
		incoming_candidates.push_back(candidate)
	if (
		not incoming_candidates.is_empty()
		and not is_page_ready_frontier_enabled()
	):
		var preflight_definitions: Array[Dictionary] = []
		for candidate: Dictionary in incoming_candidates:
			preflight_definitions.push_back({
				"content_identity": candidate["content_identity"],
				"content_hash": candidate["content_hash"],
				"layout_version": candidate["layout_version"],
				"shader_version": candidate["shader_version"],
				"unaligned_bytes": candidate["unaligned_bytes"]
			})
		var preflight: Dictionary = _native_runtime.call(
			&"preflight_page_group",
			preflight_definitions
		)
		if not bool(preflight.get("accepted", false)):
			return _record_error(
				String(
					preflight.get(
						"status",
						"GDGS_PAGE_GROUP_PREFLIGHT_FAILED"
					)
				),
				"preflight_page_group",
				preflight
			)

	# v1/v2 retain the one-live-upload atomic replacement path. The approved
	# v3 profile instead fills the native fair queue up to its configured
	# pending-owner bound; begin_upload_frame still enforces the aggregate and
	# per-page slice limits.
	var maximum_live_uploads := (
		_configured_maximum_pending_uploads
		if is_page_ready_frontier_enabled()
		else 1
	)
	var live_uploads := _uploading_base_page_count()
	var newly_admitted: Array[PageState] = []
	if live_uploads < maximum_live_uploads:
		for candidate_value: Variant in incoming_candidates:
			var candidate: Dictionary = candidate_value
			if _candidate_is_retiring(candidate):
				continue
			if is_page_ready_frontier_enabled():
				var definition := {
					"content_identity": candidate["content_identity"],
					"content_hash": candidate["content_hash"],
					"layout_version": candidate["layout_version"],
					"shader_version": candidate["shader_version"],
					"unaligned_bytes": candidate["unaligned_bytes"]
				}
				var page_preflight: Dictionary = _native_runtime.call(
					&"preflight_page_group",
					[definition]
				)
				if not bool(page_preflight.get("accepted", false)):
					continue
			var admission_error := _admit_page(candidate)
			if admission_error != OK:
				_rollback_unsubmitted_pages(newly_admitted)
				return admission_error
			var admitted_page: PageState = _pages.get(
				int(candidate["page_id"]),
				null
			)
			if admitted_page != null:
				newly_admitted.push_back(admitted_page)
			live_uploads += 1
			if live_uploads >= maximum_live_uploads:
				break

	var upload_error := _pump_uploads()
	if upload_error != OK and upload_error != ERR_BUSY:
		return upload_error
	_poll_native_runtime()
	for page_id: Variant in candidate_by_id:
		var page: PageState = _pages.get(page_id, null)
		if page == null or page.state != PAGE_READY:
			return ERR_BUSY
	return OK

func advance_selected_enhancement_planes(
	view_identity: String,
	candidates: Array
) -> Error:
	# Enhancement is optional quality work. It is admitted only for the
	# current visible frontier after the camera settles; physical candidates
	# and off-screen preloads must never consume enhancement bandwidth.
	if not _view_enhancement_enabled(view_identity):
		return OK
	var validated := _validate_candidates(candidates)
	if not bool(validated.get("valid", false)):
		return _record_error(
			String(validated.get("error_id", "GDGS_PAGED_PAGE_INVALID")),
			"advance_selected_enhancement_planes",
			validated
		)
	var runtime_error := _ensure_native_runtime()
	if runtime_error != OK:
		return runtime_error
	_poll_native_runtime()
	var enhancement_error := _advance_enhancement_planes(candidates)
	if enhancement_error != OK and enhancement_error != ERR_BUSY:
		return enhancement_error
	var upload_error := _pump_uploads()
	if upload_error != OK and upload_error != ERR_BUSY:
		return upload_error
	_poll_native_runtime()
	return (
		ERR_BUSY
		if _candidate_enhancements_pending(candidates)
		else OK
	)

func prepare_selected_set_transition(
	active_list: Dictionary,
	candidates: Array,
	texture_size: Vector2i
) -> Dictionary:
	if not bool(active_list.get("accepted", false)):
		return _transition_rejection(
			"GDGS_TRANSITION_ACTIVE_SET_INVALID",
			active_list
		)
	if texture_size.x <= 0 or texture_size.y <= 0:
		return _transition_rejection(
			"GDGS_PAGED_VIEW_INVALID",
			{
				"view_identity": String(
					active_list.get("view_identity", "")
				),
				"texture_size": texture_size
			}
		)
	var validated := _validate_candidates(candidates)
	if not bool(validated.get("valid", false)):
		return _transition_rejection(
			String(validated.get("error_id", "GDGS_PAGED_PAGE_INVALID")),
			validated
		)
	var selected := _selected_candidates(
		active_list,
		validated["candidate_by_id"]
	)
	if not bool(selected.get("accepted", false)):
		return selected
	var selected_candidates: Array = selected["candidates"]
	var view_identity := String(active_list.get("view_identity", ""))
	var selection_generation := _active_selection_generation(active_list)
	var hole_tolerant_progress := (
		is_hole_tolerant_candidate_progress_enabled()
	)
	var selection_signature := _active_selection_signature(
		active_list,
		not hole_tolerant_progress
	)
	var committed: ViewState = _views.get(view_identity, null)
	if _native_runtime != null and is_instance_valid(_native_runtime):
		_poll_native_runtime()
	var stable_failure: Dictionary = _failed_selections.get(
		view_identity,
		{}
	)
	if not stable_failure.is_empty():
		var retry_key_matches := false
		if hole_tolerant_progress:
			var active_retry_key := (
				_selected_set_pair_capacity_retry_key(
					active_list,
					texture_size,
					selection_signature
				)
			)
			retry_key_matches = _stable_failure_retry_key_matches(
				stable_failure.get("retry_key", {}) as Dictionary,
				active_retry_key
			)
		var same_view_failure: bool = (
			int(stable_failure.get("view_generation", 0))
				== int(active_list.get("view_generation", 0))
			and stable_failure.get("texture_size", Vector2i.ZERO)
				== texture_size
		)
		var exact_failed_selection: bool = retry_key_matches or (
			same_view_failure
			and String(stable_failure.get("selection_signature", ""))
				== selection_signature
			and (
				hole_tolerant_progress
				or int(
					stable_failure.get("selection_generation", 0)
				) == selection_generation
			)
		)
		var next_page_ids := _page_ids_from_references(
			active_list.get("active_references", [])
		)
		var failed_page_ids: Dictionary = stable_failure.get(
			"failed_page_ids",
			{}
		)
		var surviving_failed_subset: bool = (
			same_view_failure
			and not next_page_ids.is_empty()
			and next_page_ids.size() < failed_page_ids.size()
			and _page_set_is_subset(next_page_ids, failed_page_ids)
		)
		if exact_failed_selection or surviving_failed_subset:
			_last_error = (
				stable_failure.get("error", {}) as Dictionary
			).duplicate(true)
			if surviving_failed_subset:
				_last_error["surviving_failed_subset"] = true
				_last_error["surviving_page_ids"] = (
					next_page_ids.duplicate(true)
				)
			return {
				"accepted": false,
				"error_id": String(
					_last_error.get(
						"error_id",
						"GDGS_TRANSITION_MEMBER_FAILED"
					)
				),
				"detail": _last_error.duplicate(true),
				"stable_failure": true
			}
		_failed_selections.erase(view_identity)

	if (
		_transition != null
		and _transition.view_identity == view_identity
		and _transition.selection_signature == selection_signature
		and (
			hole_tolerant_progress
			or _transition.registry_revision
				== int(active_list.get("registry_revision", 0))
		)
		and _transition.view_generation
			== int(active_list.get("view_generation", 0))
		and _transition.texture_size == texture_size
	):
		if _transition.stage == "post_switch":
			# The incoming set is already the committed view. Its outgoing
			# pages are only waiting for completion-safe retirement, so the
			# renderer must keep drawing the committed view and poll native
			# completions instead of attempting a second pre-switch commit.
			return {
				"accepted": false,
				"pending": true,
				"error_id": "GDGS_TRANSITION_RETIREMENT_PENDING",
				"detail": _transition_snapshot(_transition)
			}
		return {
			"accepted": true,
			"candidates": selected_candidates,
			"transition_identity": _transition.identity,
			"transition_stage": _transition.stage
		}
	# Keep the old first-content transition alive while its completed subset
	# is waiting for GPU admission readback. Cancelling it here would discard
	# the first ready page whenever a sibling joins the frontier one frame
	# later, and repeated arrivals could starve initial visibility entirely.
	if (
		is_page_ready_frontier_enabled()
		and committed == null
		and _transition != null
		and _transition.view_identity == view_identity
		and _transition.stage != "post_switch"
	):
		var pending_candidate: ViewState = _candidate_views.get(
			view_identity,
			null
		)
		if (
			pending_candidate != null
			and pending_candidate.group_readback_pending
			and candidate_is_stable_subset_of_active_frontier(
				pending_candidate,
				active_list,
				texture_size
			)
		):
			return {
				"accepted": false,
				"pending": true,
				"error_id":
					"GDGS_GROUP_ADMISSION_SUPERSEDE_PENDING",
				"detail": {
					"view_identity": view_identity,
					"pending_submission_serial":
						pending_candidate.group_readback_serial,
					"retained_initial_frontier": true
				}
			}
	if _transition != null:
		if _transition.stage == "post_switch":
			return {
				"accepted": false,
				"pending": true,
				"error_id": "GDGS_TRANSITION_RETIREMENT_PENDING",
				"detail": _transition_snapshot(_transition)
			}
		var cancel_error := _cancel_active_transition(
			"selection_superseded"
		)
		if cancel_error != OK:
			return _transition_rejection(
				"GDGS_TRANSITION_CANCEL_FAILED",
				get_transition_snapshot()
			)

	if (
		selection_generation <= 0
		or (
			committed != null
			and committed.selection_signature == selection_signature
			and (
				hole_tolerant_progress
				or committed.selection_generation == selection_generation
			)
			and committed.view_generation
				== int(active_list.get("view_generation", 0))
			and committed.texture_size == texture_size
			and committed.logical_point_count
				== int(active_list.get("logical_splat_count", 0))
		)
	):
		return {
			"accepted": true,
			"candidates": selected_candidates,
			"transition_identity": "",
			"transition_stage": "none"
		}

	var transition_baseline := committed
	if transition_baseline == null:
		# A contentless root has no drawable parent, but the first selected set
		# still crosses the same atomic visibility and budget boundary as every
		# later replacement. Represent the pre-content state as an empty,
		# non-committed baseline so page/workspace/transition admission happens
		# before any page allocation or false first-content readiness.
		transition_baseline = ViewState.new()
		transition_baseline.view_identity = view_identity
		transition_baseline.view_generation = int(
			active_list.get("view_generation", 0)
		)
		transition_baseline.selection_generation = 0
		transition_baseline.selection_signature = ""
		transition_baseline.texture_size = texture_size
		transition_baseline.active_references = []
		transition_baseline.accounted_workspace_bytes = 0

	var runtime_error := _ensure_native_runtime()
	if runtime_error != OK:
		return _transition_rejection(
			"GDGS_NATIVE_RUNTIME_REQUIRED",
			_last_error
		)
	_poll_native_runtime()
	var reserved := _reserve_selected_set_transition(
		active_list,
		selected_candidates,
		texture_size,
		transition_baseline,
		selection_generation,
		selection_signature
	)
	if not bool(reserved.get("accepted", false)):
		return reserved
	return {
		"accepted": true,
		"candidates": selected_candidates,
		"transition_identity": _transition.identity,
		"transition_stage": _transition.stage
	}

func commit_selected_set_transition_pre_switch(
	state: ViewState
) -> Error:
	if (
		_transition == null
		or state == null
		or _transition.view_identity != state.view_identity
		or _transition.selection_signature != state.selection_signature
		or _transition.view_generation != state.view_generation
		or _transition.texture_size != state.texture_size
	):
		return OK
	if _transition.stage == "pre_switch":
		return OK
	if _transition.stage != "reserved":
		return _record_error(
			"GDGS_TRANSITION_STAGE_INVALID",
			"commit_transition_pre_switch",
			_transition_snapshot(_transition)
		)
	var committed: Dictionary = _native_runtime.call(
		&"commit_transition_pre_switch",
		_transition.identity
	)
	if (
		not bool(committed.get("accepted", false))
		or String(committed.get("status", "")) != "COMMITTED"
	):
		return _record_error(
			String(
				committed.get(
					"status",
					"GDGS_TRANSITION_PRE_SWITCH_FAILED"
				)
			),
			"commit_transition_pre_switch",
			committed
		)
	_transition.pre_switch = committed.duplicate(true)
	_transition.stage = "pre_switch"
	_transition_commit_count += 1
	return OK

func get_transition_snapshot() -> Dictionary:
	return {
		"schema": "gdgs-selected-set-transition-snapshot-v1",
		"active": _transition != null,
		"current": (
			{}
			if _transition == null
			else _transition_snapshot(_transition)
		),
		"last": _last_transition_snapshot.duplicate(true),
		"reservation_count": _transition_reservation_count,
		"commit_count": _transition_commit_count,
		"completion_count": _transition_completion_count,
		"cancellation_count": _transition_cancellation_count,
		"failure_count": _transition_failure_count,
		"failed_selections": _failed_selections.duplicate(true)
	}

func cancel_selected_set_transition(reason: String) -> Error:
	return _cancel_active_transition(reason)

func fail_selected_set_transition(
	reason: String,
	detail: Dictionary
) -> Error:
	if _transition == null or _transition.stage == "post_switch":
		return _record_error(
			"GDGS_TRANSITION_FAILURE_STATE_INVALID",
			"fail_selected_set_transition",
			{
				"reason": reason,
				"detail": detail.duplicate(true),
				"transition": get_transition_snapshot()
			}
		)
	var failed_transition := _transition
	var cleanup_errors: Array[Dictionary] = []
	for page_id_value: Variant in (
		failed_transition.newly_admitted_page_ids.keys()
	):
		var page_id := int(page_id_value)
		if _page_used_by_other_committed_view(
			page_id,
			failed_transition.view_identity
		):
			continue
		var page: PageState = _pages.get(page_id, null)
		if page == null:
			continue
		var cleanup_error := _retire_page(page)
		if cleanup_error != OK:
			cleanup_errors.push_back({
				"page_id": page_id,
				"error": _last_error.duplicate(true)
			})
	var cancel_error := _cancel_active_transition(
		"member_failed:%s" % reason
	)
	var error := {
		"schema": "gdgs-selected-set-stable-failure-v1",
		"error_id": "GDGS_TRANSITION_MEMBER_FAILED",
		"operation": "selected_set_transition",
		"reason": reason,
		"detail": detail.duplicate(true),
		"failure_class": (
			"budget"
			if is_budget_admission_failure(detail)
			else "content"
		),
		"cleanup_errors": cleanup_errors,
		"cancel_error": cancel_error,
		"view_identity": failed_transition.view_identity,
		"view_generation": failed_transition.view_generation,
		"selection_generation":
			failed_transition.selection_generation,
		"selection_signature":
			failed_transition.selection_signature,
		"texture_size": failed_transition.texture_size
	}
	_failed_selections[failed_transition.view_identity] = {
		"selection_generation":
			failed_transition.selection_generation,
		"selection_signature":
			failed_transition.selection_signature,
		"failed_page_ids":
			failed_transition.incoming_page_ids.duplicate(true),
		"view_generation": failed_transition.view_generation,
		"texture_size": failed_transition.texture_size,
		"error": error.duplicate(true)
	}
	_transition_failure_count += 1
	_last_error = error.duplicate(true)
	if cancel_error != OK or not cleanup_errors.is_empty():
		return ERR_CANT_CREATE
	return OK

func fail_selected_set_attempt(
	active_list: Dictionary,
	texture_size: Vector2i,
	reason: String,
	detail: Dictionary
) -> Error:
	if _transition != null:
		return fail_selected_set_transition(reason, detail)
	var view_identity := String(
		active_list.get("view_identity", "")
	)
	var view_generation := int(
		active_list.get("view_generation", 0)
	)
	var selection_generation := _active_selection_generation(
		active_list
	)
	var selection_signature := _active_selection_signature(
		active_list,
		not is_hole_tolerant_candidate_progress_enabled()
	)
	if (
		view_identity.is_empty()
		or view_generation <= 0
		or selection_generation <= 0
		or selection_signature.is_empty()
		or texture_size.x <= 0
		or texture_size.y <= 0
	):
		return _record_error(
			"GDGS_SELECTED_SET_FAILURE_IDENTITY_INVALID",
			"fail_selected_set_attempt",
			{
				"reason": reason,
				"detail": detail.duplicate(true),
			}
		)
	var selected_page_ids := _page_ids_from_references(
		active_list.get("active_references", [])
	)
	# No transition exists yet, so every page in active_list is still owned
	# by the current Cesium-selected generation. A transition-budget rejection
	# must retain the previous complete submission, but it must not retire the
	# current candidate pages: doing so races the active world references,
	# causes needless re-upload, and turns one stable rejection into a
	# self-amplifying failure loop. Only fail_selected_set_transition() may
	# retire pages that its accepted transition newly admitted.
	var candidate: ViewState = _candidate_views.get(
		view_identity,
		null
	)
	if candidate != null:
		_candidate_views.erase(view_identity)
		cleanup_view_state(candidate)
	var error := {
		"schema": "gdgs-selected-set-stable-failure-v1",
		"error_id": "GDGS_SELECTED_SET_ADMISSION_FAILED",
		"operation": "selected_set_admission",
		"reason": reason,
		"detail": detail.duplicate(true),
		"failure_class": (
			"budget"
			if is_budget_admission_failure(detail)
			else "content"
		),
		"cleanup_errors": [],
		"view_identity": view_identity,
		"view_generation": view_generation,
		"selection_generation": selection_generation,
		"selection_signature": selection_signature,
		"texture_size": texture_size,
	}
	_failed_selections[view_identity] = {
		"selection_generation": selection_generation,
		"selection_signature": selection_signature,
		"failed_page_ids": selected_page_ids.duplicate(true),
		"view_generation": view_generation,
		"texture_size": texture_size,
		"error": error.duplicate(true),
	}
	_transition_failure_count += 1
	_last_error = error.duplicate(true)
	return OK

func defer_candidate_pair_capacity_retry(
	state: ViewState,
	rejection: Dictionary,
	retry_key: Dictionary
) -> Error:
	if (
		state == null
		or is_committed_view_state(state)
		or _candidate_views.get(state.view_identity, null) != state
		or not state.page_tile_compositor_enabled
		or String(rejection.get("error_id", ""))
			!= "GDGS_PAIR_CAPACITY_EXCEEDED"
		or retry_key.is_empty()
	):
		return _record_error(
			"GDGS_CANDIDATE_RETRY_HOLD_INVALID",
			"defer_candidate_pair_capacity_retry",
			{
				"rejection": rejection.duplicate(true),
				"retry_key": retry_key.duplicate(true)
			}
		)
	if _transition != null:
		if (
			_transition.view_identity != state.view_identity
			or _transition.selection_signature
				!= state.selection_signature
			or _transition.texture_size != state.texture_size
			or _transition.stage == "post_switch"
		):
			return _record_error(
				"GDGS_CANDIDATE_RETRY_HOLD_TRANSITION_INVALID",
				"defer_candidate_pair_capacity_retry",
				get_transition_snapshot()
			)
		var cancel_error := _cancel_active_transition(
			"candidate_pair_capacity_deferred"
		)
		if cancel_error != OK:
			return cancel_error
	var failed_page_ids := _page_ids_from_references(
		state.active_references
	)
	var error := {
		"schema": "gdgs-selected-set-stable-failure-v1",
		"error_id": "GDGS_SELECTED_SET_RENDER_DEFERRED",
		"operation": "candidate_pair_capacity",
		"reason": "pair_capacity_exceeded",
		"detail": rejection.duplicate(true),
		"failure_class": "budget",
		"cleanup_errors": [],
		"view_identity": state.view_identity,
		"view_generation": state.view_generation,
		"selection_generation": state.selection_generation,
		"selection_signature": state.selection_signature,
		"texture_size": state.texture_size,
		"retry_key": retry_key.duplicate(true)
	}
	_failed_selections[state.view_identity] = {
		"selection_generation": state.selection_generation,
		"selection_signature": state.selection_signature,
		"failed_page_ids": failed_page_ids.duplicate(true),
		"view_generation": state.view_generation,
		"texture_size": state.texture_size,
		"retry_key": retry_key.duplicate(true),
		"error": error.duplicate(true)
	}
	_candidate_views.erase(state.view_identity)
	cleanup_view_state(state)
	_transition_failure_count += 1
	_last_error = error.duplicate(true)
	return OK

func is_budget_admission_failure(value: Variant) -> bool:
	return _contains_budget_failure_code(value)

func _contains_budget_failure_code(
	value: Variant,
	depth: int = 0
) -> bool:
	if depth > 8:
		return false
	if value is Dictionary:
		var values: Dictionary = value
		for code_key: String in [
			"error_id",
			"status",
			"failure_class",
		]:
			if not values.has(code_key):
				continue
			var code := String(values[code_key]).to_upper()
			if (
				code == "BUDGET"
				or code.contains("BUDGET_EXCEEDED")
				or code.contains("BUDGET_DENIED")
				or code.contains("STAGING_EXCEEDED")
				or code.contains("PAGE_EXCEEDS_MAXIMUM")
				or code.contains("EXCEEDS_APPROVED_LIMIT")
				or code.contains("WORKSPACE_EXHAUSTED")
				or code.contains("CAPACITY_EXCEEDED")
			):
				return true
		for child_key: String in [
			"detail",
			"preflight",
			"reservation",
			"layout",
			"error",
		]:
			if (
				values.has(child_key)
				and _contains_budget_failure_code(
					values[child_key],
					depth + 1
				)
			):
				return true
	elif value is Array:
		for child: Variant in value:
			if _contains_budget_failure_code(child, depth + 1):
				return true
	return false

func get_or_create_view_state(
	active_list: Dictionary,
	texture_size: Vector2i
):
	var view_identity := String(
		active_list.get("view_identity", "")
	)
	var view_generation := int(
		active_list.get("view_generation", 0)
	)
	var registry_revision := int(
		active_list.get("registry_revision", 0)
	)
	var hole_tolerant_progress := (
		is_hole_tolerant_candidate_progress_enabled()
	)
	var selection_signature := _active_selection_signature(
		active_list,
		not hole_tolerant_progress
	)
	var logical_point_count := int(
		active_list.get("logical_splat_count", 0)
	)
	var active_references: Array = active_list.get(
		"active_references",
		[]
	)
	if (
		not bool(active_list.get("accepted", false))
		or view_identity.is_empty()
		or view_generation <= 0
		or logical_point_count <= 0
		or active_references.is_empty()
		or texture_size.x <= 0
		or texture_size.y <= 0
	):
		_record_error(
			"GDGS_PAGED_VIEW_INVALID",
			"get_or_create_view_state",
			active_list
		)
		return null
	if (
		is_page_tile_compositor_enabled()
		and active_references.size()
			> Capacity.PAGE_COMPOSITOR_MAXIMUM_STREAMS
	):
		_record_error(
			"GDGS_PAGE_COMPOSITOR_STREAM_LIMIT",
			"get_or_create_view_state",
			{
				"active_reference_count": active_references.size(),
				"maximum_streams":
					Capacity.PAGE_COMPOSITOR_MAXIMUM_STREAMS
			}
		)
		return null

	var committed: ViewState = _views.get(view_identity, null)
	if _state_matches(
		committed,
		view_generation,
		selection_signature,
		texture_size,
		logical_point_count,
		is_page_tile_compositor_enabled()
	):
		if hole_tolerant_progress:
			committed.registry_revision = registry_revision
			committed.selection_generation = (
				_active_selection_generation(active_list)
			)
		return committed
	var state: ViewState = _candidate_views.get(
		view_identity,
		null
	)
	if _state_matches(
		state,
		view_generation,
		selection_signature,
		texture_size,
		logical_point_count,
		is_page_tile_compositor_enabled()
	):
		if hole_tolerant_progress:
			state.registry_revision = registry_revision
			state.selection_generation = (
				_active_selection_generation(active_list)
			)
		return state
	if state != null:
		if state.group_readback_pending:
			_record_error(
				"GDGS_GROUP_ADMISSION_SUPERSEDE_PENDING",
				"get_or_create_view_state",
				{
					"view_identity": view_identity,
					"pending_submission_serial":
						state.group_readback_serial
				}
			)
			return null
		cleanup_view_state(state)
		_candidate_views.erase(view_identity)
	# A deferred state still owns its complete RenderingDevice workspace until
	# the outstanding async telemetry callback releases the context. Reusing an
	# already allocated matching state above is safe, but admitting any new
	# state here would make the real old+new workspace overlap invisible to the
	# active-view and transition ledgers.
	if not _deferred_view_cleanup.is_empty():
		var deferred_workspace_bytes := 0
		for deferred_value: Variant in (
			_deferred_view_cleanup.values()
		):
			if deferred_value is ViewState:
				var deferred_state: ViewState = deferred_value
				deferred_workspace_bytes += maxi(
					0,
					deferred_state.accounted_workspace_bytes
				)
		_record_error(
			"GDGS_DEFERRED_VIEW_CLEANUP_PENDING",
			"get_or_create_view_state",
			{
				"view_identity": view_identity,
				"deferred_view_cleanup_count":
					_deferred_view_cleanup.size(),
				"deferred_view_workspace_bytes":
					deferred_workspace_bytes
			}
		)
		return null
	if _configured_maximum_active_views <= 0:
		_record_error(
			"GDGS_CONFIGURED_VIEW_LIMITS_UNAVAILABLE",
			"get_or_create_view_state",
			{"view_identity": view_identity}
		)
		return null
	if (
		not _views.has(view_identity)
		and not _candidate_views.has(view_identity)
		and _views.size() + _candidate_views.size()
			>= _configured_maximum_active_views
	):
		_record_error(
			"GDGS_ACTIVE_VIEW_LIMIT",
			"get_or_create_view_state",
			{
				"view_identity": view_identity,
				"active_view_count": (
					_views.size() + _candidate_views.size()
				),
				"approved_maximum_active_views":
					_configured_maximum_active_views
			}
		)
		return null
	state = ViewState.new()
	_candidate_views[view_identity] = state
	state.view_identity = view_identity
	# Group submission serials are observed outside the ViewState lifetime by
	# the native hierarchical swap gate. A replacement ViewState must therefore
	# continue the committed view's sequence instead of restarting at one;
	# otherwise an accepted LOD candidate is indistinguishable from the already
	# committed baseline and eventually rolls back on the upload timeout.
	state.group_next_serial = next_group_serial_after_committed(committed)
	state.view_group_identity = _occlusion_view_group_identity(
		view_identity
	)
	state.view_generation = view_generation
	state.registry_revision = registry_revision
	state.selection_generation = _active_selection_generation(active_list)
	state.selection_signature = selection_signature
	state.texture_size = texture_size
	state.tile_dims = (
		texture_size
		+ Vector2i(Capacity.TILE_SIZE - 1, Capacity.TILE_SIZE - 1)
	) / Capacity.TILE_SIZE
	state.logical_point_count = logical_point_count
	state.active_references.assign(active_references)
	state.page_tile_compositor_enabled = (
		is_page_tile_compositor_enabled()
	)
	var occlusion_summary := _resolve_occlusion_summary_configuration(
		state.texture_size
	)
	state.occlusion_summary_enabled = bool(
		occlusion_summary.get("enabled", false)
	) and state.view_group_identity > 0
	state.occlusion_summary_grid = Vector2i(
		occlusion_summary.get("grid", Vector2i.ZERO)
	)
	state.occlusion_summary_bytes = int(
		occlusion_summary.get("bytes", 0)
	)
	state.occlusion_opaque_threshold = float(
		occlusion_summary.get("opaque_threshold", 0.0)
	)
	if state.occlusion_summary_enabled:
		state.occlusion_tileset_node_id = int(
			_frontier_snapshot.get("tileset_node_id", 0)
		)
		state.occlusion_tileset_generation = int(
			_frontier_snapshot.get("tileset_generation", 0)
		)
		state.occlusion_policy_identity = int(
			_occlusion_profile.get("policy_identity_token", 0)
		)
	state.scratch_point_capacity = _view_scratch_point_capacity(
		state.active_references,
		state.logical_point_count,
		state.texture_size
	)
	if state.scratch_point_capacity <= 0:
		var scratch_failure := _view_scratch_failure_detail(
			state.active_references,
			state.logical_point_count,
			state.texture_size
		)
		_record_error(
			String(
				scratch_failure.get(
					"error_id",
					"GDGS_PAGED_VIEW_SCRATCH_INVALID"
				)
			),
			"get_or_create_view_state",
			scratch_failure
		)
		_candidate_views.erase(view_identity)
		return null
	if _rebuild_view_state(state) != OK:
		_candidate_views.erase(view_identity)
		return null
	return state

static func next_group_serial_after_committed(
	committed: ViewState
) -> int:
	if committed == null:
		return 1
	var next_serial := maxi(1, committed.group_next_serial)
	next_serial = maxi(
		next_serial,
		committed.group_active_serial + 1
	)
	next_serial = maxi(
		next_serial,
		committed.last_published_group_serial + 1
	)
	next_serial = maxi(
		next_serial,
		committed.last_speculative_submission_serial + 1
	)
	var completed_serial := int(
		committed.last_group_completion_result.get(
			"submission_serial",
			0
		)
	)
	return maxi(next_serial, completed_serial + 1)

func is_committed_view_state(state: ViewState) -> bool:
	return (
		state != null
		and state.committed
		and _views.get(state.view_identity, null) == state
	)

func get_committed_view_state(view_identity: String) -> ViewState:
	return _views.get(view_identity, null)

func get_candidate_view_state(view_identity: String) -> ViewState:
	return _candidate_views.get(view_identity, null)

func candidate_is_stable_subset_of_active_frontier(
	state: ViewState,
	active_list: Dictionary,
	texture_size: Vector2i
) -> bool:
	if (
		state == null
		or state.texture_size != texture_size
		or state.active_references.is_empty()
	):
		return false
	var active_references: Array = active_list.get(
		"active_references",
		[]
	)
	if state.active_references.size() >= active_references.size():
		return false
	var available: Dictionary = {}
	for reference_value: Variant in active_references:
		if not reference_value is Dictionary:
			continue
		var reference: Dictionary = reference_value
		var active_token := _stable_frontier_reference_token(reference)
		available[active_token] = int(
			available.get(active_token, 0)
		) + 1
	for reference: Dictionary in state.active_references:
		var candidate_token := _stable_frontier_reference_token(reference)
		var remaining := int(available.get(candidate_token, 0))
		if remaining <= 0:
			return false
		available[candidate_token] = remaining - 1
	return true

func _stable_frontier_reference_token(reference: Dictionary) -> String:
	return "%s|%s|%d|%s|%s|%d|%d|%d|%d|%s|%s|%s|%s" % [
		String(reference.get("source_kind", "")),
		String(reference.get("owner_identity", "")),
		int(reference.get("page_id", 0)),
		String(reference.get("content_identity", "")),
		String(reference.get("content_hash", "")),
		int(reference.get("point_count", 0)),
		int(reference.get("layout_version", 0)),
		int(reference.get("shader_version", 0)),
		int(reference.get("sh_degree", 0)),
		str(reference.get("local_aabb_center", Vector3.ZERO)),
		str(reference.get("local_aabb_min", Vector3.ZERO)),
		str(reference.get("local_aabb_max", Vector3.ZERO)),
		str(reference.get("model_transform", Transform3D.IDENTITY))
	]

func commit_view_state(state: ViewState) -> Error:
	if state == null or state.context == null:
		return ERR_INVALID_PARAMETER
	if is_committed_view_state(state):
		state.has_complete_submission = true
		return OK
	if _candidate_views.get(state.view_identity, null) != state:
		return ERR_INVALID_DATA
	var owns_transition := (
		_transition != null
		and _transition.view_identity == state.view_identity
		and _transition.selection_signature == state.selection_signature
		and _transition.view_generation == state.view_generation
		and _transition.texture_size == state.texture_size
	)
	if owns_transition:
		if _transition.stage != "pre_switch":
			return _record_error(
				"GDGS_TRANSITION_PRE_SWITCH_REQUIRED",
				"commit_view_state",
				_transition_snapshot(_transition)
			)
		var boundary: Dictionary = _native_runtime.call(
			&"commit_transition_frame_boundary",
			_transition.identity
		)
		if (
			not bool(boundary.get("accepted", false))
			or String(boundary.get("status", ""))
				!= "RETIREMENT_STARTED"
		):
			return _record_error(
				String(
					boundary.get(
						"status",
						"GDGS_TRANSITION_FRAME_BOUNDARY_FAILED"
					)
				),
				"commit_transition_frame_boundary",
				boundary
			)
		_transition.frame_boundary = boundary.duplicate(true)
	var previous: ViewState = _views.get(state.view_identity, null)
	_candidate_views.erase(state.view_identity)
	_views[state.view_identity] = state
	_failed_selections.erase(state.view_identity)
	state.committed = true
	state.has_complete_submission = true
	if previous != null and previous != state:
		cleanup_view_state(previous)
	if owns_transition:
		_transition.stage = "post_switch"
		return _continue_transition_retirements()
	return OK

func discard_candidate_view_state(state: ViewState) -> void:
	if state == null or is_committed_view_state(state):
		return
	if _candidate_views.get(state.view_identity, null) == state:
		_candidate_views.erase(state.view_identity)
	cleanup_view_state(state)
	if (
		_transition != null
		and _transition.view_identity == state.view_identity
		and _transition.selection_signature == state.selection_signature
		and _transition.view_generation == state.view_generation
		and _transition.texture_size == state.texture_size
		and _transition.stage != "post_switch"
	):
		_cancel_active_transition("candidate_discarded")

func commit_empty_view(view_identity: String) -> void:
	if (
		_transition != null
		and _transition.view_identity == view_identity
		and _transition.stage != "post_switch"
	):
		_cancel_active_transition("empty_view")
	var candidate: ViewState = _candidate_views.get(
		view_identity,
		null
	)
	if candidate != null:
		_candidate_views.erase(view_identity)
		cleanup_view_state(candidate)
	var committed: ViewState = _views.get(view_identity, null)
	if committed != null:
		_views.erase(view_identity)
		cleanup_view_state(committed)
	_failed_selections.erase(view_identity)

func set_workspace_budget_bytes(budget_bytes: int) -> Error:
	if (
		budget_bytes <= 0
		or budget_bytes > Capacity.MAX_WORKSPACE_BUDGET_BYTES
	):
		return ERR_INVALID_PARAMETER
	if budget_bytes == _workspace_budget_bytes:
		_workspace_budget_explicit = true
		return OK
	_workspace_budget_bytes = budget_bytes
	_workspace_budget_explicit = true
	cleanup_all_views()
	return OK

func set_streaming_profile(resolved_profile: Dictionary) -> Error:
	var profile_identity := String(
		resolved_profile.get("profile_identity", "")
	)
	if (
		resolved_profile.is_empty()
		or (
			profile_identity
				!= "gdspatial.gaussian.streaming_profile.v1"
			and profile_identity
				!= "gdspatial.gaussian.streaming_profile.v2"
			and profile_identity
				!= "gdspatial.gaussian.streaming_profile.v3"
			and profile_identity
				!= "gdspatial.gaussian.streaming_profile.v4"
		)
	):
		return ERR_INVALID_PARAMETER
	var v3_policy := Dictionary(
		resolved_profile.get("v3_policy", {})
	)
	var v4_policy := Dictionary(
		resolved_profile.get("v4_policy", {})
	)
	if profile_identity == "gdspatial.gaussian.streaming_profile.v3":
		var interactive_sse := float(v3_policy.get(
			"interactive_maximum_screen_space_error", 0.0
		))
		var settle_delay := float(v3_policy.get(
			"quality_settle_delay_seconds", -1.0
		))
		var interactive_scale := float(v3_policy.get(
			"interactive_render_scale", 0.0
		))
		var settled_scale := float(v3_policy.get(
			"settled_render_scale", 0.0
		))
		if (
			String(v3_policy.get("publication_policy", ""))
				!= "PAGE_READY_FRONTIER"
			or not is_finite(interactive_sse)
			or interactive_sse <= 0.0
			or not is_finite(settle_delay)
			or settle_delay < 0.0
			or settle_delay > 2.0
			or not is_finite(interactive_scale)
			or interactive_scale < 0.25
			or interactive_scale > 1.0
			or not is_finite(settled_scale)
			or settled_scale < 0.25
			or settled_scale > 1.0
			or int(v3_policy.get("page_upload_slice_bytes", 0)) <= 0
			or int(v3_policy.get("page_upload_slice_bytes", 0)) % 256
				!= 0
			or int(v3_policy.get("loading_descendant_limit", 0)) < 1
			or int(v3_policy.get("loading_descendant_limit", 5000))
				> 4096
			or String(v3_policy.get("base_layout_identity", ""))
				!= "gdspatial.gaussian.base.f32x16.v1"
			or String(v3_policy.get("enhancement_layout_identity", ""))
				!= "gdspatial.gaussian.enhancement.sh_rest_f32.v1"
			or String(v3_policy.get("compositor_identity", ""))
				!= "gdspatial.gaussian.compositor.page_tile_kway.v1"
			or int(v3_policy.get("compositor_tile_size", 0))
				!= Capacity.TILE_SIZE
			or int(v3_policy.get(
				"compositor_maximum_pages_per_tile", 0
			)) != Capacity.PAGE_COMPOSITOR_MAXIMUM_STREAMS
			or int(v3_policy.get(
				"compositor_maximum_pairs_per_tile", 0
			)) != 8192
			or int(v3_policy.get(
				"compositor_maximum_pairs_per_view", 0
			)) != 8_388_608
		):
			return ERR_INVALID_PARAMETER
	elif profile_identity == "gdspatial.gaussian.streaming_profile.v4":
		if not _validate_v4_v3_policy(v3_policy):
			return ERR_INVALID_PARAMETER
		if not _validate_v4_policy(v4_policy):
			return ERR_INVALID_PARAMETER
	if (
		not _streaming_profile.is_empty()
		and _streaming_profile != resolved_profile
	):
		# The public profile contract is unloaded-only. Once every page/view has
		# drained, quality-only v3 changes (for example interactive SSE) may
		# reuse the same native renderer budget. A live view or a changed native
		# budget remains immutable and fails closed.
		if has_live_state():
			return ERR_BUSY
		if (
			_native_configured
			and _native_profile_configuration(_streaming_profile)
				!= _native_profile_configuration(resolved_profile)
		):
			return ERR_BUSY
	_streaming_profile = resolved_profile.duplicate(true)
	_v2_policy = Dictionary(
		resolved_profile.get("v2_policy", {})
	).duplicate(true)
	_v3_policy = v3_policy.duplicate(true)
	_v4_policy = v4_policy.duplicate(true)
	_quality_views.clear()
	_failed_selections.clear()
	_frontier_snapshot = {}
	_frontier_payload_epoch = 0
	_upload_scheduler_telemetry = {}
	_latest_telemetry = {}
	_last_error = {}
	return OK

func set_occlusion_profile(resolved_profile: Dictionary) -> Error:
	var opaque_threshold := float(
		resolved_profile.get("opaque_threshold", 0.0)
	)
	var depth_bias := float(
		resolved_profile.get("depth_bias_view_units", 0.0)
	)
	var depth_epsilon := float(
		resolved_profile.get("depth_epsilon_view_units", 0.0)
	)
	var policy_token := int(
		resolved_profile.get("policy_identity_token", 0)
	)
	if (
		not bool(resolved_profile.get("enabled", false))
		or String(resolved_profile.get("profile_identity", ""))
			!= OCCLUSION_PROFILE_IDENTITY
		or String(resolved_profile.get(
			"approved_candidate_sha256", ""
		)) != OCCLUSION_APPROVED_CANDIDATE_SHA256
		or (
			String(_streaming_profile.get("profile_identity", ""))
				!= "gdspatial.gaussian.streaming_profile.v3"
			and String(_streaming_profile.get("profile_identity", ""))
				!= "gdspatial.gaussian.streaming_profile.v4"
		)
		or int(resolved_profile.get("tileset_node_id", 0)) <= 0
		or int(resolved_profile.get("tileset_generation", 0)) <= 0
		or int(resolved_profile.get("tileset_generation", 0))
			> OCCLUSION_MAXIMUM_WIRE_TOKEN
		or policy_token <= 0
		or policy_token > OCCLUSION_MAXIMUM_WIRE_TOKEN
		or int(resolved_profile.get("macro_cell_size_pixels", 0))
			!= OCCLUSION_MACRO_CELL_SIZE
		or not is_finite(opaque_threshold)
		or opaque_threshold < 0.99
		or opaque_threshold > 1.0
		or not is_finite(depth_bias)
		or depth_bias < 0.1
		or depth_bias > 100.0
		or not is_finite(depth_epsilon)
		or depth_epsilon < 0.00001
		or depth_epsilon > 0.01
		or int(resolved_profile.get(
			"maximum_result_age_presented_frames", -1
		)) < 0
		or int(resolved_profile.get(
			"maximum_result_age_presented_frames", 3
		)) > 2
		or int(resolved_profile.get("maximum_live_proxies", -1)) < 0
		or int(resolved_profile.get("maximum_live_proxies", 4097))
			> OCCLUSION_MAXIMUM_LIVE_PROXIES
		or int(resolved_profile.get("maximum_queries_per_frame", -1))
			< 0
		or int(resolved_profile.get("maximum_queries_per_frame", 257))
			> OCCLUSION_MAXIMUM_QUERIES
		or int(resolved_profile.get(
			"maximum_pending_result_batches", 0
		)) < 1
		or int(resolved_profile.get(
			"maximum_pending_result_batches", 3
		)) > OCCLUSION_MAXIMUM_PENDING_BATCHES
		or int(resolved_profile.get(
			"maximum_main_thread_results_per_frame", -1
		)) < 0
		or int(resolved_profile.get(
			"maximum_main_thread_results_per_frame", 257
		)) > OCCLUSION_MAXIMUM_MAIN_RESULTS
		or int(resolved_profile.get(
			"maximum_internal_render_dimension", 0
		)) < OCCLUSION_MACRO_CELL_SIZE
		or int(resolved_profile.get(
			"maximum_internal_render_dimension", 4097
		)) > OCCLUSION_MAXIMUM_INTERNAL_DIMENSION
		or int(resolved_profile.get("gpu_transient_bytes_max", 0))
			!= OCCLUSION_GPU_TRANSIENT_BYTES_MAX
		or int(resolved_profile.get(
			"callback_staging_bytes_max", 0
		)) != OCCLUSION_CALLBACK_STAGING_BYTES_MAX
		or int(resolved_profile.get(
			"combined_transient_bytes_max", 0
		)) != OCCLUSION_COMBINED_TRANSIENT_BYTES_MAX
	):
		return ERR_INVALID_PARAMETER
	if (
		not _occlusion_profile.is_empty()
		and _occlusion_profile != resolved_profile
		and has_live_state()
	):
		return ERR_BUSY
	_occlusion_profile = resolved_profile.duplicate(true)
	return OK

func _native_profile_configuration(profile: Dictionary) -> Dictionary:
	var profile_identity := String(profile.get("profile_identity", ""))
	# V1/v2 retain identity as part of their native configuration, preserving
	# the historical immutable switch. V3 and v4 share the same page/frontier
	# native budget; their renderer/cache identities remain in the full profile
	# and are intentionally allowed to differ once the cache is unloaded.
	var configuration := {}
	if (
		profile_identity != "gdspatial.gaussian.streaming_profile.v3"
		and profile_identity != "gdspatial.gaussian.streaming_profile.v4"
	):
		configuration["profile_identity"] = profile_identity
	for key: String in [
		"total_device_budget_bytes",
		"resident_bytes",
		"staging_bytes",
		"upload_bytes_per_frame",
		"overlap_pairs_per_view",
		"sort_workspace_bytes_per_view",
		"incremental_transition_workspace_bytes_per_view",
		"transition_reserve_limit_bytes",
		"quarantined_bytes",
		"maximum_page_bytes",
		"maximum_active_views",
		"maximum_pending_uploads",
		"allocation_alignment_bytes",
		"page_size_classes_bytes",
		"external_fragmentation_ratio_limit_scaled",
	]:
		configuration[key] = profile.get(key, null)
	if (
		profile_identity == "gdspatial.gaussian.streaming_profile.v3"
		or profile_identity == "gdspatial.gaussian.streaming_profile.v4"
	):
		var policy := Dictionary(profile.get("v3_policy", {}))
		configuration["page_upload_slice_bytes"] = policy.get(
			"page_upload_slice_bytes",
			null
		)
	return configuration

func get_workspace_budget_bytes() -> int:
	return _workspace_budget_bytes

func is_hole_tolerant_candidate_progress_enabled() -> bool:
	return (
		(
			String(_streaming_profile.get("profile_identity", ""))
				== "gdspatial.gaussian.streaming_profile.v2"
			and bool(
				_v2_policy.get(
					"hole_tolerant_initial_publication",
					false
				)
			)
		)
		or is_page_ready_frontier_enabled()
	)

func is_page_ready_frontier_enabled() -> bool:
	return (
		(
			String(_streaming_profile.get("profile_identity", ""))
				== "gdspatial.gaussian.streaming_profile.v3"
			or String(_streaming_profile.get("profile_identity", ""))
				== "gdspatial.gaussian.streaming_profile.v4"
		)
		and String(_v3_policy.get("publication_policy", ""))
			== "PAGE_READY_FRONTIER"
	)

func is_page_tile_compositor_enabled() -> bool:
	return (
		is_page_ready_frontier_enabled()
		and String(_v3_policy.get("compositor_identity", ""))
			== "gdspatial.gaussian.compositor.page_tile_kway.v1"
	)

func _validate_v4_v3_policy(policy: Dictionary) -> bool:
	# V4 deliberately reuses the v3 PAGE_READY_FRONTIER compositor contract.
	# Require every field emitted by the approved native v4 snapshot instead of
	# allowing Dictionary.get() defaults to hide a malformed profile.
	for key: String in [
		"publication_policy",
		"interactive_maximum_screen_space_error",
		"settled_maximum_screen_space_error",
		"quality_settle_delay_seconds",
		"interactive_render_scale",
		"page_upload_slice_bytes",
		"loading_descendant_limit",
		"enable_interactive_enhancement",
		"base_layout_identity",
		"enhancement_layout_identity",
		"compositor_identity",
		"compositor_tile_size",
		"compositor_maximum_pages_per_tile",
		"compositor_maximum_pairs_per_tile",
		"compositor_maximum_pairs_per_view"
	]:
		if not policy.has(key):
			return false
	var interactive_sse_value: Variant = policy[
		"interactive_maximum_screen_space_error"
	]
	var settled_sse_value: Variant = policy[
		"settled_maximum_screen_space_error"
	]
	var settle_delay_value: Variant = policy["quality_settle_delay_seconds"]
	var interactive_scale_value: Variant = policy["interactive_render_scale"]
	if (
		not _profile_numeric(interactive_sse_value)
		or not _profile_numeric(settled_sse_value)
		or not _profile_numeric(settle_delay_value)
		or not _profile_numeric(interactive_scale_value)
	):
		return false
	var interactive_sse := float(interactive_sse_value)
	var settled_sse := float(settled_sse_value)
	var settle_delay := float(settle_delay_value)
	var interactive_scale := float(interactive_scale_value)
	if (
		not is_finite(interactive_sse)
		or interactive_sse <= 0.0
		or interactive_sse > 4096.0
		or not is_finite(settled_sse)
		or settled_sse <= 0.0
		or settled_sse > 4096.0
		or not is_finite(settle_delay)
		or settle_delay < 0.0
		or settle_delay > 2.0
		or not is_finite(interactive_scale)
		or interactive_scale < 0.25
		or interactive_scale > 1.0
	):
		return false
	var page_upload_slice: Variant = policy["page_upload_slice_bytes"]
	var loading_descendants: Variant = policy["loading_descendant_limit"]
	if (
		not _profile_integer(page_upload_slice)
		or int(page_upload_slice) <= 0
		or int(page_upload_slice) % 256 != 0
		or not _profile_integer(loading_descendants)
		or int(loading_descendants) < 1
		or int(loading_descendants) > 4096
	):
		return false
	if typeof(policy["enable_interactive_enhancement"]) != TYPE_BOOL:
		return false
	return (
		String(policy["publication_policy"]) == "PAGE_READY_FRONTIER"
		and String(policy["base_layout_identity"])
			== "gdspatial.gaussian.base.f32x16.v1"
		and String(policy["enhancement_layout_identity"])
			== "gdspatial.gaussian.enhancement.sh_rest_f32.v1"
		and String(policy["compositor_identity"])
			== "gdspatial.gaussian.compositor.page_tile_kway.v1"
		and _profile_integer(policy["compositor_tile_size"])
		and int(policy["compositor_tile_size"]) == Capacity.TILE_SIZE
		and _profile_integer(policy["compositor_maximum_pages_per_tile"])
		and int(policy["compositor_maximum_pages_per_tile"])
			== Capacity.PAGE_COMPOSITOR_MAXIMUM_STREAMS
		and _profile_integer(policy["compositor_maximum_pairs_per_tile"])
		and int(policy["compositor_maximum_pairs_per_tile"]) == 8192
		and _profile_integer(policy["compositor_maximum_pairs_per_view"])
		and int(policy["compositor_maximum_pairs_per_view"]) == 8_388_608
	)

func _validate_v4_policy(policy: Dictionary) -> bool:
	var required_keys := [
		"publication_policy",
		"hierarchical_interactive_error_pixels",
		"hierarchical_settled_error_pixels",
		"hierarchical_interactive_maximum_lod_index",
		"hierarchical_maximum_active_splats_per_view",
		"hierarchical_maximum_count_chunks_per_frame",
		"hierarchical_maximum_upgrade_chunks_per_frame",
		"hierarchical_maximum_presented_camera_age_frames",
		"hierarchical_transition_policy",
		"sidecar_schema",
		"base_layout_identity"
	]
	for key: String in required_keys:
		if not policy.has(key):
			return false
	# The v4 policy is an approved closed contract. Unknown fields are rejected
	# so a future profile cannot be silently reinterpreted as this renderer.
	for key_value: Variant in policy.keys():
		if not required_keys.has(String(key_value)):
			return false
	var interactive_error: Variant = policy[
		"hierarchical_interactive_error_pixels"
	]
	var settled_error: Variant = policy["hierarchical_settled_error_pixels"]
	if (
		not _profile_numeric(interactive_error)
		or not _profile_numeric(settled_error)
		or not is_finite(float(interactive_error))
		or float(interactive_error) < 0.25
		or float(interactive_error) > 64.0
		or not is_finite(float(settled_error))
		or float(settled_error) < 0.1
		or float(settled_error) > 16.0
	):
		return false
	return (
		String(policy["publication_policy"])
			== "HIERARCHICAL_CHUNK_FRONTIER"
		and _profile_integer(
			policy["hierarchical_interactive_maximum_lod_index"]
		)
		and int(policy["hierarchical_interactive_maximum_lod_index"])
			>= 0
		and int(policy["hierarchical_interactive_maximum_lod_index"])
			<= 4
		and _profile_integer(
			policy["hierarchical_maximum_active_splats_per_view"]
		)
		and int(policy["hierarchical_maximum_active_splats_per_view"]) >= 1
		and int(policy["hierarchical_maximum_active_splats_per_view"])
			<= 4_194_304
		and _profile_integer(
			policy["hierarchical_maximum_count_chunks_per_frame"]
		)
		and int(policy["hierarchical_maximum_count_chunks_per_frame"]) >= 1
		and int(policy["hierarchical_maximum_count_chunks_per_frame"]) <= 64
		and _profile_integer(
			policy["hierarchical_maximum_upgrade_chunks_per_frame"]
		)
		and int(policy["hierarchical_maximum_upgrade_chunks_per_frame"]) >= 1
		and int(policy["hierarchical_maximum_upgrade_chunks_per_frame"]) <= 16
		and _profile_integer(
			policy["hierarchical_maximum_presented_camera_age_frames"]
		)
		and int(policy["hierarchical_maximum_presented_camera_age_frames"])
			>= 1
		and int(policy["hierarchical_maximum_presented_camera_age_frames"])
			<= 16
		and String(policy["hierarchical_transition_policy"])
			== "ATOMIC_PREFIX_SWAP"
		and String(policy["sidecar_schema"])
			== "gdspatial.gaussian.hierarchical_tileset_sidecar.v1"
		and String(policy["base_layout_identity"])
			== "gdspatial.gaussian.base.f32x16.v1"
	)

func _profile_numeric(value: Variant) -> bool:
	return typeof(value) == TYPE_INT or typeof(value) == TYPE_FLOAT

func _profile_integer(value: Variant) -> bool:
	return typeof(value) == TYPE_INT

func _resolve_occlusion_summary_configuration(
	texture_size: Vector2i
) -> Dictionary:
	if (
		_occlusion_profile.is_empty()
		or not is_page_tile_compositor_enabled()
		or _frontier_snapshot.is_empty()
		or int(_frontier_snapshot.get("tileset_node_id", 0))
			!= int(_occlusion_profile.get("tileset_node_id", 0))
		or int(_frontier_snapshot.get("tileset_generation", 0))
			!= int(_occlusion_profile.get("tileset_generation", 0))
	):
		return {"enabled": false}
	var maximum_dimension := int(_occlusion_profile.get(
		"maximum_internal_render_dimension",
		0
	))
	if (
		texture_size.x <= 0
		or texture_size.y <= 0
		or texture_size.x > maximum_dimension
		or texture_size.y > maximum_dimension
	):
		return {"enabled": false}
	var grid := (
		texture_size
		+ Vector2i(
			OCCLUSION_MACRO_CELL_SIZE - 1,
			OCCLUSION_MACRO_CELL_SIZE - 1
		)
	) / OCCLUSION_MACRO_CELL_SIZE
	var cell_count := grid.x * grid.y
	var summary_bytes := cell_count * OCCLUSION_MACRO_CELL_BYTES
	if (
		grid.x <= 0
		or grid.y <= 0
		or grid.x > 256
		or grid.y > 256
		or cell_count <= 0
		or cell_count > 65_536
		or summary_bytes <= 0
		or summary_bytes > 1_048_576
	):
		return {"enabled": false}
	return {
		"enabled": true,
		"grid": grid,
		"cell_count": cell_count,
		"bytes": summary_bytes,
		"opaque_threshold": float(
			_occlusion_profile.get("opaque_threshold", 0.0)
		)
	}

func _occlusion_view_group_identity(view_identity: String) -> int:
	if _occlusion_profile.is_empty() or view_identity.is_empty():
		return 0
	if _occlusion_view_group_tokens.has(view_identity):
		return int(_occlusion_view_group_tokens[view_identity])
	if (
		_occlusion_next_view_group_token <= 0
		or _occlusion_next_view_group_token
			> OCCLUSION_MAXIMUM_WIRE_TOKEN
	):
		return 0
	var token := _occlusion_next_view_group_token
	_occlusion_view_group_tokens[view_identity] = token
	_occlusion_next_view_group_token = (
		0
		if token == OCCLUSION_MAXIMUM_WIRE_TOKEN
		else token + 1
	)
	return token

func resolve_render_target(
	view_identity: String,
	physical_size: Vector2i,
	camera_transform: Transform3D,
	camera_projection: Projection,
	fallback_view_generation: int
) -> Dictionary:
	if (
		view_identity.is_empty()
		or physical_size.x <= 0
		or physical_size.y <= 0
		or fallback_view_generation <= 0
	):
		return {}
	if not is_page_ready_frontier_enabled():
		return {
			"texture_size": physical_size,
			"physical_size": physical_size,
			"effective_render_scale": 1.0,
			"quality_state": "LEGACY",
			"camera_generation": fallback_view_generation
		}
	var state: QualityState = _quality_views.get(view_identity, null)
	if state == null:
		state = QualityState.new()
		_quality_views[view_identity] = state
	var now_msec := Time.get_ticks_msec()
	var changed := (
		not state.initialized
		or state.physical_size != physical_size
		or not _transform_is_equal_approx(
			state.camera_transform,
			camera_transform
		)
		or not _projection_is_equal_approx(
			state.camera_projection,
			camera_projection
		)
	)
	if changed:
		state.initialized = true
		state.camera_transform = camera_transform
		state.camera_projection = camera_projection
		state.physical_size = physical_size
		state.last_change_msec = now_msec
		state.camera_generation += 1
	var settle_delay_seconds := float(
		_v3_policy.get("quality_settle_delay_seconds", 0.25)
	)
	var settle_elapsed_seconds := maxf(
		0.0,
		float(now_msec - state.last_change_msec) * 0.001
	)
	var settled := settle_elapsed_seconds >= settle_delay_seconds
	var scale := float(
		_v3_policy.get(
			"settled_render_scale" if settled else "interactive_render_scale",
			1.0
		)
	)
	scale = clampf(scale, 0.25, 1.0)
	var texture_size := Vector2i(
		maxi(1, int(round(float(physical_size.x) * scale))),
		maxi(1, int(round(float(physical_size.y) * scale)))
	)
	return {
		"texture_size": texture_size,
		"physical_size": physical_size,
		"effective_render_scale": scale,
		"effective_maximum_screen_space_error": (
			_v3_policy.get(
				"settled_maximum_screen_space_error",
				null
			)
			if settled
			else _v3_policy.get(
				"interactive_maximum_screen_space_error",
				null
			)
		),
		"quality_state": "SETTLED" if settled else "INTERACTIVE",
		"enhancement_enabled": (
			settled
			or bool(_v3_policy.get(
				"enable_interactive_enhancement",
				false
			))
		),
		"camera_generation": maxi(1, state.camera_generation),
		"settle_elapsed_seconds": settle_elapsed_seconds
	}

func _view_enhancement_enabled(view_identity: String) -> bool:
	if not is_page_ready_frontier_enabled():
		return false
	if bool(_v3_policy.get("enable_interactive_enhancement", false)):
		return true
	var state: QualityState = _quality_views.get(view_identity, null)
	if state == null or not state.initialized:
		return false
	return (
		float(Time.get_ticks_msec() - state.last_change_msec) * 0.001
		>= float(_v3_policy.get(
			"quality_settle_delay_seconds",
			0.25
		))
	)

func _transform_is_equal_approx(
	left: Transform3D,
	right: Transform3D
) -> bool:
	return (
		left.origin.is_equal_approx(right.origin)
		and left.basis.x.is_equal_approx(right.basis.x)
		and left.basis.y.is_equal_approx(right.basis.y)
		and left.basis.z.is_equal_approx(right.basis.z)
	)

func _projection_is_equal_approx(
	left: Projection,
	right: Projection
) -> bool:
	return (
		left.x.is_equal_approx(right.x)
		and left.y.is_equal_approx(right.y)
		and left.z.is_equal_approx(right.z)
		and left.w.is_equal_approx(right.w)
	)

func get_last_error() -> Dictionary:
	return _last_error.duplicate(true)

func get_latest_telemetry() -> Dictionary:
	return _latest_telemetry.duplicate(true)

func get_frontier_render_token() -> Dictionary:
	if not is_page_ready_frontier_enabled() or _frontier_snapshot.is_empty():
		return {
			"enabled": false,
			"payload_epoch": 0,
			"payload_selection_generation": 0
		}
	return {
		"enabled": true,
		"payload_epoch": _frontier_payload_epoch,
		"payload_selection_generation": int(
			_frontier_snapshot.get(
				"payload_selection_generation_min",
				_frontier_snapshot.get("selection_generation", 0)
			)
		),
		"payload_signature": String(
			_frontier_snapshot.get("payload_signature", "")
		)
	}

func record_cesium_frontier_snapshot(snapshot: Dictionary) -> Error:
	if not is_page_ready_frontier_enabled():
		return _record_error(
			"GDGS_FRONTIER_SNAPSHOT_PROFILE_MISMATCH",
			"record_cesium_frontier_snapshot",
			snapshot
		)
	var snapshot_serial := int(snapshot.get("snapshot_serial", 0))
	var tileset_generation := int(
		snapshot.get("tileset_generation", 0)
	)
	var tileset_node_id := int(snapshot.get("tileset_node_id", 0))
	var selection_generation := int(
		snapshot.get("selection_generation", 0)
	)
	if (
		String(snapshot.get("schema", "")) != FRONTIER_SNAPSHOT_SCHEMA
		or snapshot_serial <= 0
		or tileset_generation <= 0
		or selection_generation <= 0
	):
		return _record_error(
			"GDGS_FRONTIER_SNAPSHOT_INVALID",
			"record_cesium_frontier_snapshot",
			snapshot
		)
	if (
		not _occlusion_profile.is_empty()
		and (
			tileset_node_id <= 0
			or tileset_node_id != int(
				_occlusion_profile.get("tileset_node_id", 0)
			)
			or tileset_generation != int(
				_occlusion_profile.get("tileset_generation", 0)
			)
		)
	):
		return _record_error(
			"GDGS_OCCLUSION_FRONTIER_IDENTITY_MISMATCH",
			"record_cesium_frontier_snapshot",
			{
				"tileset_node_id": tileset_node_id,
				"tileset_generation": tileset_generation,
				"expected_tileset_node_id": int(
					_occlusion_profile.get("tileset_node_id", 0)
				),
				"expected_tileset_generation": int(
					_occlusion_profile.get("tileset_generation", 0)
				)
			}
		)
	var selected_result := _normalize_frontier_string_array(
		snapshot.get("selected_uris", null)
	)
	var render_result := _normalize_frontier_string_array(
		snapshot.get("render_frontier_uris", null)
	)
	var content_uri_result := _normalize_frontier_string_map(
		snapshot.get("content_uri_by_identity", null),
		false
	)
	var priority_result := _normalize_frontier_string_map(
		snapshot.get("priority_by_content_identity", null),
		true
	)
	if (
		not bool(selected_result.get("accepted", false))
		or not bool(render_result.get("accepted", false))
		or not bool(content_uri_result.get("accepted", false))
		or not bool(priority_result.get("accepted", false))
	):
		return _record_error(
			"GDGS_FRONTIER_SNAPSHOT_INVALID",
			"record_cesium_frontier_snapshot",
			{
				"snapshot_serial": snapshot_serial,
				"selected": selected_result,
				"render_frontier": render_result,
				"content_uri": content_uri_result,
				"priority": priority_result
			}
		)
	var normalized := {
		"schema": FRONTIER_SNAPSHOT_SCHEMA,
		"snapshot_serial": snapshot_serial,
		"tileset_node_id": tileset_node_id,
		"tileset_generation": tileset_generation,
		"selection_generation": selection_generation,
		"payload_selection_generation_min": selection_generation,
		"payload_selection_generation_max": selection_generation,
		"selection_complete": bool(
			snapshot.get("selection_complete", false)
		),
		"render_frontier_complete": bool(
			snapshot.get("render_frontier_complete", false)
		),
		"selected_uris": selected_result["value"],
		"render_frontier_uris": render_result["value"],
		"content_uri_by_identity": content_uri_result["value"],
		"priority_by_content_identity": priority_result["value"]
	}
	normalized["payload_signature"] = (
		_frontier_snapshot_payload_signature(normalized)
	)
	var signature := _frontier_snapshot_signature(normalized)
	normalized["signature"] = signature
	var payload_changed := _frontier_snapshot.is_empty()
	if not _frontier_snapshot.is_empty():
		var previous_serial := int(
			_frontier_snapshot.get("snapshot_serial", 0)
		)
		var previous_tileset_generation := int(
			_frontier_snapshot.get("tileset_generation", 0)
		)
		var previous_selection_generation := int(
			_frontier_snapshot.get("selection_generation", 0)
		)
		if tileset_generation < previous_tileset_generation:
			return _record_error(
				"GDGS_FRONTIER_SELECTION_GENERATION_STALE",
				"record_cesium_frontier_snapshot",
				{
					"tileset_generation": tileset_generation,
					"previous_tileset_generation":
						previous_tileset_generation
				}
			)
		if (
			tileset_generation == previous_tileset_generation
			and snapshot_serial < previous_serial
		):
			return _record_error(
				"GDGS_FRONTIER_SNAPSHOT_STALE",
				"record_cesium_frontier_snapshot",
				{
					"snapshot_serial": snapshot_serial,
					"previous_snapshot_serial": previous_serial
				}
			)
		if (
			tileset_generation == previous_tileset_generation
			and snapshot_serial == previous_serial
		):
			if signature != String(
				_frontier_snapshot.get("signature", "")
			):
				return _record_error(
					"GDGS_FRONTIER_SNAPSHOT_CONFLICT",
					"record_cesium_frontier_snapshot",
					{
						"snapshot_serial": snapshot_serial,
						"signature": signature,
						"previous_signature": String(
							_frontier_snapshot.get("signature", "")
						)
					}
				)
			return OK
		if (
			tileset_generation == previous_tileset_generation
			and selection_generation < previous_selection_generation
		):
			return _record_error(
				"GDGS_FRONTIER_SELECTION_GENERATION_STALE",
				"record_cesium_frontier_snapshot",
				{
					"tileset_generation": tileset_generation,
					"selection_generation": selection_generation,
					"previous_tileset_generation":
						previous_tileset_generation,
					"previous_selection_generation":
						previous_selection_generation
				}
			)
		payload_changed = (
			tileset_generation != previous_tileset_generation
			or String(normalized.get("payload_signature", ""))
				!= String(_frontier_snapshot.get("payload_signature", ""))
		)
		if not payload_changed:
			normalized["payload_selection_generation_min"] = int(
				_frontier_snapshot.get(
					"payload_selection_generation_min",
					previous_selection_generation
				)
			)
			normalized["payload_selection_generation_max"] = maxi(
				int(_frontier_snapshot.get(
					"payload_selection_generation_max",
					previous_selection_generation
				)),
				selection_generation
			)
			normalized["signature"] = _frontier_snapshot_signature(normalized)
	if payload_changed:
		_frontier_payload_epoch += 1
	_frontier_snapshot = normalized
	_rebuild_desired_upload_priorities()
	return OK

func advance_cesium_frontier_generation(
	snapshot_serial: int,
	tileset_generation: int,
	selection_generation: int
) -> Error:
	if not is_page_ready_frontier_enabled():
		return _record_error(
			"GDGS_FRONTIER_SNAPSHOT_PROFILE_MISMATCH",
			"advance_cesium_frontier_generation",
			{}
		)
	if _frontier_snapshot.is_empty():
		return _record_error(
			"GDGS_FRONTIER_GENERATION_WITHOUT_SNAPSHOT",
			"advance_cesium_frontier_generation",
			{}
		)
	var previous_serial := int(
		_frontier_snapshot.get("snapshot_serial", 0)
	)
	var previous_tileset_generation := int(
		_frontier_snapshot.get("tileset_generation", 0)
	)
	var previous_selection_generation := int(
		_frontier_snapshot.get("selection_generation", 0)
	)
	if (
		snapshot_serial <= previous_serial
		or tileset_generation != previous_tileset_generation
		or selection_generation <= previous_selection_generation
	):
		return _record_error(
			"GDGS_FRONTIER_GENERATION_INVALID",
			"advance_cesium_frontier_generation",
			{
				"snapshot_serial": snapshot_serial,
				"tileset_generation": tileset_generation,
				"selection_generation": selection_generation,
				"previous_snapshot_serial": previous_serial,
				"previous_tileset_generation":
					previous_tileset_generation,
				"previous_selection_generation":
					previous_selection_generation
			}
		)
	var advanced := _frontier_snapshot.duplicate(false)
	advanced["snapshot_serial"] = snapshot_serial
	advanced["selection_generation"] = selection_generation
	advanced["payload_selection_generation_max"] = selection_generation
	advanced["signature"] = _frontier_snapshot_signature(advanced)
	_frontier_snapshot = advanced
	return OK

func _normalize_frontier_string_array(value: Variant) -> Dictionary:
	if not value is Array:
		return {"accepted": false, "reason": "not_array"}
	var unique: Dictionary = {}
	for item: Variant in value:
		if typeof(item) != TYPE_STRING and typeof(item) != TYPE_STRING_NAME:
			return {"accepted": false, "reason": "non_string_item"}
		var text := String(item)
		if text.is_empty():
			return {"accepted": false, "reason": "empty_item"}
		unique[text] = true
	var normalized: Array[String] = []
	for key: Variant in unique.keys():
		normalized.push_back(String(key))
	normalized.sort()
	return {"accepted": true, "value": normalized}

func _normalize_frontier_string_map(
	value: Variant,
	validate_priority: bool
) -> Dictionary:
	if not value is Dictionary:
		return {"accepted": false, "reason": "not_dictionary"}
	var normalized: Dictionary = {}
	for key_value: Variant in (value as Dictionary).keys():
		if (
			typeof(key_value) != TYPE_STRING
			and typeof(key_value) != TYPE_STRING_NAME
		):
			return {"accepted": false, "reason": "non_string_key"}
		var key := String(key_value)
		var mapped_value: Variant = (value as Dictionary)[key_value]
		if (
			(typeof(mapped_value) != TYPE_STRING
				and typeof(mapped_value) != TYPE_STRING_NAME)
			or key.is_empty()
			or String(mapped_value).is_empty()
		):
			return {"accepted": false, "reason": "invalid_mapping"}
		var mapped := String(mapped_value)
		if validate_priority and not UPLOAD_PRIORITY_TIERS.has(mapped):
			return {"accepted": false, "reason": "unknown_priority"}
		normalized[key] = mapped
	return {"accepted": true, "value": normalized}

func _frontier_snapshot_signature(snapshot: Dictionary) -> String:
	var tokens := PackedStringArray([
		String(snapshot.get("payload_signature", "")),
		str(int(snapshot.get("snapshot_serial", 0))),
		str(int(snapshot.get("tileset_node_id", 0))),
		str(int(snapshot.get("tileset_generation", 0))),
		str(int(snapshot.get("selection_generation", 0))),
	])
	return "\n".join(tokens).sha256_text()

func _frontier_snapshot_payload_signature(
	snapshot: Dictionary
) -> String:
	var tokens := PackedStringArray([
		String(snapshot.get("schema", "")),
		str(int(snapshot.get("tileset_node_id", 0))),
		str(bool(snapshot.get("selection_complete", false))),
		str(bool(snapshot.get("render_frontier_complete", false))),
	])
	for uri: Variant in snapshot.get("selected_uris", []):
		tokens.push_back("selected=" + String(uri))
	for uri: Variant in snapshot.get("render_frontier_uris", []):
		tokens.push_back("frontier=" + String(uri))
	for map_name: String in [
		"content_uri_by_identity",
		"priority_by_content_identity",
	]:
		var mapping: Dictionary = snapshot.get(map_name, {})
		var keys: Array = mapping.keys()
		keys.sort()
		for key: Variant in keys:
			tokens.push_back(
				"%s:%s=%s" % [map_name, String(key), String(mapping[key])]
			)
	return "\n".join(tokens).sha256_text()

func _rebuild_desired_upload_priorities() -> void:
	if _frontier_snapshot.is_empty():
		return
	var generation := int(
		_frontier_snapshot.get("selection_generation", 0)
	)
	var priorities: Dictionary = _frontier_snapshot.get(
		"priority_by_content_identity",
		{}
	)
	for base_value: Variant in _pages.values():
		if not base_value is PageState:
			continue
		var base_page: PageState = base_value
		_set_desired_upload_priority(
			base_page,
			String(priorities.get(
				base_page.content_identity,
				UPLOAD_PRIORITY_PRELOAD
			)),
			generation
		)
		if base_page.enhancement != null:
			var enhancement: PageState = base_page.enhancement
			_set_desired_upload_priority(
				enhancement,
				String(priorities.get(
					enhancement.content_identity,
					UPLOAD_PRIORITY_PRELOAD
				)),
				generation
			)

func _set_desired_upload_priority(
	page: PageState,
	priority: String,
	generation: int
) -> void:
	page.desired_upload_priority_tier = (
		priority if UPLOAD_PRIORITY_TIERS.has(priority)
		else UPLOAD_PRIORITY_PRELOAD
	)
	page.desired_upload_priority_generation = maxi(0, generation)

func record_responsive_frame_telemetry(frame: Dictionary) -> void:
	if not is_page_ready_frontier_enabled() or frame.is_empty():
		return
	var admission := (
		Dictionary(_latest_telemetry.get("admission", {})).duplicate(true)
		if String(_latest_telemetry.get("schema", ""))
			== "gdspatial.gaussian.responsive_streaming_telemetry.v1"
		else _latest_telemetry.duplicate(true)
	)
	var base_ready_pages := 0
	var enhancement_ready_pages := 0
	var base_resident_bytes := 0
	var enhancement_resident_bytes := 0
	var current_frame := int(Engine.get_frames_drawn())
	for page_value: Variant in _pages.values():
		if not page_value is PageState:
			continue
		var page: PageState = page_value
		base_resident_bytes += page.unaligned_bytes
		if page.state == PAGE_READY:
			base_ready_pages += 1
		if page.enhancement != null:
			var enhancement: PageState = page.enhancement
			enhancement_resident_bytes += enhancement.unaligned_bytes
			if enhancement.state == PAGE_READY:
				enhancement_ready_pages += 1
	var frame_selection_generation := int(
		frame.get("selection_generation", 0)
	)
	var snapshot_selection_generation := int(
		_frontier_snapshot.get("selection_generation", 0)
	)
	var payload_selection_generation_min := int(
		_frontier_snapshot.get(
			"payload_selection_generation_min",
			snapshot_selection_generation
		)
	)
	var payload_selection_generation_max := int(
		_frontier_snapshot.get(
			"payload_selection_generation_max",
			snapshot_selection_generation
		)
	)
	var frontier_snapshot_current := (
		not _frontier_snapshot.is_empty()
		and (
			frame_selection_generation <= 0
			or (
				frame_selection_generation
					>= payload_selection_generation_min
				and frame_selection_generation
					<= payload_selection_generation_max
			)
		)
	)
	var frontier_snapshot_ahead := (
		not _frontier_snapshot.is_empty()
		and frame_selection_generation > 0
		and payload_selection_generation_min
			> frame_selection_generation
	)
	var selected_uris: Variant = null
	var render_frontier_uris: Variant = null
	var displayed_page_uris: Variant = null
	var displayed_identities: Array = Array(
		frame.get("displayed_content_identities", [])
	).duplicate(true)
	var oldest_ready_base_age_frames: Variant = null
	var ready_age_complete := true
	var oldest_ready_age := 0
	for identity_value: Variant in displayed_identities:
		var displayed_page: PageState = _find_page_by_identity(
			String(identity_value)
		)
		if (
			displayed_page == null
			or displayed_page.layout_version
				== PAGE_LAYOUT_COMPACT_ENHANCEMENT
			or displayed_page.state != PAGE_READY
			or displayed_page.ready_frame < 0
		):
			ready_age_complete = false
			break
		oldest_ready_age = maxi(
			oldest_ready_age,
			current_frame - displayed_page.ready_frame
		)
	if ready_age_complete and not displayed_identities.is_empty():
		oldest_ready_base_age_frames = oldest_ready_age
	var scheduler_age: Variant = null
	if not _upload_scheduler_telemetry.is_empty():
		var scheduler_age_value: Variant = (
			_upload_scheduler_telemetry.get(
				"oldest_queue_age_frames_by_tier",
				null
			)
		)
		if scheduler_age_value is Dictionary:
			scheduler_age = (
				scheduler_age_value as Dictionary
			).duplicate(true)
	var native_snapshot: Dictionary = {}
	if _native_runtime != null and is_instance_valid(_native_runtime):
		native_snapshot = _native_runtime.call(&"snapshot")
	var pending_completion_count: Variant = null
	if native_snapshot.has("pending_completion_proofs"):
		pending_completion_count = int(
			native_snapshot.get("pending_completion_proofs", 0)
		)
	var unavailable := {
		"selected_uris": "GDGS_FRONTIER_SNAPSHOT_UNAVAILABLE",
		"render_frontier_uris":
			"GDGS_FRONTIER_SNAPSHOT_UNAVAILABLE",
		"displayed_page_uris":
			"GDGS_FRONTIER_SNAPSHOT_UNAVAILABLE",
		"oldest_queue_age_frames_by_tier":
			"GDGS_QUEUE_AGE_TELEMETRY_UNAVAILABLE",
		"projection_gpu_usec": "GDGS_GPU_TIMING_SAMPLE_UNAVAILABLE",
		"sort_or_range_gpu_usec":
			"GDGS_GPU_TIMING_SAMPLE_UNAVAILABLE",
		"compositor_gpu_usec": "GDGS_GPU_TIMING_SAMPLE_UNAVAILABLE",
		"pending_completion_count":
			"GDGS_NATIVE_COMPLETION_SNAPSHOT_UNAVAILABLE",
		"oldest_ready_base_age_frames":
			"GDGS_RENDER_FRONTIER_READY_AGE_UNAVAILABLE"
	}
	if frontier_snapshot_current:
		if bool(_frontier_snapshot.get("selection_complete", false)):
			selected_uris = Array(
				_frontier_snapshot.get("selected_uris", [])
			).duplicate(true)
			unavailable.erase("selected_uris")
		else:
			unavailable["selected_uris"] = (
				"GDGS_CESIUM_SELECTION_SNAPSHOT_INCOMPLETE"
			)
		if bool(
			_frontier_snapshot.get("render_frontier_complete", false)
		):
			render_frontier_uris = Array(
				_frontier_snapshot.get("render_frontier_uris", [])
			).duplicate(true)
			unavailable.erase("render_frontier_uris")
		else:
			unavailable["render_frontier_uris"] = (
				"GDGS_RENDER_FRONTIER_SNAPSHOT_INCOMPLETE"
			)
		var content_uri_by_identity: Dictionary = (
			_frontier_snapshot.get("content_uri_by_identity", {})
		)
		var displayed_uri_set: Dictionary = {}
		var displayed_mapping_complete := true
		for identity_value: Variant in displayed_identities:
			var identity := String(identity_value)
			if (
				identity.is_empty()
				or not content_uri_by_identity.has(identity)
			):
				displayed_mapping_complete = false
				break
			displayed_uri_set[String(
				content_uri_by_identity[identity]
			)] = true
		if displayed_mapping_complete:
			var mapped_uris: Array[String] = []
			for uri_value: Variant in displayed_uri_set.keys():
				mapped_uris.push_back(String(uri_value))
			mapped_uris.sort()
			displayed_page_uris = mapped_uris
			unavailable.erase("displayed_page_uris")
		else:
			unavailable["displayed_page_uris"] = (
				"GDGS_DISPLAYED_PAGE_URI_MAPPING_INCOMPLETE"
			)
	elif frontier_snapshot_ahead:
		unavailable["selected_uris"] = (
			"GDGS_FRONTIER_SNAPSHOT_AHEAD_OF_RENDERED_FRAME"
		)
		unavailable["render_frontier_uris"] = (
			"GDGS_FRONTIER_SNAPSHOT_AHEAD_OF_RENDERED_FRAME"
		)
		unavailable["displayed_page_uris"] = (
			"GDGS_FRONTIER_SNAPSHOT_AHEAD_OF_RENDERED_FRAME"
		)
	elif not _frontier_snapshot.is_empty():
		unavailable["selected_uris"] = (
			"GDGS_FRONTIER_SNAPSHOT_STALE"
		)
		unavailable["render_frontier_uris"] = (
			"GDGS_FRONTIER_SNAPSHOT_STALE"
		)
		unavailable["displayed_page_uris"] = (
			"GDGS_FRONTIER_SNAPSHOT_STALE"
		)
	if scheduler_age != null:
		unavailable.erase("oldest_queue_age_frames_by_tier")
	if pending_completion_count != null:
		unavailable.erase("pending_completion_count")
	if oldest_ready_base_age_frames != null:
		unavailable.erase("oldest_ready_base_age_frames")
	var maximum_pairs_per_tile: Variant = admission.get(
		"maximum_pairs_per_tile",
		null
	)
	if maximum_pairs_per_tile == null:
		unavailable["maximum_pairs_per_tile"] = (
			"GDGS_COMPOSITOR_PROOF_PENDING"
		)
	var compositor_denial_reason: Variant = admission.get(
		"compositor_denial_reason",
		null
	)
	if compositor_denial_reason == null:
		unavailable["compositor_denial_reason"] = (
			"GDGS_COMPOSITOR_PROOF_PENDING"
		)
	if frame.get("presented_camera_generation", null) == null:
		unavailable["presented_camera_generation"] = (
			"GDGS_FIRST_PRESENTATION_PENDING"
		)
		unavailable["presented_camera_age_frames"] = (
			"GDGS_FIRST_PRESENTATION_PENDING"
		)
	elif frame.get("presented_camera_age_frames", null) == null:
		unavailable["presented_camera_age_frames"] = (
			"GDGS_PRESENTED_CAMERA_FRAME_UNAVAILABLE"
		)
	if frame.get("effective_maximum_screen_space_error", null) == null:
		unavailable["effective_maximum_screen_space_error"] = (
			"GDGS_EFFECTIVE_SSE_UNAVAILABLE"
		)
	_latest_telemetry = {
		"schema":
			"gdspatial.gaussian.responsive_streaming_telemetry.v1",
		"profile_identity": String(
			_streaming_profile.get("profile_identity", "")
		),
		"frontier_snapshot_serial": (
			int(_frontier_snapshot.get("snapshot_serial", 0))
			if not _frontier_snapshot.is_empty()
			else null
		),
		"tileset_generation": (
			int(_frontier_snapshot.get("tileset_generation", 0))
			if not _frontier_snapshot.is_empty()
			else null
		),
		"selection_generation": (
			snapshot_selection_generation
			if not _frontier_snapshot.is_empty()
			else null
		),
		"payload_selection_generation_min": (
			payload_selection_generation_min
			if not _frontier_snapshot.is_empty()
			else null
		),
		"payload_selection_generation_max": (
			payload_selection_generation_max
			if not _frontier_snapshot.is_empty()
			else null
		),
		"frontier_payload_epoch": (
			_frontier_payload_epoch
			if not _frontier_snapshot.is_empty()
			else null
		),
		"displayed_frontier_payload_epoch": frame.get(
			"frontier_payload_epoch",
			null
		),
		"displayed_selection_generation": (
			frame_selection_generation
			if frame_selection_generation > 0
			else null
		),
		"selected_uris": selected_uris,
		"render_frontier_uris": render_frontier_uris,
		"displayed_page_uris": displayed_page_uris,
		"displayed_content_identities": displayed_identities,
		"camera_generation": int(
			frame.get("camera_generation", 0)
		),
		"presented_camera_generation": frame.get(
			"presented_camera_generation",
			null
		),
		"presented_camera_age_frames": frame.get(
			"presented_camera_age_frames",
			null
		),
		"quality_state": String(frame.get("quality_state", "")),
		"effective_maximum_screen_space_error": frame.get(
			"effective_maximum_screen_space_error",
			null
		),
		"effective_render_scale": float(
			frame.get("effective_render_scale", 1.0)
		),
		"settle_elapsed_seconds": float(
			frame.get("settle_elapsed_seconds", 0.0)
		),
		"base_ready_pages": base_ready_pages,
		"enhancement_ready_pages": enhancement_ready_pages,
		"base_resident_bytes": base_resident_bytes,
		"enhancement_resident_bytes": enhancement_resident_bytes,
		"upload_bytes_this_frame": (
			_native_last_upload_frame_bytes
			if _native_last_upload_frame == current_frame
			else 0
		),
		"oldest_ready_base_age_frames":
			oldest_ready_base_age_frames,
		"oldest_queue_age_frames_by_tier": scheduler_age,
		"queued_upload_count_by_priority": Dictionary(
			_upload_scheduler_telemetry.get(
				"queued_upload_count_by_priority",
				{}
			)
		).duplicate(true),
		"queued_upload_bytes_by_priority": Dictionary(
			_upload_scheduler_telemetry.get(
				"queued_upload_bytes_by_priority",
				{}
			)
		).duplicate(true),
		"submitted_slice_count_by_priority": Dictionary(
			_upload_scheduler_telemetry.get(
				"submitted_slice_count_by_priority",
				{}
			)
		).duplicate(true),
		"starved_frame_count_by_priority": Dictionary(
			_upload_scheduler_telemetry.get(
				"starved_frame_count_by_priority",
				{}
			)
		).duplicate(true),
		"upload_priority_update_count": int(
			_upload_scheduler_telemetry.get(
				"upload_priority_update_count",
				0
			)
		),
		"stale_upload_priority_update_count": int(
			_upload_scheduler_telemetry.get(
				"stale_upload_priority_update_count",
				0
			)
		),
		"conflicting_upload_priority_update_count": int(
			_upload_scheduler_telemetry.get(
				"conflicting_upload_priority_update_count",
				0
			)
		),
		"emitted_pairs": int(admission.get("emitted_pairs", 0)),
		"maximum_pairs_per_tile": maximum_pairs_per_tile,
		"compositor_denial_reason": compositor_denial_reason,
		"projection_gpu_usec": null,
		"sort_or_range_gpu_usec": null,
		"compositor_gpu_usec": null,
		"publication_serial": int(
			frame.get("publication_serial", 0)
		),
		"occlusion_query": Dictionary(
			frame.get("occlusion_query", {})
		).duplicate(true),
		"occlusion_registry": Dictionary(
			native_snapshot.get("occlusion_registry", {})
		).duplicate(true),
		"pending_completion_count": pending_completion_count,
		"unavailable_reasons": unavailable,
		"admission": admission
	}

func record_admission_snapshot(
	state: ViewState,
	snapshot: Dictionary
) -> void:
	if state != null:
		state.last_admission = snapshot.duplicate(true)
	_latest_telemetry = snapshot.duplicate(true)
	if (
		not bool(snapshot.get("accepted", false))
		and String(snapshot.get("error_id", ""))
			== "GDGS_PAIR_CAPACITY_EXCEEDED"
	):
		_atomic_group_rejection_count += 1

func note_retained_submission() -> void:
	_retained_submission_count += 1

func poll_native_runtime() -> void:
	_poll_native_runtime()

func commit_resident_pages(candidates: Array) -> Error:
	var keep_page_ids: Dictionary = {}
	for candidate_value: Variant in candidates:
		if candidate_value is Dictionary:
			keep_page_ids[int(candidate_value.get("page_id", 0))] = true
	for page_id: Variant in _pages.keys():
		if keep_page_ids.has(page_id):
			continue
		var page: PageState = _pages.get(page_id, null)
		if page == null:
			continue
		var retirement_error := _retire_page(page)
		if retirement_error != OK:
			return retirement_error
	return OK

func get_residency_snapshot() -> Dictionary:
	var ready_pages := 0
	var uploading_pages := 0
	var resident_bytes := 0
	var resident_class_bytes := 0
	var base_ready_pages := 0
	var enhancement_ready_pages := 0
	var base_resident_bytes := 0
	var enhancement_resident_bytes := 0
	var page_table: Array[Dictionary] = []
	var page_ids: Array = _pages.keys()
	page_ids.sort()
	for page_id: Variant in page_ids:
		var page: PageState = _pages[page_id]
		if page.state == PAGE_READY:
			ready_pages += 1
		elif page.state == PAGE_UPLOADING:
			uploading_pages += 1
		resident_bytes += page.unaligned_bytes
		resident_class_bytes += page.class_bytes
		base_resident_bytes += page.unaligned_bytes
		if page.state == PAGE_READY:
			base_ready_pages += 1
		var page_snapshot := {
			"page_id": page.page_id,
			"content_identity": page.content_identity,
			"content_hash": page.content_hash,
			"point_count": page.point_count,
			"layout_version": page.layout_version,
			"shader_version": page.shader_version,
			"sh_degree": page.sh_degree,
			"generation": page.generation,
			"state": page.state,
			"resident_bytes": page.unaligned_bytes,
			"class_bytes": page.class_bytes,
			"buffer_valid": (
				page.descriptor != null
				and page.descriptor.rid.is_valid()
			)
		}
		if page.enhancement != null:
			var enhancement: PageState = page.enhancement
			if enhancement.state == PAGE_READY:
				enhancement_ready_pages += 1
			elif enhancement.state == PAGE_UPLOADING:
				uploading_pages += 1
			enhancement_resident_bytes += enhancement.unaligned_bytes
			resident_bytes += enhancement.unaligned_bytes
			resident_class_bytes += enhancement.class_bytes
			page_snapshot["enhancement"] = {
				"content_identity": enhancement.content_identity,
				"generation": enhancement.generation,
				"state": enhancement.state,
				"resident_bytes": enhancement.unaligned_bytes,
				"class_bytes": enhancement.class_bytes,
				"layout_version": enhancement.layout_version,
				"shader_version": enhancement.shader_version,
				"sh_degree": enhancement.sh_degree,
				"buffer_valid": (
					enhancement.descriptor != null
					and enhancement.descriptor.rid.is_valid()
				)
			}
		page_table.push_back(page_snapshot)
	var retiring_pages: Array[Dictionary] = []
	var retirement_keys: Array = _retiring_pages.keys()
	retirement_keys.sort()
	for retirement_key: Variant in retirement_keys:
		var retirement: Dictionary = (
			_retiring_pages[retirement_key] as Dictionary
		).duplicate(true)
		retirement["retirement_key"] = String(retirement_key)
		retiring_pages.push_back(retirement)
	var committed_views: Array[Dictionary] = []
	var view_identities: Array = _views.keys()
	view_identities.sort()
	for view_identity_value: Variant in view_identities:
		var state: ViewState = _views[view_identity_value]
		var committed_page_ids: Array[int] = []
		var committed_content_identities: Array[String] = []
		for reference_value: Variant in state.active_references:
			if not reference_value is Dictionary:
				continue
			var reference: Dictionary = reference_value
			committed_page_ids.push_back(
				int(reference.get("page_id", 0))
			)
			committed_content_identities.push_back(
				String(reference.get("content_identity", ""))
			)
		committed_page_ids.sort()
		committed_content_identities.sort()
		committed_views.push_back({
			"view_identity": state.view_identity,
			"view_generation": state.view_generation,
			"selection_generation": state.selection_generation,
			"committed": state.committed,
			"has_complete_submission": state.has_complete_submission,
			"texture_size": state.texture_size,
			"page_ids": committed_page_ids,
			"content_identities": committed_content_identities,
			"logical_point_count": state.logical_point_count,
			"scratch_point_capacity":
				state.scratch_point_capacity,
			"render_batch_count": state.render_batch_count,
			"raster_reference_count":
				state.raster_reference_count,
			"behind_camera_culled_reference_count":
				state.behind_camera_culled_reference_count,
			"raster_point_count": state.raster_point_count,
			"accounted_workspace_bytes":
				state.accounted_workspace_bytes,
			"speculative_render_target_enabled":
				state.speculative_render_target_enabled,
			"render_target_count": state.render_target_count,
			"visible_render_target_index":
				state.visible_render_target_index,
			"pending_readback_count":
				state.group_readbacks.size(),
			"last_published_group_serial":
				state.last_published_group_serial,
			"last_speculative_submission_serial":
				state.last_speculative_submission_serial,
			"publication_serial_lag": maxi(
				0,
				state.last_speculative_submission_serial
					- state.last_published_group_serial
			),
			"maximum_publication_serial_lag":
				state.maximum_publication_serial_lag,
			"maximum_pending_readback_count":
				state.maximum_pending_readback_count,
			"pending_occlusion_query_count":
				state.occlusion_query_readbacks.size(),
			"occlusion_summary_enabled":
				state.occlusion_summary_enabled,
			"occlusion_summary_grid":
				state.occlusion_summary_grid,
			"occlusion_summary_bytes":
				state.occlusion_summary_bytes,
			"occlusion_tileset_node_id":
				state.occlusion_tileset_node_id,
			"occlusion_tileset_generation":
				state.occlusion_tileset_generation,
			"occlusion_policy_identity":
				state.occlusion_policy_identity,
			"last_published_gpu_completion_token":
				state.last_published_gpu_completion_token,
			"maximum_pending_occlusion_query_count":
				state.maximum_pending_occlusion_query_count,
			"occlusion_query_submission_count":
				state.occlusion_query_submission_count,
			"occlusion_query_completion_count":
				state.occlusion_query_completion_count,
			"occlusion_query_failure_count":
				state.occlusion_query_failure_count,
			"speculative_submission_count":
				state.speculative_submission_count,
			"speculative_publication_count":
				state.speculative_publication_count,
			"speculative_rejection_count":
				state.speculative_rejection_count,
			"last_group_completion_result":
				state.last_group_completion_result.duplicate(true),
			"candidate_build_phase": state.candidate_build_phase,
			"candidate_build_batch_index":
				state.candidate_build_batch_index,
			"candidate_build_batch_count":
				state.candidate_build_batches.size(),
			"candidate_build_completed_phase_units":
				state.candidate_build_completed_phase_units,
			"candidate_build_group_serial":
				state.candidate_build_group_serial,
			"candidate_build_view_generation":
				state.candidate_build_view_generation,
			"candidate_build_frontier_payload_epoch":
				state.candidate_build_frontier_payload_epoch,
			"candidate_build_frontier_selection_generation":
				state.candidate_build_frontier_selection_generation,
			"candidate_build_render_target_index":
				state.candidate_build_render_target_index,
			"candidate_fallback_refresh_view_generation":
				state.candidate_fallback_refresh_view_generation,
			"group_active_serial": state.group_active_serial,
			"group_active_view_generation":
				state.group_active_view_generation,
			"group_active_frontier_payload_epoch":
				state.group_active_frontier_payload_epoch,
			"group_active_selection_generation":
				state.group_active_selection_generation,
			"group_active_camera_frame":
				state.group_active_camera_frame,
			"last_complete_camera_valid":
				state.last_complete_camera_valid,
			"last_complete_camera_world_position":
				state.last_complete_camera_world_position,
			"last_complete_frontier_payload_epoch":
				state.last_complete_frontier_payload_epoch,
			"last_complete_selection_generation":
				state.last_complete_selection_generation,
		})
	var candidate_views: Array[Dictionary] = []
	var candidate_identities: Array = _candidate_views.keys()
	candidate_identities.sort()
	for view_identity_value: Variant in candidate_identities:
		var candidate: ViewState = _candidate_views[
			view_identity_value
		]
		candidate_views.push_back({
			"view_identity": candidate.view_identity,
			"view_generation": candidate.view_generation,
			"registry_revision": candidate.registry_revision,
			"active_reference_count": candidate.active_references.size(),
			"logical_point_count": candidate.logical_point_count,
			"scratch_point_capacity": candidate.scratch_point_capacity,
			"raster_point_count": candidate.raster_point_count,
			"accounted_workspace_bytes":
				candidate.accounted_workspace_bytes,
			"selection_generation":
				candidate.selection_generation,
			"selection_signature":
				candidate.selection_signature,
			"build_phase": candidate.candidate_build_phase,
			"build_batch_index":
				candidate.candidate_build_batch_index,
			"build_batch_count":
				candidate.candidate_build_batches.size(),
			"build_group_serial":
				candidate.candidate_build_group_serial,
			"build_frontier_payload_epoch":
				candidate.candidate_build_frontier_payload_epoch,
			"build_frontier_selection_generation":
				candidate.candidate_build_frontier_selection_generation,
			"build_restart_required":
				candidate.candidate_build_restart_required,
			"completed_phase_units":
				candidate.candidate_build_completed_phase_units,
			"restart_count":
				candidate.candidate_build_restart_count,
			"fallback_refresh_submitted":
				candidate.candidate_fallback_refresh_submitted,
			"fallback_refresh_view_generation":
				candidate.candidate_fallback_refresh_view_generation,
			"group_readback_pending":
				candidate.group_readback_pending,
			"pending_occlusion_query_count":
				candidate.occlusion_query_readbacks.size(),
			"occlusion_query_submission_count":
				candidate.occlusion_query_submission_count,
			"occlusion_query_completion_count":
				candidate.occlusion_query_completion_count,
			"occlusion_query_failure_count":
				candidate.occlusion_query_failure_count,
		})
	var deferred_view_workspace_bytes := 0
	for deferred_value: Variant in _deferred_view_cleanup.values():
		if deferred_value is ViewState:
			var deferred_state: ViewState = deferred_value
			deferred_view_workspace_bytes += maxi(
				0,
				deferred_state.accounted_workspace_bytes
			)
	var quality_views: Array[Dictionary] = []
	var quality_view_identities: Array = _quality_views.keys()
	quality_view_identities.sort()
	var quality_now_msec := Time.get_ticks_msec()
	var quality_settle_delay_seconds := float(
		_v3_policy.get("quality_settle_delay_seconds", 0.25)
	)
	for view_identity_value: Variant in quality_view_identities:
		var quality: QualityState = _quality_views[
			view_identity_value
		]
		var settle_elapsed_seconds := maxf(
			0.0,
			float(quality_now_msec - quality.last_change_msec) * 0.001
		)
		quality_views.push_back({
			"view_identity": String(view_identity_value),
			"initialized": quality.initialized,
			"camera_generation": quality.camera_generation,
			"camera_transform": quality.camera_transform,
			"camera_projection": quality.camera_projection,
			"camera_world_position": quality.camera_transform.origin,
			"physical_size": quality.physical_size,
			"last_change_msec": quality.last_change_msec,
			"settle_elapsed_seconds": settle_elapsed_seconds,
			"settled": (
				quality.initialized
				and settle_elapsed_seconds >= quality_settle_delay_seconds
			),
		})
	var snapshot := {
		"schema": "gdgs-paged-residency-snapshot-v1",
		"page_count": _pages.size(),
		"ready_page_count": ready_pages,
		"uploading_page_count": uploading_pages,
		"retiring_page_count": _retiring_pages.size(),
		"resident_bytes": resident_bytes,
		"resident_class_bytes": resident_class_bytes,
		"base_ready_pages": base_ready_pages,
		"enhancement_ready_pages": enhancement_ready_pages,
		"base_resident_bytes": base_resident_bytes,
		"enhancement_resident_bytes": enhancement_resident_bytes,
		"view_count": _views.size(),
		"candidate_view_count": _candidate_views.size(),
		"deferred_view_cleanup_count":
			_deferred_view_cleanup.size(),
		"deferred_view_workspace_bytes":
			deferred_view_workspace_bytes,
		"atomic_group_rejection_count":
			_atomic_group_rejection_count,
		"retained_submission_count": _retained_submission_count,
		"page_table": page_table,
		"retiring_pages": retiring_pages,
		"committed_views": committed_views,
		"candidate_views": candidate_views,
		"quality_views": quality_views,
		"configured_view_limits": get_configured_view_limits(),
		"workspace_budget_bytes": _workspace_budget_bytes,
		"streaming_profile_identity": String(
			_streaming_profile.get("profile_identity", "")
		),
		"hole_tolerant_candidate_progress_enabled":
			is_hole_tolerant_candidate_progress_enabled(),
		"latest_telemetry": _latest_telemetry.duplicate(true),
		"transition": get_transition_snapshot(),
		"last_error": _last_error.duplicate(true)
	}
	if is_page_ready_frontier_enabled():
		snapshot["page_ready_frontier_enabled"] = true
		snapshot["v3_policy"] = _v3_policy.duplicate(true)
		snapshot["frontier_render_token"] = get_frontier_render_token()
	if (
		String(_streaming_profile.get("profile_identity", ""))
			== "gdspatial.gaussian.streaming_profile.v4"
	):
		snapshot["hierarchical_chunk_frontier_enabled"] = true
		snapshot["v4_policy"] = _v4_policy.duplicate(true)
	if _native_runtime != null and is_instance_valid(_native_runtime):
		snapshot["native_snapshot"] = _native_runtime.call(&"snapshot")
	return snapshot

func begin_group_submission(
	state: ViewState,
	batch_count: int,
	acquire_speculative_target: bool = false,
	submission_view_generation: int = 0,
	submission_frontier_payload_epoch: int = 0,
	submission_selection_generation: int = 0
) -> Dictionary:
	if (
		_shutting_down
		or state == null
		or state.context == null
		or batch_count <= 0
		or not state.descriptors.has("telemetry")
	):
		return {
			"accepted": false,
			"error_id": "GDGS_GROUP_SUBMISSION_STATE_INVALID"
		}
	var render_target_index := -1
	if acquire_speculative_target:
		render_target_index = _find_free_render_target(state)
	# Non-speculative candidate construction still owns a single unresolved
	# group. Committed speculative refreshes may overlap only when a distinct
	# budget-accounted target is free.
	if (
		(acquire_speculative_target and render_target_index < 0)
		or (
			not acquire_speculative_target
			and state.group_readback_pending
		)
	):
		return {
			"accepted": false,
			"pending": true,
			"error_id": "GDGS_GROUP_ADMISSION_PENDING",
			"submission_serial": state.group_readback_serial,
			"pending_readback_count":
				state.group_readbacks.size(),
			"render_target_count": state.render_target_count
		}
	var serial := state.group_next_serial
	if serial <= 0 or serial > 0x7fff_ffff:
		if state.group_readback_pending:
			return {
				"accepted": false,
				"error_id": "GDGS_GROUP_SUBMISSION_SERIAL_EXHAUSTED"
			}
		serial = 1
	var active_view_generation := (
		submission_view_generation
		if submission_view_generation > 0
		else state.view_generation
	)
	if active_view_generation <= 0:
		return {
			"accepted": false,
			"error_id": "GDGS_GROUP_VIEW_GENERATION_INVALID"
		}
	var group_bytes := PackedByteArray()
	group_bytes.resize(Capacity.GROUP_TELEMETRY_BYTES)
	group_bytes.fill(0)
	group_bytes.encode_u32(
		0,
		Capacity.GROUP_TELEMETRY_LAYOUT_VERSION
	)
	group_bytes.encode_u32(4, serial)
	group_bytes.encode_u32(
		8,
		active_view_generation & 0xffff_ffff
	)
	group_bytes.encode_u32(12, batch_count)
	var update_error: Error = state.context.device.buffer_update(
		state.descriptors["telemetry"].rid,
		Capacity.GROUP_TELEMETRY_OFFSET_BYTES,
		group_bytes.size(),
		group_bytes
	)
	if update_error != OK:
		return {
			"accepted": false,
			"error_id": "GDGS_GROUP_TELEMETRY_INITIALIZE_FAILED",
			"detail": update_error
		}
	state.group_active_serial = serial
	state.group_active_view_generation = active_view_generation
	state.group_active_frontier_payload_epoch = maxi(
		0,
		submission_frontier_payload_epoch
	)
	state.group_active_selection_generation = maxi(
		0,
		submission_selection_generation
	)
	state.group_active_camera_frame = int(Engine.get_frames_drawn())
	state.group_expected_batch_count = batch_count
	state.group_next_serial = serial + 1
	return {
		"accepted": true,
		"submission_serial": serial,
		"batch_count": batch_count,
		"render_target_index": render_target_index
	}

func _find_free_render_target(state: ViewState) -> int:
	if (
		state == null
		or not state.speculative_render_target_enabled
		or state.render_target_count < 2
	):
		return -1
	var owned_targets: Dictionary = {
		state.visible_render_target_index: true
	}
	for metadata_value: Variant in state.group_readbacks.values():
		if metadata_value is Dictionary:
			var metadata: Dictionary = metadata_value
			var target_index := int(
				metadata.get("render_target_index", -1)
			)
			if target_index >= 0:
				owned_targets[target_index] = true
	for target_index in state.render_target_count:
		if not owned_targets.has(target_index):
			return target_index
	return -1

func _refresh_group_readback_compatibility(
	state: ViewState
) -> void:
	if state == null:
		return
	state.group_readback_pending = not state.group_readbacks.is_empty()
	if not state.group_readback_pending:
		state.group_readback_serial = 0
		state.group_readback_view_generation = 0
		state.group_readback_expected_batch_count = 0
		state.group_readback_camera_world_position = Vector3.ZERO
		state.group_readback_depth_capture_alpha = 0.5
		state.group_readback_render_target_index = -1
		return
	var serials: Array = state.group_readbacks.keys()
	serials.sort()
	var oldest_serial := int(serials[0])
	var metadata: Dictionary = state.group_readbacks[oldest_serial]
	state.group_readback_serial = oldest_serial
	state.group_readback_view_generation = int(
		metadata.get("view_generation", 0)
	)
	state.group_readback_expected_batch_count = int(
		metadata.get("expected_batch_count", 0)
	)
	state.group_readback_camera_projection = metadata.get(
		"camera_projection",
		Projection()
	)
	state.group_readback_camera_view = metadata.get(
		"camera_view",
		Projection()
	)
	state.group_readback_camera_world_position = metadata.get(
		"camera_world_position",
		Vector3.ZERO
	)
	state.group_readback_depth_capture_alpha = float(
		metadata.get("depth_capture_alpha", 0.5)
	)
	state.group_readback_render_target_index = int(
		metadata.get("render_target_index", -1)
	)

func request_group_admission_readback(
	state: ViewState,
	submission_serial: int,
	render_target_index: int = -1
) -> Dictionary:
	if (
		_shutting_down
		or state == null
		or state.context == null
		or submission_serial <= 0
		or submission_serial != state.group_active_serial
		or not state.descriptors.has("telemetry")
	):
		return {
			"accepted": false,
			"error_id": "GDGS_GROUP_READBACK_STATE_INVALID"
		}
	if state.group_readbacks.has(submission_serial):
		return {
			"accepted": true,
			"scheduled": false,
			"already_pending": true,
			"submission_serial": submission_serial
		}
	if (
		render_target_index >= state.render_target_count
		or (
			render_target_index >= 0
			and render_target_index
				== state.visible_render_target_index
		)
	):
		return {
			"accepted": false,
			"error_id": "GDGS_GROUP_READBACK_TARGET_INVALID",
			"render_target_index": render_target_index,
			"visible_render_target_index":
				state.visible_render_target_index,
			"render_target_count": state.render_target_count
		}
	var metadata := {
		"view_generation": state.group_active_view_generation,
		"frontier_payload_epoch":
			state.group_active_frontier_payload_epoch,
		"selection_generation":
			state.group_active_selection_generation,
		"camera_frame": state.group_active_camera_frame,
		"expected_batch_count": state.group_expected_batch_count,
		"camera_projection": state.camera_projection,
		"camera_view": state.camera_view,
		"camera_world_position": state.camera_world_position,
		"depth_capture_alpha": state.depth_capture_alpha,
		"render_target_index": render_target_index,
		"compositor_telemetry_included":
			state.page_tile_compositor_enabled
	}
	state.group_readbacks[submission_serial] = metadata
	_refresh_group_readback_compatibility(state)
	state.maximum_pending_readback_count = maxi(
		state.maximum_pending_readback_count,
		state.group_readbacks.size()
	)
	var callback := Callable(
		self,
		"_on_group_admission_readback"
	).bind(state, submission_serial)
	var readback_offset_bytes := (
		0
		if state.page_tile_compositor_enabled
		else Capacity.GROUP_TELEMETRY_OFFSET_BYTES
	)
	var readback_size_bytes := (
		Capacity.TELEMETRY_BYTES
		if state.page_tile_compositor_enabled
		else Capacity.GROUP_TELEMETRY_BYTES
	)
	var request_error: Error = (
		state.context.device.buffer_get_data_async(
			state.descriptors["telemetry"].rid,
			callback,
			readback_offset_bytes,
			readback_size_bytes
		)
	)
	if request_error != OK:
		state.group_readbacks.erase(submission_serial)
		_refresh_group_readback_compatibility(state)
		return {
			"accepted": false,
			"error_id": "GDGS_GROUP_READBACK_REQUEST_FAILED",
			"detail": request_error
		}
	_record_speculative_submission(
		state,
		submission_serial,
		render_target_index
	)
	return {
		"accepted": true,
		"scheduled": true,
		"submission_serial": submission_serial
	}

func _record_speculative_submission(
	state: ViewState,
	submission_serial: int,
	render_target_index: int
) -> void:
	if (
		state == null
		or submission_serial <= 0
		or render_target_index < 0
	):
		return
	state.speculative_submission_count += 1
	state.last_speculative_submission_serial = maxi(
		state.last_speculative_submission_serial,
		submission_serial
	)
	state.maximum_publication_serial_lag = maxi(
		state.maximum_publication_serial_lag,
		state.last_speculative_submission_serial
			- state.last_published_group_serial
	)

func is_group_admission_pending(state: ViewState) -> bool:
	return state != null and state.group_readback_pending

func is_group_submission_blocked(state: ViewState) -> bool:
	if state == null or not state.group_readback_pending:
		return false
	if (
		state.committed
		and state.speculative_render_target_enabled
	):
		return _find_free_render_target(state) < 0
	return true

func get_group_admission_result(state: ViewState) -> Dictionary:
	return (
		{}
		if state == null
		else state.group_last_result.duplicate(true)
	)

func clear_group_admission_result(state: ViewState) -> void:
	if state != null:
		state.group_last_result = {}

func _on_group_admission_readback(
	bytes: PackedByteArray,
	state: ViewState,
	submission_serial: int
) -> void:
	if (
		state == null
		or not state.group_readbacks.has(submission_serial)
	):
		return
	var metadata: Dictionary = state.group_readbacks[
		submission_serial
	]
	var readback_view_generation := int(
		metadata.get("view_generation", 0)
	)
	var readback_camera_frame := int(
		metadata.get("camera_frame", -1)
	)
	var readback_frontier_payload_epoch := int(
		metadata.get("frontier_payload_epoch", 0)
	)
	var readback_selection_generation := int(
		metadata.get("selection_generation", 0)
	)
	var readback_expected_batch_count := int(
		metadata.get("expected_batch_count", 0)
	)
	var readback_camera_projection: Projection = metadata.get(
		"camera_projection",
		Projection()
	)
	var readback_camera_view: Projection = metadata.get(
		"camera_view",
		Projection()
	)
	var readback_camera_world_position: Vector3 = metadata.get(
		"camera_world_position",
		Vector3.ZERO
	)
	var readback_depth_capture_alpha := float(
		metadata.get("depth_capture_alpha", 0.5)
	)
	var readback_render_target_index := int(
		metadata.get("render_target_index", -1)
	)
	var compositor_telemetry_included := bool(
		metadata.get("compositor_telemetry_included", false)
	)
	state.group_readbacks.erase(submission_serial)
	_refresh_group_readback_compatibility(state)
	var group_bytes := (
		bytes.slice(
			Capacity.GROUP_TELEMETRY_OFFSET_BYTES,
			Capacity.GROUP_TELEMETRY_OFFSET_BYTES
				+ Capacity.GROUP_TELEMETRY_BYTES
		)
		if compositor_telemetry_included
		else bytes
	)
	var result := _decode_group_admission(
		group_bytes,
		state,
		submission_serial,
		readback_view_generation,
		readback_expected_batch_count
	)
	if compositor_telemetry_included:
		if bytes.size() >= Capacity.TELEMETRY_BYTES:
			result["maximum_pairs_per_tile"] = int(
				bytes.decode_u32(40)
			)
			result["compositor_denial_reason"] = (
				_compositor_denial_reason(
					int(result.get("flags", 0))
				)
			)
		else:
			result["maximum_pairs_per_tile"] = null
			result["compositor_denial_reason"] = null
			result["compositor_telemetry_unavailable_reason"] = (
				"GDGS_COMPOSITOR_TELEMETRY_READBACK_INVALID"
			)
	result["submission_camera_projection"] = (
		readback_camera_projection
	)
	result["submission_camera_view"] = readback_camera_view
	result["submission_camera_world_position"] = (
		readback_camera_world_position
	)
	result["submission_depth_capture_alpha"] = (
		readback_depth_capture_alpha
	)
	result["submission_frontier_payload_epoch"] = (
		readback_frontier_payload_epoch
	)
	result["submission_selection_generation"] = (
		readback_selection_generation
	)
	result["submission_render_target_index"] = (
		readback_render_target_index
	)
	if (
		bool(result.get("accepted", false))
		and readback_render_target_index >= 0
		and readback_render_target_index
			< state.render_target_count
		and submission_serial
			> state.last_published_group_serial
	):
		state.visible_render_target_index = (
			readback_render_target_index
		)
		state.view_generation = readback_view_generation
		state.last_published_group_serial = submission_serial
		state.last_published_camera_frame = readback_camera_frame
		_publish_occlusion_gpu_completion_token(state)
		result["published_render_target_index"] = (
			readback_render_target_index
		)
		state.speculative_publication_count += 1
	elif (
		bool(result.get("accepted", false))
		and readback_render_target_index < 0
		and submission_serial
			> state.last_published_group_serial
	):
		# Initial candidates and the budget-constrained immediate path render
		# into target zero before the state becomes visible. They still form a
		# complete published serial baseline, but are not speculative target
		# swaps and therefore do not increment that counter.
		state.last_published_group_serial = submission_serial
		state.view_generation = readback_view_generation
		state.last_published_camera_frame = readback_camera_frame
		_publish_occlusion_gpu_completion_token(state)
	elif (
		bool(result.get("accepted", false))
		and readback_render_target_index >= 0
	):
		result["publication_suppressed"] = true
		result["publication_suppression_reason"] = (
			"older_than_visible_submission"
		)
	elif readback_render_target_index >= 0:
		state.speculative_rejection_count += 1
	if (
		state.last_group_completion_result.is_empty()
		or submission_serial >= int(
			state.last_group_completion_result.get(
				"submission_serial",
				0
			)
		)
	):
		state.last_group_completion_result = result.duplicate(true)
	if not state.group_cleanup_deferred and not _shutting_down:
		if (
			state.group_last_result.is_empty()
			or submission_serial >= int(
				state.group_last_result.get(
					"submission_serial",
					0
				)
			)
		):
			state.group_last_result = result.duplicate(true)
	if (
		state.group_cleanup_deferred
		and not state.group_readback_pending
		and state.occlusion_query_readbacks.is_empty()
		and not _group_shutdown_flush_active
	):
		_finalize_view_state_cleanup(state)

func _publish_occlusion_gpu_completion_token(state: ViewState) -> void:
	if state == null or not state.occlusion_summary_enabled:
		return
	if (
		state.next_gpu_completion_token <= 0
		or state.next_gpu_completion_token
			> OCCLUSION_MAXIMUM_WIRE_TOKEN
	):
		state.occlusion_summary_enabled = false
		state.last_published_gpu_completion_token = 0
		return
	state.last_published_gpu_completion_token = (
		state.next_gpu_completion_token
	)
	state.next_gpu_completion_token = (
		0
		if state.next_gpu_completion_token
			== OCCLUSION_MAXIMUM_WIRE_TOKEN
		else state.next_gpu_completion_token + 1
	)

func process_occlusion_compositor_result(
	compositor_result: Dictionary,
	current_world_to_view: Projection,
	current_view_to_clip: Projection,
	expected_camera_generation: int
) -> Dictionary:
	if _occlusion_profile.is_empty():
		return {}
	var owner_node_id := int(
		_occlusion_profile.get("tileset_node_id", 0)
	)
	var owner_generation := int(
		_occlusion_profile.get("tileset_generation", 0)
	)
	if _shutting_down:
		_publish_occlusion_unavailable_if_possible(
			owner_node_id,
			owner_generation
		)
		return {
			"accepted": false,
			"status": "OCCLUSION_SHUTTING_DOWN"
		}
	var runtime_error := _ensure_native_runtime()
	if runtime_error != OK:
		_publish_occlusion_unavailable_if_possible(
			owner_node_id,
			owner_generation
		)
		return {
			"accepted": false,
			"status": "NATIVE_RUNTIME_UNAVAILABLE"
		}
	if (
		owner_node_id <= 0
		or owner_generation <= 0
		or _native_runtime == null
		or not _native_runtime.has_method(
			&"publish_occlusion_presented_target"
		)
		or not _native_runtime.has_method(
			&"publish_occlusion_unavailable"
		)
		or not _native_runtime.has_method(
			&"submit_occlusion_query_completion"
		)
		or not _native_runtime.has_method(
			&"fail_occlusion_query_batch"
		)
	):
		_publish_occlusion_unavailable_if_possible(
			owner_node_id,
			owner_generation
		)
		return {
			"accepted": false,
			"status": "OCCLUSION_RUNTIME_API_UNAVAILABLE"
		}
	var state := _occlusion_state_for_result(compositor_result)
	var unavailable_reason := (
		_occlusion_presented_target_unavailable_reason(
			compositor_result,
			state,
			current_world_to_view,
			current_view_to_clip,
			expected_camera_generation
		)
	)
	if not unavailable_reason.is_empty():
		return _publish_occlusion_unavailable(
			owner_node_id,
			owner_generation,
			unavailable_reason
		)
	var source_size: Vector2i = compositor_result.get(
		"source_texture_size",
		Vector2i.ZERO
	)
	var evidence := {
		"tileset_generation": owner_generation,
		"view_group_identity": int(compositor_result.get(
			"occlusion_view_group_identity",
			0
		)),
		"view_generation": int(compositor_result.get(
			"view_generation",
			0
		)),
		"camera_generation": expected_camera_generation,
		"selection_generation": int(compositor_result.get(
			"selection_generation",
			0
		)),
		"render_publication_serial": int(compositor_result.get(
			"publication_serial",
			0
		)),
		"visible_target_index": int(compositor_result.get(
			"visible_render_target_index",
			-1
		)),
		"gpu_completion_token": int(compositor_result.get(
			"occlusion_gpu_completion_token",
			0
		)),
		"internal_render_width": source_size.x,
		"internal_render_height": source_size.y,
		"occlusion_policy_identity": int(compositor_result.get(
			"occlusion_policy_identity",
			0
		))
	}
	var presented_frame := maxi(1, int(Engine.get_frames_drawn()))
	var acquired: Dictionary = _native_runtime.call(
		&"publish_occlusion_presented_target",
		owner_node_id,
		owner_generation,
		evidence,
		current_world_to_view,
		current_view_to_clip,
		presented_frame
	)
	if not bool(acquired.get("accepted", false)):
		var rejected := _occlusion_public_status(acquired)
		var rejected_status := String(
			acquired.get("status", "UNKNOWN")
		)
		var unavailable := _publish_occlusion_unavailable(
			owner_node_id,
			owner_generation,
			"query_acquire_%s" % rejected_status.to_lower()
		)
		rejected["unavailable_status"] = String(
			unavailable.get("status", "UNKNOWN")
		)
		rejected["fail_open_reason"] = String(
			unavailable.get("fail_open_reason", "query_acquire_rejected")
		)
		return rejected
	if int(acquired.get("batch_serial", 0)) <= 0:
		# no_query_batch is a successful publication of the exact presented
		# source. Keeping it is required for the next Cesium traversal to collect
		# candidates; it is not a stale/error state.
		return _occlusion_public_status(acquired)
	return _dispatch_occlusion_query_batch(
		state,
		owner_node_id,
		owner_generation,
		acquired
	)

func _occlusion_state_for_result(
	compositor_result: Dictionary
) -> ViewState:
	var view_identity := String(
		compositor_result.get("view_identity", "")
	)
	if view_identity.is_empty():
		return null
	for state_value: Variant in [
		_candidate_views.get(view_identity, null),
		_views.get(view_identity, null)
	]:
		if not state_value is ViewState:
			continue
		var state: ViewState = state_value
		if (
			state.context == null
			or not state.occlusion_summary_enabled
			or int(compositor_result.get("view_generation", 0))
				!= state.view_generation
			or int(compositor_result.get(
				"visible_render_target_index",
				-1
			)) != state.visible_render_target_index
			or not state.shaders.has("occlusion_query")
			or not state.pipelines.has("occlusion_query")
		):
			continue
		var summary_descriptor = _occlusion_summary_descriptor(
			state,
			state.visible_render_target_index
		)
		if (
			summary_descriptor != null
			and summary_descriptor.rid.is_valid()
			and summary_descriptor.rid
				== compositor_result.get(
					"occlusion_summary_buffer",
					RID()
				)
		):
			return state
	return null

func _occlusion_presented_target_unavailable_reason(
	compositor_result: Dictionary,
	state: ViewState,
	current_world_to_view: Projection,
	current_view_to_clip: Projection,
	expected_camera_generation: int
) -> String:
	if state == null:
		return _occlusion_state_unavailable_reason(compositor_result)
	if expected_camera_generation <= 0:
		return "presented_camera_generation_invalid"
	if not bool(compositor_result.get(
		"occlusion_summary_available",
		false
	)):
		return "presented_summary_unavailable"
	if int(compositor_result.get("view_generation", 0)) \
			!= expected_camera_generation:
		return "presented_camera_generation_mismatch"
	if not compositor_result.has(
		"occlusion_presented_world_to_view"
	):
		return "presented_world_to_view_missing"
	if not compositor_result.has(
		"occlusion_presented_view_to_clip"
	):
		return "presented_view_to_clip_missing"
	if compositor_result["occlusion_presented_world_to_view"] \
			!= current_world_to_view:
		return "presented_world_to_view_mismatch"
	if compositor_result["occlusion_presented_view_to_clip"] \
			!= current_view_to_clip:
		return "presented_view_to_clip_mismatch"
	return ""

func _occlusion_state_unavailable_reason(
	compositor_result: Dictionary
) -> String:
	var view_identity := String(
		compositor_result.get("view_identity", "")
	)
	if view_identity.is_empty():
		return "presented_view_identity_missing"
	var states: Array[ViewState] = []
	for state_value: Variant in [
		_candidate_views.get(view_identity, null),
		_views.get(view_identity, null)
	]:
		if state_value is ViewState:
			states.push_back(state_value)
	if states.is_empty():
		return "presented_state_missing"
	var result_generation := int(
		compositor_result.get("view_generation", 0)
	)
	var result_target := int(
		compositor_result.get("visible_render_target_index", -1)
	)
	# Prefer the state with the compositor result's immutable generation and
	# target so a pending replacement cannot hide the committed failure reason.
	states.sort_custom(func(a: ViewState, b: ViewState) -> bool:
		var a_score := int(a.view_generation == result_generation) \
			+ int(a.visible_render_target_index == result_target)
		var b_score := int(b.view_generation == result_generation) \
			+ int(b.visible_render_target_index == result_target)
		return a_score > b_score
	)
	var observed: ViewState = states[0]
	if observed.context == null:
		return "presented_state_context_unavailable"
	if not observed.occlusion_summary_enabled:
		return "presented_state_summary_disabled"
	if result_generation != observed.view_generation:
		return "presented_state_generation_mismatch"
	if result_target != observed.visible_render_target_index:
		return "presented_state_target_mismatch"
	if not observed.shaders.has("occlusion_query"):
		return "presented_state_shader_unavailable"
	if not observed.pipelines.has("occlusion_query"):
		return "presented_state_pipeline_unavailable"
	var descriptor_name := "occlusion_summary"
	if result_target == 1:
		descriptor_name = "occlusion_summary_staging"
	elif result_target == 2:
		descriptor_name = "occlusion_summary_staging_2"
	if not observed.descriptors.has(descriptor_name):
		return "presented_state_descriptor_unavailable"
	var summary_descriptor = observed.descriptors[descriptor_name]
	if summary_descriptor == null or not summary_descriptor.rid.is_valid():
		return "presented_state_descriptor_invalid"
	if summary_descriptor.rid != compositor_result.get(
		"occlusion_summary_buffer",
		RID()
	):
		return "presented_state_descriptor_mismatch"
	return "presented_state_unavailable"

func _publish_occlusion_unavailable(
	owner_node_id: int,
	owner_generation: int,
	reason: String
) -> Dictionary:
	var published: Dictionary = _native_runtime.call(
		&"publish_occlusion_unavailable",
		owner_node_id,
		owner_generation
	)
	var public_status := _occlusion_public_status(published)
	public_status["fail_open_reason"] = reason
	return public_status

func _publish_occlusion_unavailable_if_possible(
	owner_node_id: int,
	owner_generation: int
) -> void:
	if (
		owner_node_id <= 0
		or owner_generation <= 0
		or _native_runtime == null
		or not is_instance_valid(_native_runtime)
		or not _native_runtime.has_method(
			&"publish_occlusion_unavailable"
		)
	):
		return
	_native_runtime.call(
		&"publish_occlusion_unavailable",
		owner_node_id,
		owner_generation
	)

func _occlusion_public_status(value: Dictionary) -> Dictionary:
	var status := {
		"accepted": bool(value.get("accepted", false)),
		"status": String(value.get("status", "UNKNOWN"))
	}
	for key: String in [
		"batch_serial",
		"query_count",
		"projected_queries",
		"near_plane_fail_open",
		"viewport_fail_open",
		"invalid_fail_open"
	]:
		if value.has(key):
			status[key] = int(value[key])
	return status

func _dispatch_occlusion_query_batch(
	state: ViewState,
	owner_node_id: int,
	owner_generation: int,
	acquired: Dictionary
) -> Dictionary:
	var batch_serial := int(acquired.get("batch_serial", 0))
	var query_count := int(acquired.get("query_count", 0))
	var query_bytes: PackedByteArray = acquired.get(
		"query_bytes",
		PackedByteArray()
	)
	var result_bytes: PackedByteArray = acquired.get(
		"result_initial_bytes",
		PackedByteArray()
	)
	var push_constants: PackedByteArray = acquired.get(
		"push_constants",
		PackedByteArray()
	)
	var completion_presented_frame := int(acquired.get(
		"completion_presented_frame",
		0
	))
	var valid_batch := (
		state != null
		and state.context != null
		and batch_serial > 0
		and batch_serial <= OCCLUSION_MAXIMUM_WIRE_TOKEN
		and not state.occlusion_query_readbacks.has(batch_serial)
		and state.occlusion_query_readbacks.size()
			< OCCLUSION_MAXIMUM_PENDING_BATCHES
		and query_count > 0
		and query_count <= OCCLUSION_MAXIMUM_QUERIES
		and query_bytes.size()
			== query_count * OCCLUSION_QUERY_RECORD_BYTES
		and result_bytes.size()
			== OCCLUSION_RESULT_HEADER_BYTES
				+ query_count * OCCLUSION_RESULT_RECORD_BYTES
		and push_constants.size()
			== OCCLUSION_QUERY_PUSH_CONSTANT_BYTES
		and completion_presented_frame > 0
	)
	if not valid_batch:
		_fail_occlusion_query_batch(
			owner_node_id,
			owner_generation,
			batch_serial,
			false
		)
		_publish_occlusion_unavailable(
			owner_node_id,
			owner_generation,
			"query_batch_invalid"
		)
		return {
			"accepted": false,
			"status": "OCCLUSION_QUERY_BATCH_INVALID",
			"batch_serial": batch_serial
		}
	var query_descriptor = state.context.create_storage_buffer(
		query_bytes.size(),
		query_bytes
	)
	var result_descriptor = state.context.create_storage_buffer(
		result_bytes.size(),
		result_bytes
	)
	var summary_descriptor = _occlusion_summary_descriptor(
		state,
		state.visible_render_target_index
	)
	var uniform_set := RID()
	if (
		query_descriptor != null
		and query_descriptor.rid.is_valid()
		and result_descriptor != null
		and result_descriptor.rid.is_valid()
		and summary_descriptor != null
		and summary_descriptor.rid.is_valid()
	):
		uniform_set = state.context.create_descriptor_set([
			summary_descriptor,
			query_descriptor,
			result_descriptor
		], state.shaders["occlusion_query"], 0)
	var metadata := {
		"owner_node_id": owner_node_id,
		"owner_generation": owner_generation,
		"batch_serial": batch_serial,
		"completion_presented_frame": completion_presented_frame,
		"query_rid": (
			query_descriptor.rid
			if query_descriptor != null
			else RID()
		),
		"result_rid": (
			result_descriptor.rid
			if result_descriptor != null
			else RID()
		),
		"uniform_set_rid": uniform_set,
		"result_bytes": result_bytes.size(),
		"native_batch_terminal": false,
		"readback_request_failed": false,
		"failure_counted": false,
		"callback_delivered_during_shutdown_flush": false
	}
	if not uniform_set.is_valid():
		_release_occlusion_query_resources(state, metadata)
		_fail_occlusion_query_batch(
			owner_node_id,
			owner_generation,
			batch_serial,
			false
		)
		_publish_occlusion_unavailable(
			owner_node_id,
			owner_generation,
			"gpu_allocation_failed"
		)
		state.occlusion_query_failure_count += 1
		return {
			"accepted": false,
			"status": "OCCLUSION_QUERY_GPU_ALLOCATION_FAILED",
			"batch_serial": batch_serial
		}
	state.occlusion_query_readbacks[batch_serial] = metadata
	var compute_list: int = state.context.compute_list_begin()
	state.pipelines["occlusion_query"].call(
		state.context,
		compute_list,
		push_constants,
		[uniform_set]
	)
	state.context.compute_list_end()
	var callback := Callable(
		self,
		"_on_occlusion_query_readback"
	).bind(state, batch_serial)
	var request_error: Error = (
		state.context.device.buffer_get_data_async(
			result_descriptor.rid,
			callback,
			0,
			result_bytes.size()
		)
	)
	if request_error != OK:
		# Keep ownership idempotent if the backend delivered the callback while
		# buffer_get_data_async() itself was still on the stack.
		if not state.occlusion_query_readbacks.has(batch_serial):
			state.occlusion_query_submission_count += 1
			return {
				"accepted": false,
				"status": "OCCLUSION_QUERY_CALLBACK_ALREADY_DRAINED",
				"batch_serial": batch_serial,
				"detail": request_error
			}
		# compute_list_end() has already submitted work that owns these RIDs.
		# A failed async readback request is not a GPU completion proof, so retain
		# the bounded tuple until shutdown obtains a successful blocking proof.
		metadata["native_batch_terminal"] = true
		metadata["readback_request_failed"] = true
		metadata["failure_counted"] = true
		state.occlusion_query_readbacks[batch_serial] = metadata
		_fail_occlusion_query_batch(
			owner_node_id,
			owner_generation,
			batch_serial,
			true
		)
		_publish_occlusion_unavailable(
			owner_node_id,
			owner_generation,
			"readback_request_failed"
		)
		state.occlusion_query_submission_count += 1
		state.occlusion_query_failure_count += 1
		state.maximum_pending_occlusion_query_count = maxi(
			state.maximum_pending_occlusion_query_count,
			state.occlusion_query_readbacks.size()
		)
		return {
			"accepted": false,
			"status": "OCCLUSION_QUERY_READBACK_REQUEST_FAILED",
			"batch_serial": batch_serial,
			"detail": request_error
		}
	state.occlusion_query_submission_count += 1
	state.maximum_pending_occlusion_query_count = maxi(
		state.maximum_pending_occlusion_query_count,
		state.occlusion_query_readbacks.size()
	)
	var status := _occlusion_public_status(acquired)
	status["scheduled"] = true
	return status

func _on_occlusion_query_readback(
	bytes: PackedByteArray,
	state: ViewState,
	batch_serial: int
) -> void:
	if (
		state == null
		or not state.occlusion_query_readbacks.has(batch_serial)
	):
		return
	var metadata: Dictionary = state.occlusion_query_readbacks[
		batch_serial
	]
	var submitted := {"accepted": false}
	var native_submission_attempted := false
	if (
		_native_runtime != null
		and is_instance_valid(_native_runtime)
		and _native_runtime.has_method(
			&"submit_occlusion_query_completion"
		)
	):
		native_submission_attempted = true
		submitted = _native_runtime.call(
			&"submit_occlusion_query_completion",
			int(metadata.get("owner_node_id", 0)),
			int(metadata.get("owner_generation", 0)),
			batch_serial,
			int(metadata.get("completion_presented_frame", 0)),
			bytes
		)
	if bool(submitted.get("accepted", false)):
		state.occlusion_query_completion_count += 1
	else:
		if (
			_native_runtime != null
			and is_instance_valid(_native_runtime)
			and _native_runtime.has_method(
				&"publish_occlusion_unavailable"
			)
		):
			_publish_occlusion_unavailable(
				int(metadata.get("owner_node_id", 0)),
				int(metadata.get("owner_generation", 0)),
				"completion_rejected"
			)
		state.occlusion_query_failure_count += 1
		metadata["failure_counted"] = true
	metadata["native_batch_terminal"] = native_submission_attempted
	if _group_shutdown_flush_active:
		# buffer_get_data() can deliver this callback reentrantly while its RID
		# is the active flush source. Defer every free/erase until the blocking
		# call returns; the shutdown loop remains the sole resource owner.
		metadata["callback_delivered_during_shutdown_flush"] = true
		state.occlusion_query_readbacks[batch_serial] = metadata
		return
	_release_occlusion_query_resources(state, metadata)
	state.occlusion_query_readbacks.erase(batch_serial)
	if (
		state.group_cleanup_deferred
		and not state.group_readback_pending
		and state.occlusion_query_readbacks.is_empty()
		and not _group_shutdown_flush_active
	):
		_finalize_view_state_cleanup(state)

func _fail_occlusion_query_batch(
	owner_node_id: int,
	owner_generation: int,
	batch_serial: int,
	device_unavailable: bool
) -> void:
	if (
		batch_serial <= 0
		or _native_runtime == null
		or not is_instance_valid(_native_runtime)
		or not _native_runtime.has_method(
			&"fail_occlusion_query_batch"
		)
	):
		return
	_native_runtime.call(
		&"fail_occlusion_query_batch",
		owner_node_id,
		owner_generation,
		batch_serial,
		device_unavailable
	)

func _release_occlusion_query_resources(
	state: ViewState,
	metadata: Dictionary
) -> void:
	if state == null or state.context == null:
		return
	for key: String in [
		"uniform_set_rid",
		"query_rid",
		"result_rid"
	]:
		var rid: RID = metadata.get(key, RID())
		if rid.is_valid():
			state.context.deletion_queue.free_rid(
				state.context.device,
				rid
			)

func _decode_group_admission(
	bytes: PackedByteArray,
	state: ViewState,
	submission_serial: int,
	readback_view_generation: int,
	readback_expected_batch_count: int
) -> Dictionary:
	if bytes.size() < Capacity.GROUP_TELEMETRY_BYTES:
		return {
			"schema": "gdgs-paged-group-admission-v1",
			"accepted": false,
			"error_id": "GDGS_GROUP_ADMISSION_READBACK_INVALID",
			"submission_serial": submission_serial
		}
	var layout_version := int(bytes.decode_u32(0))
	var observed_serial := int(bytes.decode_u32(4))
	var observed_generation := int(bytes.decode_u32(8))
	var expected_batches := int(bytes.decode_u32(12))
	var count_completed := int(bytes.decode_u32(16))
	var full_completed := int(bytes.decode_u32(20))
	var decision := int(bytes.decode_u32(24))
	var flags := int(bytes.decode_u32(28))
	var requested := _decode_group_u64(bytes, 32)
	var admitted := _decode_group_u64(bytes, 40)
	var emitted := _decode_group_u64(bytes, 48)
	var rejected := _decode_group_u64(bytes, 56)
	var identity_valid := (
		layout_version
			== Capacity.GROUP_TELEMETRY_LAYOUT_VERSION
		and observed_serial == submission_serial
		and observed_generation
			== (readback_view_generation & 0xffff_ffff)
		and expected_batches
			== readback_expected_batch_count
	)
	var accepted := (
		identity_valid
		and decision == 1
		and flags == 0
		and count_completed == expected_batches
		and full_completed == expected_batches
		and requested == admitted
		and admitted == emitted
		and rejected == 0
	)
	var error_id := ""
	if not accepted:
		if not identity_valid:
			error_id = "GDGS_GROUP_ADMISSION_IDENTITY_MISMATCH"
		elif (flags & 128) != 0:
			error_id = "GDGS_PAGE_COMPOSITOR_STREAM_LIMIT"
		elif (flags & 64) != 0:
			error_id = "GDGS_PAGE_COMPOSITOR_TILE_CAPACITY_EXCEEDED"
		elif (flags & 32) != 0:
			error_id = "GDGS_PAGE_COMPOSITOR_RANGE_INVALID"
		elif (flags & 1) != 0:
			error_id = "GDGS_PAIR_CAPACITY_EXCEEDED"
		else:
			error_id = "GDGS_ATOMIC_SCATTER_INVARIANT"
	return {
		"schema": "gdgs-paged-group-admission-v1",
		"accepted": accepted,
		"error_id": error_id,
		"view_identity": state.view_identity,
		"view_generation": readback_view_generation,
		"registry_revision": state.registry_revision,
		"submission_serial": submission_serial,
		"expected_batch_count": expected_batches,
		"count_completed_batch_count": count_completed,
		"full_completed_batch_count": full_completed,
		"requested_pairs": requested,
		"admitted_pairs": admitted,
		"emitted_pairs": emitted,
		"rejected_pairs": rejected,
		"pair_capacity": int(
			state.workspace_layout.get("pair_capacity", 0)
		),
		"flags": flags,
		"decision": decision,
		"retained_previous_submission": false
	}

func _decode_group_u64(
	bytes: PackedByteArray,
	offset: int
) -> int:
	return (
		int(bytes.decode_u32(offset))
		+ int(bytes.decode_u32(offset + 4)) * 4_294_967_296
	)

func _compositor_denial_reason(flags: int) -> String:
	if (flags & 128) != 0:
		return "GDGS_PAGE_COMPOSITOR_STREAM_LIMIT"
	if (flags & 64) != 0:
		return "GDGS_PAGE_COMPOSITOR_TILE_CAPACITY_EXCEEDED"
	if (flags & 32) != 0:
		return "GDGS_PAGE_COMPOSITOR_RANGE_INVALID"
	return ""

func collect_admission(state: ViewState) -> Dictionary:
	if (
		state == null
		or state.context == null
		or not state.descriptors.has("telemetry")
	):
		return {
			"accepted": false,
			"error_id": "GDGS_ADMISSION_STATE_INVALID"
		}
	var telemetry_bytes: PackedByteArray = (
		state.context.device.buffer_get_data(
			state.descriptors["telemetry"].rid
		)
	)
	if telemetry_bytes.size() < Capacity.TELEMETRY_BYTES:
		return {
			"accepted": false,
			"error_id": "GDGS_ADMISSION_READBACK_INVALID"
		}
	var requested_pairs := int(telemetry_bytes.decode_u32(16))
	var admitted_pairs := int(telemetry_bytes.decode_u32(20))
	var emitted_pairs := int(telemetry_bytes.decode_u32(24))
	var rejected_pairs := int(telemetry_bytes.decode_u32(28))
	var pair_capacity := int(telemetry_bytes.decode_u32(32))
	var flags := int(telemetry_bytes.decode_u32(48))
	var accepted := (
		requested_pairs <= pair_capacity
		and (flags & 1) == 0
	)
	return {
		"schema": "gdgs-paged-atomic-admission-v1",
		"accepted": accepted,
		"error_id": (
			""
			if accepted
			else "GDGS_PAIR_CAPACITY_EXCEEDED"
		),
		"view_identity": state.view_identity,
		"view_generation": state.view_generation,
		"registry_revision": state.registry_revision,
		"requested_pairs": requested_pairs,
		"admitted_pairs": admitted_pairs,
		"emitted_pairs": emitted_pairs,
		"rejected_pairs": rejected_pairs,
		"pair_capacity": pair_capacity,
		"flags": flags,
		"retained_previous_submission": false
	}

func collect_projection_ranges(
	state: ViewState,
	maximum_ranges: int = -1
) -> Dictionary:
	# Synchronous validation/diagnostic readback. The production frame path
	# never calls this method.
	if (
		state == null
		or state.context == null
		or not state.descriptors.has("projection_ranges")
	):
		return {}
	var range_count := mini(
		state.logical_point_count,
		state.scratch_point_capacity
	)
	if maximum_ranges >= 0:
		range_count = mini(range_count, maximum_ranges)
	if range_count == 0:
		return {
			"schema": "gdgs-paged-projection-ranges-v1",
			"range_count": 0,
			"valid_count": 0,
			"invalid_count": 0,
			"empty_count": 0,
			"maximum_requested_pairs_per_splat": 0,
			"requested_histogram": {},
			"ranges": []
		}
	var range_bytes_required := (
		range_count
		* Capacity.PROJECTION_RANGE_BYTES_PER_SPLAT
	)
	var range_bytes: PackedByteArray = (
		state.context.device.buffer_get_data(
			state.descriptors["projection_ranges"].rid,
			0,
			range_bytes_required
		)
	)
	if range_bytes.size() < range_bytes_required:
		return {}
	var ranges: Array[Dictionary] = []
	var requested_histogram: Dictionary = {}
	var valid_count := 0
	var invalid_count := 0
	var empty_count := 0
	var maximum_requested := 0
	for index in range_count:
		var offset := (
			index
			* Capacity.PROJECTION_RANGE_BYTES_PER_SPLAT
		)
		var status := int(range_bytes.decode_u32(offset + 32))
		var requested := int(
			range_bytes.decode_u32(offset + 16)
		)
		if (status & 1) != 0:
			valid_count += 1
		elif (status & 2) != 0:
			invalid_count += 1
		else:
			empty_count += 1
		requested_histogram[requested] = int(
			requested_histogram.get(requested, 0)
		) + 1
		maximum_requested = maxi(maximum_requested, requested)
		ranges.push_back({
			"logical_splat_id": int(
				range_bytes.decode_u32(offset + 44)
			),
			"bounds": PackedInt64Array([
				int(range_bytes.decode_u32(offset)),
				int(range_bytes.decode_u32(offset + 4)),
				int(range_bytes.decode_u32(offset + 8)),
				int(range_bytes.decode_u32(offset + 12))
			]),
			"requested_pairs": requested,
			"prefix_offset": int(
				range_bytes.decode_u32(offset + 20)
			),
			"admitted_offset": int(
				range_bytes.decode_u32(offset + 24)
			),
			"ordered_depth": int(
				range_bytes.decode_u32(offset + 28)
			),
			"status": status,
			"page_id": int(
				range_bytes.decode_u32(offset + 36)
			),
			"point_index": int(
				range_bytes.decode_u32(offset + 40)
			)
		})
	return {
		"schema": "gdgs-paged-projection-ranges-v1",
		"range_count": range_count,
		"valid_count": valid_count,
		"invalid_count": invalid_count,
		"empty_count": empty_count,
		"maximum_requested_pairs_per_splat": maximum_requested,
		"requested_histogram": requested_histogram,
		"ranges": ranges
	}

func collect_stream(state: ViewState, maximum_entries: int = -1) -> Dictionary:
	if (
		state == null
		or state.context == null
		or not state.descriptors.has("telemetry")
	):
		return {}
	var telemetry_bytes: PackedByteArray = (
		state.context.device.buffer_get_data(
			state.descriptors["telemetry"].rid
		)
	)
	if telemetry_bytes.size() < Capacity.TELEMETRY_BYTES:
		return {}
	var emitted := int(telemetry_bytes.decode_u32(6 * 4))
	var pair_capacity := int(telemetry_bytes.decode_u32(8 * 4))
	var entry_count := mini(emitted, pair_capacity)
	if maximum_entries >= 0:
		entry_count = mini(entry_count, maximum_entries)
	var stream: Dictionary = {
		"schema": "gdgs-paged-overlap-stream-v1",
		"layout_version": int(telemetry_bytes.decode_u32(0)),
		"generation": int(telemetry_bytes.decode_u32(4)),
		"resident_splats": int(telemetry_bytes.decode_u32(8)),
		"visible_splats": int(telemetry_bytes.decode_u32(12)),
		"requested_pairs": int(telemetry_bytes.decode_u32(16)),
		"admitted_pairs": int(telemetry_bytes.decode_u32(20)),
		"emitted_pairs": emitted,
		"dropped_pairs": int(telemetry_bytes.decode_u32(28)),
		"pair_capacity": pair_capacity,
		"flags": int(telemetry_bytes.decode_u32(48)),
		"entries": []
	}
	# RenderingDevice.buffer_get_data(..., size = 0) means "read through the
	# end of the buffer", not "read zero bytes". Return before touching the
	# large sort buffers when callers request telemetry without entries.
	if entry_count == 0:
		return stream
	var key_bytes_required := entry_count * 4 * 4
	var value_bytes_required := entry_count * 4
	var key_bytes: PackedByteArray = (
		state.context.device.buffer_get_data(
			state.descriptors["sort_keys"].rid,
			0,
			key_bytes_required
		)
	)
	var value_bytes: PackedByteArray = (
		state.context.device.buffer_get_data(
			state.descriptors["sort_values"].rid,
			0,
			value_bytes_required
		)
	)
	var maximum_scratch_splat_id := -1
	if value_bytes.size() >= value_bytes_required:
		for index in entry_count:
			maximum_scratch_splat_id = maxi(
				maximum_scratch_splat_id,
				int(value_bytes.decode_u32(index * 4))
			)
	var projection_bytes_required := (
		(maximum_scratch_splat_id + 1)
		* Capacity.PROJECTION_RANGE_BYTES_PER_SPLAT
	)
	var projection_bytes := PackedByteArray()
	if projection_bytes_required > 0:
		projection_bytes = state.context.device.buffer_get_data(
			state.descriptors["projection_ranges"].rid,
			0,
			projection_bytes_required
		)
	var entries: Array[Dictionary] = []
	if (
		key_bytes.size() >= key_bytes_required
		and value_bytes.size() >= value_bytes_required
		and projection_bytes.size() >= projection_bytes_required
	):
		for index in entry_count:
			var key_offset := index * 16
			var scratch_splat_id := int(
				value_bytes.decode_u32(index * 4)
			)
			var projection_offset := (
				scratch_splat_id
				* Capacity.PROJECTION_RANGE_BYTES_PER_SPLAT
			)
			entries.push_back({
				"screen_bin_id": int(key_bytes.decode_u32(key_offset)),
				"ordered_depth": int(
					key_bytes.decode_u32(key_offset + 4)
				),
				"page_id": int(
					projection_bytes.decode_u32(
						projection_offset + 36
					)
				),
				"point_index": int(
					projection_bytes.decode_u32(
						projection_offset + 40
					)
				),
				"logical_splat_id": int(
					projection_bytes.decode_u32(
						projection_offset + 44
					)
				)
			})
	stream["entries"] = entries
	return stream

func cleanup_view_state(state: ViewState) -> void:
	if state == null:
		return
	if (
		state.group_readback_pending
		or not state.occlusion_query_readbacks.is_empty()
	):
		state.group_cleanup_deferred = true
		_deferred_view_cleanup[state.get_instance_id()] = state
		return
	_finalize_view_state_cleanup(state)

func _finalize_view_state_cleanup(state: ViewState) -> void:
	if (
		state == null
		or state.group_readback_pending
		or not state.occlusion_query_readbacks.is_empty()
	):
		return
	_deferred_view_cleanup.erase(state.get_instance_id())
	if state.context != null:
		state.context.free()
		state.context = null
	state.shaders.clear()
	state.pipelines.clear()
	state.descriptors.clear()
	state.projection_sets.clear()
	state.projection_shader_names.clear()
	state.projection_sh_degrees.clear()
	state.projection_pipelines.clear()
	state.workspace_layout = {}
	state.camera_matrices = PackedByteArray()
	state.candidate_build_batches.clear()
	state.candidate_build_camera_matrices = PackedByteArray()
	state.candidate_build_phase = "idle"
	state.candidate_build_batch_index = 0
	state.candidate_build_group_serial = 0
	state.candidate_build_frontier_payload_epoch = 0
	state.candidate_build_frontier_selection_generation = 0
	state.candidate_build_restart_required = false
	state.candidate_fallback_refresh_submitted = false
	state.candidate_fallback_refresh_view_generation = 0
	state.group_last_result = {}
	state.last_group_completion_result = {}
	state.group_readbacks.clear()
	state.occlusion_query_readbacks.clear()
	state.group_readback_pending = false
	state.group_readback_serial = 0
	state.group_readback_view_generation = 0
	state.group_readback_expected_batch_count = 0
	state.group_active_frontier_payload_epoch = 0
	state.group_active_selection_generation = 0
	state.group_active_camera_frame = -1
	state.group_readback_camera_world_position = Vector3.ZERO
	state.group_readback_depth_capture_alpha = 0.5
	state.group_readback_render_target_index = -1
	state.last_published_group_serial = 0
	state.last_published_camera_frame = -1
	state.last_speculative_submission_serial = 0
	state.maximum_publication_serial_lag = 0
	state.maximum_pending_readback_count = 0
	state.maximum_pending_occlusion_query_count = 0
	state.last_complete_frontier_payload_epoch = 0
	state.last_complete_selection_generation = 0
	state.group_cleanup_deferred = false

func cleanup_all_views() -> void:
	for state_value: Variant in _views.values():
		cleanup_view_state(state_value)
	for state_value: Variant in _candidate_views.values():
		cleanup_view_state(state_value)
	_views.clear()
	_candidate_views.clear()
	_failed_selections.clear()
	_quality_views.clear()

func _flush_group_readbacks_for_shutdown() -> Error:
	if _deferred_view_cleanup.is_empty():
		return OK
	var failure: Dictionary = {}
	_group_shutdown_flush_active = true
	for state_value: Variant in (
		_deferred_view_cleanup.values().duplicate()
	):
		if not state_value is ViewState:
			continue
		var state: ViewState = state_value
		if not _flush_occlusion_query_readbacks_for_shutdown(state):
			if failure.is_empty():
				failure = {
					"error_id":
						"GDGS_OCCLUSION_QUERY_SHUTDOWN_FLUSH_FAILED",
					"view_identity": state.view_identity
				}
		if not state.group_readback_pending:
			_finalize_view_state_cleanup(state)
			continue
		if (
			state.context == null
			or not state.descriptors.has("telemetry")
		):
			if failure.is_empty():
				failure = {
					"error_id":
						"GDGS_GROUP_READBACK_FLUSH_SOURCE_UNAVAILABLE",
					"view_identity": state.view_identity
				}
			continue
		var readback_offset_bytes := (
			0
			if state.page_tile_compositor_enabled
			else Capacity.GROUP_TELEMETRY_OFFSET_BYTES
		)
		var readback_size_bytes := (
			Capacity.TELEMETRY_BYTES
			if state.page_tile_compositor_enabled
			else Capacity.GROUP_TELEMETRY_BYTES
		)
		# A blocking read fences every outstanding async staging copy that owns
		# this telemetry buffer. Shutdown never publishes those stale results;
		# it only proves that the GPU no longer references the view workspace.
		var flush_bytes: PackedByteArray = (
			state.context.device.buffer_get_data(
				state.descriptors["telemetry"].rid,
				readback_offset_bytes,
				readback_size_bytes
			)
		)
		if flush_bytes.size() < readback_size_bytes:
			if failure.is_empty():
				failure = {
					"error_id":
						"GDGS_GROUP_READBACK_SHUTDOWN_FLUSH_FAILED",
					"view_identity": state.view_identity,
					"readback_bytes": flush_bytes.size(),
					"expected_bytes": readback_size_bytes
				}
			continue
		state.group_readbacks.clear()
		_refresh_group_readback_compatibility(state)
		_finalize_view_state_cleanup(state)
	_group_shutdown_flush_active = false
	if not failure.is_empty():
		return _record_error(
			String(failure["error_id"]),
			"shutdown_group_readback_drain",
			failure
		)
	if not _deferred_view_cleanup.is_empty():
		return _record_error(
			"GDGS_GROUP_READBACK_SHUTDOWN_DRAIN_INCOMPLETE",
			"shutdown_group_readback_drain",
			{
				"deferred_view_count":
					_deferred_view_cleanup.size()
			}
		)
	return OK

func _flush_occlusion_query_readbacks_for_shutdown(
	state: ViewState
) -> bool:
	if state == null or state.occlusion_query_readbacks.is_empty():
		return true
	if state.context == null:
		return false
	var flushed := true
	for batch_value: Variant in (
		state.occlusion_query_readbacks.keys().duplicate()
	):
		var batch_serial := int(batch_value)
		if not state.occlusion_query_readbacks.has(batch_serial):
			continue
		var metadata: Dictionary = state.occlusion_query_readbacks[
			batch_serial
		]
		var result_rid: RID = metadata.get("result_rid", RID())
		var expected_bytes := int(metadata.get("result_bytes", 0))
		var completion_proven := false
		if not result_rid.is_valid() or expected_bytes <= 0:
			flushed = false
		else:
			# The blocking read is shutdown-only. It proves the GPU no longer
			# references this batch before its transient RIDs are released; the
			# result is deliberately failed open instead of published.
			var result_bytes: PackedByteArray = (
				state.context.device.buffer_get_data(
					result_rid,
					0,
					expected_bytes
				)
			)
			if result_bytes.size() < expected_bytes:
				flushed = false
			else:
				completion_proven = true
		if not completion_proven:
			# A failed/short blocking read is not a completion fence. Keep the
			# state and all transient RIDs owned so teardown cannot race the GPU.
			continue
		# A blocking RenderingDevice read may deliver the earlier async callback
		# reentrantly. That callback owns release/erase; never act on this stale
		# metadata tuple a second time.
		if not state.occlusion_query_readbacks.has(batch_serial):
			continue
		# A reentrant callback may have updated terminal ownership while the
		# blocking read was on the stack. Reload the shared metadata before
		# deciding whether native failure publication is still required.
		metadata = state.occlusion_query_readbacks[batch_serial]
		if not bool(metadata.get("native_batch_terminal", false)):
			_fail_occlusion_query_batch(
				int(metadata.get("owner_node_id", 0)),
				int(metadata.get("owner_generation", 0)),
				batch_serial,
				false
			)
		_release_occlusion_query_resources(state, metadata)
		state.occlusion_query_readbacks.erase(batch_serial)
		if (
			not bool(metadata.get(
				"callback_delivered_during_shutdown_flush",
				false
			))
			and not bool(metadata.get("failure_counted", false))
		):
			state.occlusion_query_failure_count += 1
	return flushed

func _flush_shutdown_completion_proofs(operation: String) -> Error:
	var flush_result: Dictionary = _native_runtime.call(
		&"flush_completion_proofs"
	)
	if not bool(flush_result.get("accepted", false)):
		return _record_error(
			String(
				flush_result.get(
					"status",
					"GDGS_COMPLETION_FLUSH_FAILED"
				)
			),
			operation,
			flush_result
		)
	_poll_native_runtime()
	return OK

func _drain_shutdown_transition() -> Error:
	while _transition != null:
		if _transition.stage != "post_switch":
			return _record_error(
				"GDGS_TRANSITION_STAGE_INVALID",
				"shutdown_transition_drain",
				_transition_snapshot(_transition)
			)
		var pages_before := _pages.size()
		var retirement_keys_before := (
			_transition.retirement_keys.size()
		)
		var flush_error := _flush_shutdown_completion_proofs(
			"shutdown_transition_drain"
		)
		if flush_error != OK:
			return flush_error
		if (
			_transition != null
			and _pages.size() >= pages_before
			and _transition.retirement_keys.size()
				>= retirement_keys_before
		):
			return _record_error(
				"GDGS_TRANSITION_RETIREMENT_NO_PROGRESS",
				"shutdown_transition_drain",
				_transition_snapshot(_transition)
			)
	return OK

func _drain_shutdown_pages() -> Error:
	while not _pages.is_empty():
		var native_before: Dictionary = _native_runtime.call(
			&"snapshot"
		)
		var quarantine_capacity := int(
			native_before.get("configured_quarantined_bytes", 0)
		)
		var quarantined_bytes := int(
			native_before.get("quarantined_bytes", -1)
		)
		if (
			quarantine_capacity <= 0
			or quarantined_bytes < 0
			or quarantined_bytes > quarantine_capacity
		):
			return _record_error(
				"GDGS_QUARANTINE_ACCOUNTING_INVALID",
				"shutdown_page_drain",
				native_before
			)
		var available_bytes := (
			quarantine_capacity - quarantined_bytes
		)
		var retirement_requests := 0
		for page_value: Variant in _pages.values():
			var page: PageState = page_value
			if (
				page == null
				or page.class_bytes <= 0
				or page.class_bytes > quarantine_capacity
			):
				return _record_error(
					"GDGS_PAGE_QUARANTINE_CLASS_INVALID",
					"shutdown_page_drain",
					{
						"page_id": 0 if page == null else page.page_id,
						"class_bytes":
							0 if page == null else page.class_bytes,
						"quarantine_capacity_bytes":
							quarantine_capacity
					}
				)
			if page.class_bytes > available_bytes:
				continue
			var retire_error := _retire_page(page)
			if retire_error != OK:
				return retire_error
			available_bytes -= page.class_bytes
			retirement_requests += 1
		var pending_proofs := int(
			_native_runtime.call(&"snapshot").get(
				"pending_completion_proofs",
				0
			)
		)
		if retirement_requests == 0 and pending_proofs <= 0:
			return _record_error(
				"GDGS_SHUTDOWN_RETIREMENT_NO_PROGRESS",
				"shutdown_page_drain",
				{
					"page_count": _pages.size(),
					"retiring_page_count":
						_retiring_pages.size(),
					"quarantine_capacity_bytes":
						quarantine_capacity,
					"quarantined_bytes": quarantined_bytes
				}
			)
		var flush_error := _flush_shutdown_completion_proofs(
			"shutdown_page_drain"
		)
		if flush_error != OK:
			return flush_error
	var final_flush_error := _flush_shutdown_completion_proofs(
		"shutdown_final_retirement_drain"
	)
	if final_flush_error != OK:
		return final_flush_error
	if not _retiring_pages.is_empty():
		return _record_error(
			"GDGS_RETIREMENT_DRAIN_INCOMPLETE",
			"shutdown_final_retirement_drain",
			{
				"retiring_page_count": _retiring_pages.size(),
				"native": _native_runtime.call(&"snapshot")
			}
		)
	return OK

func shutdown() -> void:
	_shutting_down = true
	if _transition != null:
		if _transition.stage == "post_switch":
			if (
				_native_runtime == null
				or not is_instance_valid(_native_runtime)
			):
				_record_error(
					"GDGS_NATIVE_RUNTIME_UNAVAILABLE",
					"shutdown_transition_drain",
					_transition_snapshot(_transition)
				)
				return
			var transition_error := _drain_shutdown_transition()
			if transition_error != OK:
				return
		else:
			var cancel_error := _cancel_active_transition(
				"shutdown"
			)
			if cancel_error != OK:
				return
	cleanup_all_views()
	var group_flush_error := _flush_group_readbacks_for_shutdown()
	if group_flush_error != OK:
		return
	if _native_runtime != null and is_instance_valid(_native_runtime):
		var retirement_error := _drain_shutdown_pages()
		if retirement_error != OK:
			return
		var shutdown_result: Dictionary = _native_runtime.call(
			&"begin_shutdown"
		)
		if not bool(shutdown_result.get("accepted", false)):
			_record_error(
				String(
					shutdown_result.get(
						"status",
						"GDGS_PAGED_SHUTDOWN_FAILED"
					)
				),
				"begin_shutdown",
				shutdown_result
			)
			return
	_pages.clear()
	_frontier_snapshot = {}
	_frontier_payload_epoch = 0
	_upload_scheduler_telemetry = {}
	if _page_descriptor_context != null:
		_page_descriptor_context.free()
		_page_descriptor_context = null
	_native_configured = false

func has_live_state() -> bool:
	return (
		not _pages.is_empty()
		or not _retiring_pages.is_empty()
		or not _views.is_empty()
		or not _candidate_views.is_empty()
		or not _deferred_view_cleanup.is_empty()
		or _transition != null
	)

func _selected_candidates(
	active_list: Dictionary,
	candidate_by_id: Dictionary
) -> Dictionary:
	var selected: Array[Dictionary] = []
	var selected_page_ids: Dictionary = {}
	for reference_value: Variant in active_list.get(
		"active_references",
		[]
	):
		if not reference_value is Dictionary:
			return _transition_rejection(
				"GDGS_TRANSITION_ACTIVE_SET_INVALID",
				active_list
			)
		var reference: Dictionary = reference_value
		var page_id := int(reference.get("page_id", 0))
		if page_id <= 0 or not candidate_by_id.has(page_id):
			return _transition_rejection(
				"GDGS_TRANSITION_SELECTED_PAGE_MISSING",
				{"page_id": page_id}
			)
		if selected_page_ids.has(page_id):
			continue
		selected_page_ids[page_id] = true
		selected.push_back(candidate_by_id[page_id])
	return {
		"accepted": true,
		"candidates": selected
	}

func _active_selection_generation(active_list: Dictionary) -> int:
	var generation := 0
	for reference_value: Variant in active_list.get(
		"active_references",
		[]
	):
		if reference_value is Dictionary:
			generation = maxi(
				generation,
				int(reference_value.get("selection_generation", 0))
			)
	return generation

func _active_selection_signature(
	active_list: Dictionary,
	include_ephemeral_identity: bool = true
) -> String:
	var tokens := PackedStringArray()
	var view_identity := String(active_list.get("view_identity", ""))
	var enhancement_enabled := _view_enhancement_enabled(view_identity)
	for reference_value: Variant in active_list.get(
		"active_references",
		[]
	):
		if not reference_value is Dictionary:
			continue
		var reference: Dictionary = reference_value
		var page: PageState = _pages.get(
			int(reference.get("page_id", 0)),
			null
		)
		var effective_sh_degree := 0
		if (
			enhancement_enabled
			and page != null
			and page.enhancement != null
			and page.enhancement.state == PAGE_READY
		):
			effective_sh_degree = page.sh_degree
		tokens.push_back("%s|%s|%s|%d|%d|%d|%d|%d|%s|%s" % [
			String(reference.get("source_kind", "")),
			String(reference.get("owner_identity", "")),
			(
				str(int(reference.get("reference_id", 0)))
				if include_ephemeral_identity
				else "stable-reference"
			),
			int(reference.get("page_id", 0)),
			int(reference.get("point_count", 0)),
			int(reference.get("layout_version", 0)),
			int(reference.get("shader_version", 0)),
			effective_sh_degree,
			(
				str(int(reference.get("selection_generation", 0)))
				if include_ephemeral_identity
				else "stable-content"
			),
			str(
				reference.get(
					"model_transform",
					Transform3D.IDENTITY
				)
			)
		])
	return "\n".join(tokens).sha256_text()

func _selected_set_pair_capacity_retry_key(
	active_list: Dictionary,
	texture_size: Vector2i,
	selection_signature: String
) -> Dictionary:
	if (
		not is_page_tile_compositor_enabled()
		or texture_size.x <= 0
		or texture_size.y <= 0
		or selection_signature.is_empty()
	):
		return {}
	var references: Array = active_list.get("active_references", [])
	var logical_point_count := int(
		active_list.get("logical_splat_count", 0)
	)
	if references.is_empty() or logical_point_count <= 0:
		return {}
	var scratch_point_count := _view_scratch_point_capacity(
		references,
		logical_point_count,
		texture_size
	)
	if scratch_point_count <= 0:
		return {}
	var accounting := _compute_view_workspace_accounting(
		scratch_point_count,
		references.size(),
		texture_size
	)
	if not bool(accounting.get("valid", false)):
		return {}
	var layout: Dictionary = accounting.get("layout", {})
	var pair_capacity := int(layout.get("pair_capacity", 0))
	if pair_capacity <= 0:
		return {}
	return {
		"schema": "gdgs-pair-capacity-retry-key-v1",
		"selection_signature": selection_signature,
		"frontier_payload_epoch": _frontier_payload_epoch,
		"texture_size": texture_size,
		"pair_capacity": pair_capacity
	}

func _stable_failure_retry_key_matches(
	failed_key: Dictionary,
	active_key: Dictionary
) -> bool:
	if failed_key.is_empty() or active_key.is_empty():
		return false
	return (
		String(failed_key.get("selection_signature", ""))
			== String(active_key.get("selection_signature", ""))
		and int(failed_key.get("frontier_payload_epoch", -1))
			== int(active_key.get("frontier_payload_epoch", -2))
		and failed_key.get("texture_size", Vector2i.ZERO)
			== active_key.get("texture_size", Vector2i.ONE)
		and int(failed_key.get("pair_capacity", 0))
			== int(active_key.get("pair_capacity", -1))
	)

func _page_ids_from_references(references: Array) -> Dictionary:
	var page_ids: Dictionary = {}
	for reference_value: Variant in references:
		if reference_value is Dictionary:
			page_ids[int(reference_value.get("page_id", 0))] = true
	return page_ids


func _page_set_is_subset(
	subset: Dictionary,
	superset: Dictionary
) -> bool:
	for page_id: Variant in subset.keys():
		if not superset.has(page_id):
			return false
	return true


func _page_used_by_other_committed_view(
	page_id: int,
	excluded_view_identity: String
) -> bool:
	for state_value: Variant in _views.values():
		var state: ViewState = state_value
		if state.view_identity == excluded_view_identity:
			continue
		for reference: Dictionary in state.active_references:
			if int(reference.get("page_id", 0)) == page_id:
				return true
	return false

func _reserve_selected_set_transition(
	active_list: Dictionary,
	selected_candidates: Array,
	texture_size: Vector2i,
	committed: ViewState,
	selection_generation: int,
	selection_signature: String
) -> Dictionary:
	if not _retiring_pages.is_empty():
		return _transition_rejection(
			"GDGS_TRANSITION_RETIREMENT_PENDING",
			{"retiring_page_count": _retiring_pages.size()}
		)
	var active_references: Array = active_list.get(
		"active_references",
		[]
	)
	var candidate_scratch_capacity := _view_scratch_point_capacity(
		active_references,
		int(active_list.get("logical_splat_count", 0)),
		texture_size
	)
	if candidate_scratch_capacity <= 0:
		return _transition_rejection(
			"GDGS_PAGED_VIEW_SCRATCH_INVALID",
			{
				"logical_point_count": int(
					active_list.get("logical_splat_count", 0)
				),
				"reference_count": active_references.size(),
				"texture_size": texture_size,
				"resolved_workspace_bytes":
					_configured_sort_workspace_bytes_per_view,
				"layout_workspace_bytes":
					_workspace_budget_bytes
			}
		)
	var candidate_workspace := _compute_view_workspace_accounting(
		candidate_scratch_capacity,
		active_references.size(),
		texture_size
	)
	if not bool(candidate_workspace.get("valid", false)):
		return _transition_rejection(
			String(
				candidate_workspace.get(
					"error_id",
					"GDGS_PAGED_WORKSPACE_EXHAUSTED"
				)
			),
			candidate_workspace
		)

	var next_page_ids := _page_ids_from_references(
		active_list.get("active_references", [])
	)
	var old_page_ids := _page_ids_from_references(
		committed.active_references
	)
	var outgoing_page_ids: Dictionary = {}
	var retained_bytes := 0
	var retained_members: Array[Dictionary] = []
	for page_id_value: Variant in old_page_ids.keys():
		var page_id := int(page_id_value)
		if (
			next_page_ids.has(page_id)
			or _page_used_by_other_committed_view(
				page_id,
				committed.view_identity
			)
		):
			continue
		var outgoing_page: PageState = _pages.get(page_id, null)
		if outgoing_page == null or outgoing_page.class_bytes <= 0:
			return _transition_rejection(
				"GDGS_TRANSITION_RETAINED_PAGE_MISSING",
				{"page_id": page_id}
			)
		outgoing_page_ids[page_id] = true
		retained_bytes += outgoing_page.class_bytes
		retained_members.push_back({
			"identity": outgoing_page.content_identity,
			"page_id": page_id,
			"bytes": outgoing_page.class_bytes
		})

	var other_resident: Array[Dictionary] = []
	for page_id_value: Variant in _pages.keys():
		var page_id := int(page_id_value)
		if outgoing_page_ids.has(page_id):
			continue
		var resident_page: PageState = _pages[page_id]
		other_resident.push_back({
			"identity": "resident-page-%d-g%d" % [
				page_id,
				resident_page.generation
			],
			"bytes": resident_page.class_bytes
		})

	var stable_view_workspaces: Array[Dictionary] = []
	for state_value: Variant in _views.values():
		var existing_view: ViewState = state_value
		if existing_view.view_identity == committed.view_identity:
			continue
		if existing_view.accounted_workspace_bytes <= 0:
			return _transition_rejection(
				"GDGS_TRANSITION_VIEW_ACCOUNTING_MISSING",
				{"view_identity": existing_view.view_identity}
			)
		stable_view_workspaces.push_back({
			"identity": "steady-view-%s-g%d" % [
				existing_view.view_identity.sha256_text(),
				existing_view.view_generation
			],
			"bytes": existing_view.accounted_workspace_bytes
		})

	var incoming_definitions: Array[Dictionary] = []
	var newly_admitted_page_ids: Dictionary = {}
	var incoming_payload_bytes := 0
	for candidate_value: Variant in selected_candidates:
		var candidate: Dictionary = candidate_value
		var page_id := int(candidate["page_id"])
		if _pages.has(page_id):
			continue
		newly_admitted_page_ids[page_id] = true
		incoming_payload_bytes += int(candidate["unaligned_bytes"])
		incoming_definitions.push_back({
			"content_identity": candidate["content_identity"],
			"content_hash": candidate["content_hash"],
			"layout_version": candidate["layout_version"],
			"shader_version": candidate["shader_version"],
			"unaligned_bytes": candidate["unaligned_bytes"]
		})

	var native_before: Dictionary = _native_runtime.call(&"snapshot")
	var alignment_bytes := int(
		native_before.get("allocation_alignment_bytes", 0)
	)
	if alignment_bytes <= 0:
		return _transition_rejection(
			"GDGS_TRANSITION_ALIGNMENT_UNAVAILABLE",
			native_before
		)
	var incoming_aligned_bytes := 0
	var staging_bytes := 0
	if not incoming_definitions.is_empty():
		var preflight: Dictionary = _native_runtime.call(
			&"preflight_page_group",
			incoming_definitions
		)
		if not bool(preflight.get("accepted", false)):
			return _transition_rejection(
				String(
					preflight.get(
						"status",
						"GDGS_PAGE_GROUP_PREFLIGHT_FAILED"
					)
				),
				preflight
			)
		incoming_aligned_bytes = int(
			preflight.get("incoming_class_bytes", 0)
		)
		for definition: Dictionary in incoming_definitions:
			staging_bytes = maxi(
				staging_bytes,
				_align_up(
					int(definition["unaligned_bytes"]),
					alignment_bytes
				)
			)

	var transition_identity := "gdgs-transition-%s-g%d-r%d" % [
		committed.view_identity.sha256_text(),
		selection_generation,
		int(active_list.get("registry_revision", 0))
	]
	var measurement := {
		"retained_active_page": {
			"identity": "%s.outgoing-pages" % transition_identity,
			"bytes": retained_bytes
		},
		"other_non_transition_resident_pages": other_resident,
		"outgoing_per_view_workspace": {
			"identity": "%s.outgoing-view" % transition_identity,
			"bytes": committed.accounted_workspace_bytes
		},
		"existing_per_view_workspaces": stable_view_workspaces,
		"replacement_per_view_workspaces": [{
			"identity": "%s.replacement-view" % transition_identity,
			"bytes": int(
				candidate_workspace["accounted_workspace_bytes"]
			)
		}],
		"incoming_replacement_page": {
			"identity": "%s.incoming-pages" % transition_identity,
			"bytes": incoming_payload_bytes
		},
		"incoming_replacement_aligned_bytes":
			incoming_aligned_bytes,
		"upload_staging": {
			"identity": "%s.upload-staging" % transition_identity,
			"bytes": staging_bytes
		},
		"incremental_per_view_transition_workspaces": [],
		"transition_metadata": {
			"identity": "%s.metadata" % transition_identity,
			"bytes": TRANSITION_METADATA_BYTES
		},
		"category_membership": {
			"retained_active_pages": retained_members,
			"other_non_transition_resident_pages":
				other_resident.duplicate(true),
			"existing_per_view_workspace":
				stable_view_workspaces.duplicate(true),
			"incoming_replacement_pages":
				incoming_definitions.duplicate(true),
			"replacement_per_view_workspace":
				candidate_workspace.duplicate(true)
		}
	}
	var reservation: Dictionary = _native_runtime.call(
		&"reserve_transition_budget",
		transition_identity,
		measurement
	)
	var native_after: Dictionary = _native_runtime.call(&"snapshot")
	if (
		int(native_before.get("page_count", -1))
			!= int(native_after.get("page_count", -2))
		or int(native_before.get("allocation_count", -1))
			!= int(native_after.get("allocation_count", -2))
	):
		if bool(reservation.get("accepted", false)):
			_native_runtime.call(
				&"cancel_transition_budget",
				transition_identity
			)
		return _transition_rejection(
			"GDGS_TRANSITION_RESERVED_AFTER_ALLOCATION",
			{
				"before": native_before,
				"after": native_after,
				"reservation": reservation
			}
		)
	if not bool(reservation.get("accepted", false)):
		return _transition_rejection(
			String(
				reservation.get(
					"status",
					"GDGS_TRANSITION_BUDGET_REJECTED"
				)
			),
			{
				"measurement": measurement,
				"reservation": reservation,
				"native_before": native_before,
				"native_after": native_after
			}
		)

	var transition := TransitionState.new()
	transition.identity = transition_identity
	transition.view_identity = committed.view_identity
	transition.registry_revision = int(
		active_list.get("registry_revision", 0)
	)
	transition.view_generation = int(
		active_list.get("view_generation", 0)
	)
	transition.texture_size = texture_size
	transition.selection_generation = selection_generation
	transition.selection_signature = selection_signature
	transition.stage = "reserved"
	transition.outgoing_page_ids = outgoing_page_ids.duplicate()
	transition.incoming_page_ids = (
		next_page_ids.duplicate()
	)
	transition.newly_admitted_page_ids = (
		newly_admitted_page_ids.duplicate()
	)
	transition.measurement = measurement.duplicate(true)
	transition.reservation = reservation.duplicate(true)
	transition.reservation_native_before = native_before.duplicate(true)
	transition.reservation_native_after = native_after.duplicate(true)
	_transition = transition
	_transition_reservation_count += 1
	return {
		"accepted": true,
		"transition_identity": transition_identity,
		"reservation": reservation
	}

func _try_finish_transition_retirement() -> void:
	if (
		_transition == null
		or _transition.stage != "post_switch"
		or not _transition.retirement_keys.is_empty()
	):
		return
	for page_id_value: Variant in _transition.outgoing_page_ids.keys():
		if _pages.has(int(page_id_value)):
			return
	var finished: Dictionary = _native_runtime.call(
		&"finish_transition_retirement",
		_transition.identity
	)
	if (
		not bool(finished.get("accepted", false))
		or String(finished.get("status", "")) != "RELEASED"
	):
		_record_error(
			String(
				finished.get(
					"status",
					"GDGS_TRANSITION_RETIREMENT_FINISH_FAILED"
				)
			),
			"finish_transition_retirement",
			finished
		)
		return
	_transition.retirement = finished.duplicate(true)
	_transition.stage = "settled"
	_last_transition_snapshot = _transition_snapshot(_transition)
	_transition = null
	_transition_completion_count += 1

func _continue_transition_retirements() -> Error:
	if _transition == null or _transition.stage != "post_switch":
		return OK
	for page_id_value: Variant in _transition.outgoing_page_ids.keys():
		var page_id := int(page_id_value)
		var page: PageState = _pages.get(page_id, null)
		if page == null:
			continue
		var native_snapshot: Dictionary = _native_runtime.call(&"snapshot")
		var quarantined_bytes := int(
			native_snapshot.get("quarantined_bytes", -1)
		)
		var quarantine_capacity_bytes := int(
			native_snapshot.get("configured_quarantined_bytes", -1)
		)
		if (
			quarantined_bytes < 0
			or quarantine_capacity_bytes <= 0
			or page.class_bytes <= 0
			or page.class_bytes > quarantine_capacity_bytes
		):
			return _record_error(
				"GDGS_TRANSITION_RETIREMENT_CAPACITY_INVALID",
				"continue_transition_retirements",
				{
					"page_id": page_id,
					"page_class_bytes": page.class_bytes,
					"quarantined_bytes": quarantined_bytes,
					"configured_quarantined_bytes":
						quarantine_capacity_bytes,
				}
			)
		if (
			quarantined_bytes
			> quarantine_capacity_bytes - page.class_bytes
		):
			_transition.retirement_capacity_deferral_count += 1
			_transition.last_retirement_capacity_deferral = {
				"page_id": page_id,
				"page_class_bytes": page.class_bytes,
				"quarantined_bytes": quarantined_bytes,
				"physical_retiring_bytes": int(
					native_snapshot.get("physical_retiring_bytes", -1)
				),
				"configured_quarantined_bytes":
					quarantine_capacity_bytes,
			}
			break
		var retirement_error := _retire_page(page, true)
		if retirement_error != OK:
			_record_transition_retirement_error(
				page_id,
				native_snapshot
			)
			return retirement_error
	_try_finish_transition_retirement()
	return OK

func _record_transition_retirement_error(
	page_id: int,
	native_snapshot: Dictionary
) -> void:
	if _transition == null:
		return
	var diagnostic := {
		"page_id": page_id,
		"attempt_count": 1,
		"error": _last_error.duplicate(true),
		"native_at_failure": {
			"physical_retiring_page_count": int(
				native_snapshot.get("physical_retiring_page_count", -1)
			),
			"physical_retiring_bytes": int(
				native_snapshot.get("physical_retiring_bytes", -1)
			),
			"quarantined_bytes": int(
				native_snapshot.get("quarantined_bytes", -1)
			),
			"configured_quarantined_bytes": int(
				native_snapshot.get("configured_quarantined_bytes", -1)
			),
			"pending_completion_proofs": int(
				native_snapshot.get("pending_completion_proofs", -1)
			),
			"upload_binding_count": int(
				native_snapshot.get("upload_binding_count", -1)
			),
		},
	}
	for error_index in _transition.retirement_errors.size():
		var existing: Dictionary = (
			_transition.retirement_errors[error_index]
		)
		if int(existing.get("page_id", 0)) != page_id:
			continue
		diagnostic["attempt_count"] = (
			int(existing.get("attempt_count", 1)) + 1
		)
		_transition.retirement_errors[error_index] = diagnostic
		return
	_transition.retirement_errors.push_back(diagnostic)

func _cancel_active_transition(reason: String) -> Error:
	if _transition == null:
		return OK
	if _transition.stage == "post_switch":
		return ERR_BUSY
	var cancelled: Dictionary = _native_runtime.call(
		&"cancel_transition_budget",
		_transition.identity
	)
	if (
		not bool(cancelled.get("accepted", false))
		or String(cancelled.get("status", "")) != "RELEASED"
	):
		return _record_error(
			String(
				cancelled.get(
					"status",
					"GDGS_TRANSITION_CANCEL_FAILED"
				)
			),
			"cancel_transition_budget",
			cancelled
		)
	_transition.cancellation = cancelled.duplicate(true)
	_transition.cancellation["reason"] = reason
	_transition.stage = "cancelled"
	_last_transition_snapshot = _transition_snapshot(_transition)
	_transition = null
	_transition_cancellation_count += 1
	return OK

func _transition_snapshot(transition: TransitionState) -> Dictionary:
	if transition == null:
		return {}
	return {
		"identity": transition.identity,
		"view_identity": transition.view_identity,
		"registry_revision": transition.registry_revision,
		"view_generation": transition.view_generation,
		"texture_size": transition.texture_size,
		"selection_generation": transition.selection_generation,
		"selection_signature": transition.selection_signature,
		"stage": transition.stage,
		"outgoing_page_ids":
			transition.outgoing_page_ids.duplicate(true),
		"incoming_page_ids":
			transition.incoming_page_ids.duplicate(true),
		"newly_admitted_page_ids":
			transition.newly_admitted_page_ids.duplicate(true),
		"retirement_keys":
			transition.retirement_keys.duplicate(true),
		"measurement": transition.measurement.duplicate(true),
		"reservation": transition.reservation.duplicate(true),
		"reservation_native_before":
			transition.reservation_native_before.duplicate(true),
		"reservation_native_after":
			transition.reservation_native_after.duplicate(true),
		"pre_switch": transition.pre_switch.duplicate(true),
		"frame_boundary": transition.frame_boundary.duplicate(true),
		"retirement": transition.retirement.duplicate(true),
		"retirement_errors":
			transition.retirement_errors.duplicate(true),
		"retirement_capacity_deferral_count":
			transition.retirement_capacity_deferral_count,
		"last_retirement_capacity_deferral":
			transition.last_retirement_capacity_deferral.duplicate(true),
		"cancellation": transition.cancellation.duplicate(true)
	}

func _transition_rejection(
	error_id: String,
	detail: Dictionary
) -> Dictionary:
	_record_error(error_id, "selected_set_transition", detail)
	return {
		"accepted": false,
		"error_id": error_id,
		"detail": detail.duplicate(true)
	}

func _align_up(value: int, alignment: int) -> int:
	if value <= 0 or alignment <= 0:
		return 0
	return int((value + alignment - 1) / alignment) * alignment

func _validate_candidates(candidates: Array) -> Dictionary:
	var candidate_by_id: Dictionary = {}
	for candidate_value: Variant in candidates:
		if not candidate_value is Dictionary:
			return _invalid("GDGS_PAGED_PAGE_INVALID")
		var candidate: Dictionary = candidate_value
		var page_id := int(candidate.get("page_id", 0))
		var point_count := int(candidate.get("point_count", 0))
		var payload_value: Variant = candidate.get(
			"point_data_byte",
			null
		)
		var payload_source_value: Variant = candidate.get(
			"payload_source",
			null
		)
		var payload := PackedByteArray()
		if typeof(payload_value) == TYPE_PACKED_BYTE_ARRAY:
			payload = payload_value
		var payload_source := payload_source_value as Resource
		var has_payload: bool = not payload.is_empty()
		var has_source: bool = payload_source != null
		var expected_bytes := int(
			candidate.get("unaligned_bytes", 0)
		)
		var layout_version := int(candidate.get("layout_version", 0))
		var shader_version := int(candidate.get("shader_version", 0))
		var sh_degree := int(candidate.get("sh_degree", 0))
		var expected_layout_bytes := 0
		var layout_valid := false
		if (
			layout_version == PAGE_LAYOUT_LEGACY
			and shader_version == PAGE_SHADER_LEGACY
		):
			expected_layout_bytes = (
				point_count * FLOATS_PER_SPLAT * BYTES_PER_FLOAT
			)
			var enhancement_value: Variant = candidate.get(
				"enhancement",
				{}
			)
			layout_valid = (
				enhancement_value is Dictionary
				and (enhancement_value as Dictionary).is_empty()
			)
		elif (
			layout_version == PAGE_LAYOUT_COMPACT_BASE
			and shader_version == PAGE_SHADER_COMPACT
		):
			expected_layout_bytes = (
				point_count * COMPACT_BASE_FLOATS_PER_SPLAT
				* BYTES_PER_FLOAT
			)
			layout_valid = has_source and _validate_enhancement_candidate(
				candidate,
				payload_source
			)
		if (
			is_page_tile_compositor_enabled()
			and layout_version != PAGE_LAYOUT_COMPACT_BASE
		):
			layout_valid = false
		elif (
			not is_page_tile_compositor_enabled()
			and layout_version != PAGE_LAYOUT_LEGACY
		):
			layout_valid = false
		if (
			page_id <= 0
			or page_id > Capacity.UINT32_MAX
			or candidate_by_id.has(page_id)
			or String(candidate.get("content_identity", "")).is_empty()
			or String(candidate.get("content_hash", "")).is_empty()
			or point_count <= 0
			or has_payload == has_source
			or expected_bytes <= 0
			or (
				has_payload
				and expected_bytes != payload.size()
			)
			or (
				has_source
				and (
					payload_source.get_class()
						!= "LegacyLdgGaussianResource"
					or not payload_source.has_method(
						"is_page_source_initialized"
					)
					or not bool(payload_source.call(
						"is_page_source_initialized"
					))
				)
			)
			or sh_degree < 0
			or sh_degree > 3
			or not layout_valid
			or expected_bytes != expected_layout_bytes
			or int(candidate.get("schema_version", 0)) != 1
			or typeof(candidate.get("aabb_min", null))
				!= TYPE_VECTOR3
			or typeof(candidate.get("aabb_max", null))
				!= TYPE_VECTOR3
			or String(
				candidate.get("coordinate_space", "")
			).is_empty()
		):
			return _invalid("GDGS_PAGED_PAGE_INVALID")
		candidate_by_id[page_id] = candidate
	return {
		"valid": true,
		"candidate_by_id": candidate_by_id
	}

func _validate_enhancement_candidate(
	base: Dictionary,
	payload_source: Resource
) -> bool:
	var sh_degree := int(base.get("sh_degree", -1))
	var enhancement_value: Variant = base.get("enhancement", {})
	if not enhancement_value is Dictionary:
		return false
	var enhancement: Dictionary = enhancement_value
	if sh_degree == 0:
		return enhancement.is_empty()
	if enhancement.is_empty():
		return false
	var floats_per_splat := 0
	match sh_degree:
		1:
			floats_per_splat = 9
		2:
			floats_per_splat = 24
		3:
			floats_per_splat = 45
		_:
			return false
	return (
		not String(enhancement.get("content_identity", "")).is_empty()
		and String(enhancement.get("content_identity", ""))
			!= String(base.get("content_identity", ""))
		and String(enhancement.get("content_hash", ""))
			== String(base.get("content_hash", ""))
		and int(enhancement.get("schema_version", 0)) == 1
		and int(enhancement.get("layout_version", 0))
			== PAGE_LAYOUT_COMPACT_ENHANCEMENT
		and int(enhancement.get("shader_version", 0))
			== PAGE_SHADER_COMPACT
		and int(enhancement.get("sh_degree", -1)) == sh_degree
		and int(enhancement.get("point_count", 0))
			== int(base.get("point_count", 0))
		and enhancement.get("aabb_min", null)
			== base.get("aabb_min", null)
		and enhancement.get("aabb_max", null)
			== base.get("aabb_max", null)
		and String(enhancement.get("coordinate_space", ""))
			== String(base.get("coordinate_space", ""))
		and int(enhancement.get("unaligned_bytes", 0))
			== int(base.get("point_count", 0)) * floats_per_splat
			* BYTES_PER_FLOAT
		and enhancement.get("payload_source", null) == payload_source
	)

func _ensure_native_runtime() -> Error:
	if _native_runtime == null or not is_instance_valid(_native_runtime):
		_native_runtime = null
		if Engine.has_singleton(NATIVE_RUNTIME_SINGLETON):
			_native_runtime = Engine.get_singleton(
				NATIVE_RUNTIME_SINGLETON
			)
	if _native_runtime == null:
		return _record_error(
			"GDGS_NATIVE_RUNTIME_REQUIRED",
			"resolve_native_runtime",
			{}
		)
	if (
		is_page_ready_frontier_enabled()
		and (
			not _native_runtime.has_method(
				&"enqueue_upload_prioritized"
			)
			or not _native_runtime.has_method(
				&"update_upload_priority"
			)
		)
	):
		return _record_error(
			"GDGS_NATIVE_UPLOAD_PRIORITY_API_UNAVAILABLE",
			"resolve_native_runtime",
			{}
		)
	if _native_configured:
		return OK
	var existing_snapshot: Dictionary = _native_runtime.call(
		&"snapshot"
	)
	# Native boundary probes intentionally configure one approved field before
	# the cache starts. The resulting lifecycle has no production profile
	# identity and may be adopted only by an unprofiled cache in a test-hooks
	# binary on the exact RenderingServer device. Production and explicit
	# profile paths always continue through configure_* below.
	var adopt_test_override := (
		_streaming_profile.is_empty()
		and bool(
			existing_snapshot.get("test_hooks_enabled", false)
		)
		and String(
			existing_snapshot.get("configured_profile_identity", "")
		).is_empty()
		and String(
			existing_snapshot.get("device_identity", "")
		) == NATIVE_DEVICE_IDENTITY
		and String(existing_snapshot.get("phase", ""))
			== "running"
	)
	var configure_method := (
		&"configure_reference_high"
		if _streaming_profile.is_empty()
		else &"configure_streaming_profile"
	)
	var configured: Dictionary = (
		{
			"accepted": true,
			"status": "ADOPTED_TEST_OVERRIDE"
		}
		if adopt_test_override
		else (
			_native_runtime.call(
				configure_method,
				NATIVE_DEVICE_IDENTITY
			)
			if _streaming_profile.is_empty()
			else _native_runtime.call(
				configure_method,
				NATIVE_DEVICE_IDENTITY,
				_streaming_profile
			)
		)
	)
	if not bool(configured.get("accepted", false)):
		return _record_error(
			String(configured.get("status", "CONFIGURE_FAILED")),
			String(configure_method),
			configured
		)
	# `_native_configured` is set only after every step below succeeds.
	# Setting it earlier would let a later failure leave the cache
	# half-initialised: the next call would short-circuit to OK with a null
	# page-descriptor context and crash on first use.
	# `configure_reference_high` is idempotent for the same device identity,
	# so retrying costs nothing.
	var limits_error := _derive_configured_limits()
	if limits_error != OK:
		return limits_error
	if _page_descriptor_context == null:
		_page_descriptor_context = RenderingDeviceContext.create(
			RenderingServer.get_rendering_device()
		)
	if _page_descriptor_context == null:
		return _record_error(
			"GDGS_PAGE_DESCRIPTOR_CONTEXT_UNAVAILABLE",
			"ensure_native_runtime",
			{}
		)
	_native_configured = true
	return OK

# The approved budget is the single authority for the per-view ceilings. They
# are read once, right after `configure_reference_high` succeeds, and the cache
# refuses to admit views at all if the runtime does not publish them.
func _derive_configured_limits() -> Error:
	var snapshot: Dictionary = _native_runtime.call(&"snapshot")
	var maximum_active_views := int(
		snapshot.get("configured_maximum_active_views", 0)
	)
	var sort_workspace_bytes := int(
		snapshot.get("configured_sort_workspace_bytes_per_view", 0)
	)
	var overlap_pairs := int(
		snapshot.get("configured_overlap_pairs_per_view", 0)
	)
	var maximum_pending_uploads := int(
		snapshot.get("configured_maximum_pending_uploads", 1)
	)
	if (
		maximum_active_views <= 0
		or sort_workspace_bytes <= 0
		or overlap_pairs <= 0
	):
		return _record_error(
			"GDGS_CONFIGURED_VIEW_LIMITS_UNAVAILABLE",
			"derive_configured_limits",
			{
				"configured_maximum_active_views":
					maximum_active_views,
				"configured_sort_workspace_bytes_per_view":
					sort_workspace_bytes,
				"configured_overlap_pairs_per_view": overlap_pairs
			}
		)
	_configured_maximum_active_views = maximum_active_views
	_configured_sort_workspace_bytes_per_view = sort_workspace_bytes
	_configured_overlap_pairs_per_view = overlap_pairs
	_configured_maximum_pending_uploads = maxi(
		1,
		maximum_pending_uploads
	)
	var approved_workspace_ceiling := mini(
		sort_workspace_bytes,
		Capacity.MAX_WORKSPACE_BUDGET_BYTES
	)
	_workspace_budget_bytes = (
		mini(_workspace_budget_bytes, approved_workspace_ceiling)
		if _workspace_budget_explicit
		else approved_workspace_ceiling
	)
	# The configured budget is only a ceiling for the capacity search, not an
	# allocation, so it is deliberately NOT compared against the approved
	# per-view limit here. What the contract bounds is the workspace a view
	# actually accounts for, which is enforced in
	# `_compute_view_workspace_accounting`.
	return OK

func get_configured_view_limits() -> Dictionary:
	return {
		"maximum_active_views": _configured_maximum_active_views,
		"sort_workspace_bytes_per_view":
			_configured_sort_workspace_bytes_per_view,
		"overlap_pairs_per_view": _configured_overlap_pairs_per_view,
		"derived": (
			_configured_maximum_active_views > 0
			and _configured_sort_workspace_bytes_per_view > 0
			and _configured_overlap_pairs_per_view > 0
		)
	}

func _initialize_page_upload_priority(
	page: PageState,
	fallback_priority: String
) -> void:
	var selection_generation := int(
		_frontier_snapshot.get("selection_generation", 0)
	)
	var priorities: Dictionary = _frontier_snapshot.get(
		"priority_by_content_identity",
		{}
	)
	_set_desired_upload_priority(
		page,
		String(priorities.get(
			page.content_identity,
			fallback_priority
		)),
		selection_generation
	)

func _enqueue_page_upload(
	page: PageState,
	operation: String
) -> Dictionary:
	if is_page_ready_frontier_enabled():
		if not _native_runtime.has_method(
			&"enqueue_upload_prioritized"
		):
			return {
				"accepted": false,
				"status": "GDGS_NATIVE_UPLOAD_PRIORITY_API_UNAVAILABLE"
			}
		var prioritized: Dictionary = _native_runtime.call(
			&"enqueue_upload_prioritized",
			page.upload_id,
			page.content_identity,
			page.generation,
			page.unaligned_bytes,
			page.desired_upload_priority_tier,
			page.desired_upload_priority_generation
		)
		if bool(prioritized.get("accepted", false)):
			page.applied_upload_priority_tier = (
				page.desired_upload_priority_tier
			)
			page.applied_upload_priority_generation = (
				page.desired_upload_priority_generation
			)
		return prioritized
	var legacy: Dictionary = _native_runtime.call(
		&"enqueue_upload",
		page.upload_id,
		page.content_identity,
		page.generation,
		page.unaligned_bytes
	)
	if bool(legacy.get("accepted", false)):
		page.applied_upload_priority_generation = 0
	return legacy

func _admit_page(candidate: Dictionary) -> Error:
	var page_id := int(candidate["page_id"])
	var identity := String(candidate["content_identity"])
	var payload: PackedByteArray = candidate.get(
		"point_data_byte",
		PackedByteArray()
	)
	var payload_source: Resource = candidate.get(
		"payload_source",
		null
	)
	var unaligned_bytes := int(candidate["unaligned_bytes"])
	var admitted: Dictionary = (
		_native_runtime.call(
			&"admit_page_source",
			payload_source
		)
		if payload_source != null
		else _native_runtime.call(
			&"admit_page",
			identity,
			String(candidate["content_hash"]),
			int(candidate["schema_version"]),
			int(candidate["layout_version"]),
			int(candidate["shader_version"]),
			int(candidate["point_count"]),
			candidate["aabb_min"],
			candidate["aabb_max"],
			String(candidate["coordinate_space"]),
			payload
		)
	)
	if not bool(admitted.get("accepted", false)):
		return _record_error(
			String(admitted.get("status", "ADMIT_FAILED")),
			"admit_page",
			admitted
		)
	var generation := int(admitted.get("generation", 0))
	var class_bytes := int(admitted.get("class_bytes", 0))
	var buffer_rid: RID = admitted.get("buffer_rid", RID())
	if (
		generation <= 0
		or class_bytes < unaligned_bytes
		or not buffer_rid.is_valid()
		or int(admitted.get("buffer_offset_bytes", -1)) != 0
		or int(admitted.get("physical_bytes", 0))
			!= unaligned_bytes
		or (
			payload_source != null
			and (
				String(admitted.get("content_identity", ""))
					!= identity
				or String(admitted.get("content_hash", ""))
					!= String(candidate["content_hash"])
				or int(admitted.get("point_count", 0))
					!= int(candidate["point_count"])
				or int(admitted.get("schema_version", 0))
					!= int(candidate["schema_version"])
				or int(admitted.get("layout_version", 0))
					!= int(candidate["layout_version"])
				or int(admitted.get("shader_version", 0))
					!= int(candidate["shader_version"])
				or int(admitted.get("sh_degree", -1))
					!= int(candidate.get("sh_degree", 0))
				or int(admitted.get("unaligned_bytes", 0))
					!= unaligned_bytes
				or String(admitted.get("coordinate_space", ""))
					!= String(candidate["coordinate_space"])
				or admitted.get("aabb_min", null)
					!= candidate["aabb_min"]
				or admitted.get("aabb_max", null)
					!= candidate["aabb_max"]
			)
		)
	):
		if generation > 0:
			_native_runtime.call(
				&"abandon_unsubmitted_page",
				identity,
				generation
			)
		return _record_error(
			"GDGS_NATIVE_PAGE_ALLOCATION_INVALID",
			"admit_page",
			admitted
		)
	var page := PageState.new()
	page.page_id = page_id
	page.content_identity = identity
	page.content_hash = String(candidate["content_hash"])
	page.point_count = int(candidate["point_count"])
	page.layout_version = int(candidate["layout_version"])
	page.shader_version = int(candidate["shader_version"])
	page.sh_degree = int(candidate.get("sh_degree", 0))
	page.unaligned_bytes = unaligned_bytes
	page.class_bytes = class_bytes
	page.payload = payload
	page.payload_source = payload_source
	var enhancement_value: Variant = candidate.get("enhancement", {})
	page.enhancement_candidate = (
		(enhancement_value as Dictionary).duplicate(true)
		if enhancement_value is Dictionary
		else {}
	)
	page.generation = generation
	page.state = PAGE_UPLOADING
	page.descriptor = (
		_page_descriptor_context.wrap_borrowed_storage_buffer(buffer_rid)
	)
	page.upload_id = "gdgs-paged-%d-%d" % [
		page_id,
		generation
	]
	_initialize_page_upload_priority(
		page,
		# Registered physical candidates are either current Cesium intent or a
		# standalone first-visible page. Only the adapter's explicit immutable
		# map may classify a page as approved preload.
		UPLOAD_PRIORITY_CURRENT_BASE
	)
	var enqueued := _enqueue_page_upload(page, "enqueue_upload")
	if not bool(enqueued.get("accepted", false)):
		_native_runtime.call(
			&"abandon_unsubmitted_page",
			page.content_identity,
			page.generation
		)
		return _record_error(
			String(enqueued.get("status", "ENQUEUE_FAILED")),
			"enqueue_upload",
			enqueued
		)
	_pages[page_id] = page
	return OK

func _advance_enhancement_planes(candidates: Array) -> Error:
	if not is_page_ready_frontier_enabled():
		return OK
	for candidate_value: Variant in candidates:
		if not candidate_value is Dictionary:
			continue
		var candidate: Dictionary = candidate_value
		var enhancement_value: Variant = candidate.get("enhancement", {})
		if not enhancement_value is Dictionary:
			continue
		var enhancement: Dictionary = enhancement_value
		if enhancement.is_empty():
			continue
		var page: PageState = _pages.get(
			int(candidate.get("page_id", 0)),
			null
		)
		if (
			page == null
			or page.state != PAGE_READY
			or page.enhancement != null
		):
			continue
		var admission_error := _admit_enhancement_plane(
			page,
			enhancement
		)
		if admission_error != OK:
			return admission_error
	return OK

func _admit_enhancement_plane(
	base_page: PageState,
	candidate: Dictionary
) -> Error:
	var payload_source: Resource = candidate.get(
		"payload_source",
		null
	)
	if payload_source == null:
		return _record_error(
			"GDGS_COMPACT_ENHANCEMENT_SOURCE_MISSING",
			"admit_page_enhancement",
			candidate
		)
	var admitted: Dictionary = _native_runtime.call(
		&"admit_page_enhancement_source",
		payload_source
	)
	if not bool(admitted.get("accepted", false)):
		if _enhancement_rejection_is_transient(admitted):
			return ERR_BUSY
		return _record_error(
			String(admitted.get("status", "ADMIT_FAILED")),
			"admit_page_enhancement",
			admitted
		)
	var identity := String(candidate.get("content_identity", ""))
	var generation := int(admitted.get("generation", 0))
	var unaligned_bytes := int(candidate.get("unaligned_bytes", 0))
	var class_bytes := int(admitted.get("class_bytes", 0))
	var buffer_rid: RID = admitted.get("buffer_rid", RID())
	if (
		generation <= 0
		or class_bytes < unaligned_bytes
		or not buffer_rid.is_valid()
		or int(admitted.get("buffer_offset_bytes", -1)) != 0
		or int(admitted.get("physical_bytes", 0)) != unaligned_bytes
		or String(admitted.get("content_identity", "")) != identity
		or String(admitted.get("content_hash", ""))
			!= String(candidate.get("content_hash", ""))
		or int(admitted.get("point_count", 0))
			!= int(candidate.get("point_count", 0))
		or int(admitted.get("schema_version", 0))
			!= int(candidate.get("schema_version", 0))
		or int(admitted.get("layout_version", 0))
			!= PAGE_LAYOUT_COMPACT_ENHANCEMENT
		or int(admitted.get("shader_version", 0))
			!= PAGE_SHADER_COMPACT
		or int(admitted.get("sh_degree", -1)) != base_page.sh_degree
		or int(admitted.get("unaligned_bytes", 0)) != unaligned_bytes
		or String(admitted.get("coordinate_space", ""))
			!= String(candidate.get("coordinate_space", ""))
		or admitted.get("aabb_min", null)
			!= candidate.get("aabb_min", null)
		or admitted.get("aabb_max", null)
			!= candidate.get("aabb_max", null)
	):
		if generation > 0:
			_native_runtime.call(
				&"abandon_unsubmitted_page",
				identity,
				generation
			)
		return _record_error(
			"GDGS_NATIVE_ENHANCEMENT_ALLOCATION_INVALID",
			"admit_page_enhancement",
			admitted
		)
	var plane := PageState.new()
	plane.page_id = base_page.page_id
	plane.content_identity = identity
	plane.content_hash = String(candidate.get("content_hash", ""))
	plane.point_count = int(candidate.get("point_count", 0))
	plane.layout_version = PAGE_LAYOUT_COMPACT_ENHANCEMENT
	plane.shader_version = PAGE_SHADER_COMPACT
	plane.sh_degree = base_page.sh_degree
	plane.unaligned_bytes = unaligned_bytes
	plane.class_bytes = class_bytes
	plane.payload_source = payload_source
	plane.generation = generation
	plane.state = PAGE_UPLOADING
	plane.descriptor = (
		_page_descriptor_context.wrap_borrowed_storage_buffer(buffer_rid)
	)
	plane.upload_id = "gdgs-paged-enh-%d-%d" % [
		base_page.page_id,
		generation
	]
	_initialize_page_upload_priority(
		plane,
		UPLOAD_PRIORITY_CURRENT_ENHANCEMENT
	)
	var enqueued := _enqueue_page_upload(
		plane,
		"enqueue_enhancement_upload"
	)
	if not bool(enqueued.get("accepted", false)):
		_native_runtime.call(
			&"abandon_unsubmitted_page",
			plane.content_identity,
			plane.generation
		)
		if _enhancement_rejection_is_transient(enqueued):
			return ERR_BUSY
		return _record_error(
			String(enqueued.get("status", "ENQUEUE_FAILED")),
			"enqueue_enhancement_upload",
			enqueued
		)
	base_page.enhancement = plane
	return OK

func _enhancement_rejection_is_transient(detail: Dictionary) -> bool:
	var status := String(detail.get("status", ""))
	return (
		_contains_budget_failure_code(detail)
		or status == "STAGING_EXCEEDED"
		or status == "UPLOAD_SLICE_PENDING"
		or status == "MAXIMUM_PENDING_UPLOADS_REACHED"
	)

func _apply_pending_upload_priority_updates() -> Error:
	if not is_page_ready_frontier_enabled():
		return OK
	if not _native_runtime.has_method(&"update_upload_priority"):
		return _record_error(
			"GDGS_NATIVE_UPLOAD_PRIORITY_API_UNAVAILABLE",
			"update_upload_priority",
			{}
		)
	for page: PageState in _all_page_planes():
		if (
			page.state != PAGE_UPLOADING
			or page.final_submission_id != 0
			or page.desired_upload_priority_generation <= 0
		):
			continue
		if (
			page.desired_upload_priority_generation
				< page.applied_upload_priority_generation
		):
			return _record_error(
				"GDGS_UPLOAD_PRIORITY_GENERATION_STALE",
				"update_upload_priority",
				{
					"upload_id": page.upload_id,
					"desired_generation":
						page.desired_upload_priority_generation,
					"applied_generation":
						page.applied_upload_priority_generation
				}
			)
		if (
			page.desired_upload_priority_generation
				== page.applied_upload_priority_generation
		):
			if (
				page.desired_upload_priority_tier
				!= page.applied_upload_priority_tier
			):
				return _record_error(
					"GDGS_UPLOAD_PRIORITY_GENERATION_CONFLICT",
					"update_upload_priority",
					{
						"upload_id": page.upload_id,
						"generation":
							page.desired_upload_priority_generation,
						"desired_priority":
							page.desired_upload_priority_tier,
						"applied_priority":
							page.applied_upload_priority_tier
					}
				)
			continue
		var updated: Dictionary = _native_runtime.call(
			&"update_upload_priority",
			page.upload_id,
			page.desired_upload_priority_tier,
			page.desired_upload_priority_generation
		)
		if not bool(updated.get("accepted", false)):
			return _record_error(
				String(updated.get(
					"status",
					"GDGS_UPLOAD_PRIORITY_UPDATE_FAILED"
				)),
				"update_upload_priority",
				{
					"upload_id": page.upload_id,
					"priority_tier":
						page.desired_upload_priority_tier,
					"priority_generation":
						page.desired_upload_priority_generation,
					"native": updated
				}
			)
		page.applied_upload_priority_tier = (
			page.desired_upload_priority_tier
		)
		page.applied_upload_priority_generation = (
			page.desired_upload_priority_generation
		)
	return OK

func _pump_uploads() -> Error:
	var needs_upload := false
	for page: PageState in _all_page_planes():
		if (
			page.state == PAGE_UPLOADING
			and page.final_submission_id == 0
		):
			needs_upload = true
			break
	if not needs_upload:
		return OK
	var physical_frame := int(Engine.get_frames_drawn())
	if physical_frame == _native_last_upload_frame:
		return ERR_BUSY
	var priority_error := _apply_pending_upload_priority_updates()
	if priority_error != OK:
		return priority_error
	_native_last_upload_frame = physical_frame
	_native_last_upload_frame_bytes = 0
	var frame: Dictionary = _native_runtime.call(
		&"begin_upload_frame"
	)
	if not bool(frame.get("accepted", false)):
		return _record_error(
			String(frame.get("status", "UPLOAD_FRAME_FAILED")),
			"begin_upload_frame",
			frame
		)
	_upload_scheduler_telemetry = {
		"upload_scheduling_epoch": int(
			frame.get("upload_scheduling_epoch", 0)
		),
		"queued_upload_count_by_priority": Dictionary(
			frame.get("queued_upload_count_by_priority", {})
		).duplicate(true),
		"queued_upload_bytes_by_priority": Dictionary(
			frame.get("queued_upload_bytes_by_priority", {})
		).duplicate(true),
		"oldest_queue_age_frames_by_tier": Dictionary(
			frame.get("oldest_queue_age_frames_by_tier", {})
		).duplicate(true),
		"submitted_slice_count_by_priority": Dictionary(
			frame.get("submitted_slice_count_by_priority", {})
		).duplicate(true),
		"starved_frame_count_by_priority": Dictionary(
			frame.get("starved_frame_count_by_priority", {})
		).duplicate(true),
		"upload_priority_update_count": int(
			frame.get("upload_priority_update_count", 0)
		),
		"stale_upload_priority_update_count": int(
			frame.get("stale_upload_priority_update_count", 0)
		),
		"conflicting_upload_priority_update_count": int(
			frame.get("conflicting_upload_priority_update_count", 0)
		)
	}
	var submission_id := int(frame.get("submission_id", 0))
	for slice_value: Variant in frame.get("slices", []):
		var slice: Dictionary = slice_value
		var upload_id := String(slice.get("upload_id", ""))
		var page: PageState = _find_page_by_upload_id(upload_id)
		if page == null:
			return _record_error(
				"GDGS_UNKNOWN_UPLOAD_SLICE",
				"begin_upload_frame",
				slice
			)
		var source_offset := int(
			slice.get("source_offset_bytes", -1)
		)
		var slice_bytes := int(slice.get("slice_bytes", 0))
		if (
			submission_id <= 0
			or source_offset < 0
			or slice_bytes <= 0
			or source_offset != page.uploaded_bytes
			or source_offset + slice_bytes > page.unaligned_bytes
		):
			return _record_error(
				"GDGS_UPLOAD_SLICE_RANGE_INVALID",
				"begin_upload_frame",
				slice
			)
		var written: Dictionary = (
			_native_runtime.call(
				&"write_upload_slice_from_source",
				upload_id,
				submission_id,
				source_offset
			)
			if page.payload_source != null
			else _native_runtime.call(
				&"write_upload_slice",
				upload_id,
				submission_id,
				source_offset,
				page.payload.slice(
					source_offset,
					source_offset + slice_bytes
				)
			)
		)
		if not bool(written.get("accepted", false)):
			return _record_error(
				String(written.get("status", "UPLOAD_WRITE_FAILED")),
				"write_upload_slice",
				written
			)
		page.uploaded_bytes += slice_bytes
		_native_last_upload_frame_bytes += slice_bytes
		if bool(slice.get("final_slice", false)):
			if page.uploaded_bytes != page.unaligned_bytes:
				return _record_error(
					"GDGS_FINAL_UPLOAD_SIZE_MISMATCH",
					"write_upload_slice",
					slice
				)
			page.final_submission_id = submission_id
			var readiness: Dictionary = _native_runtime.call(
				&"record_readiness",
				page.upload_id,
				page.generation,
				page.layout_version,
				submission_id
			)
			if not bool(readiness.get("accepted", false)):
				return _record_error(
					String(
						readiness.get(
							"status",
							"READINESS_FAILED"
						)
					),
					"record_readiness",
					readiness
				)
			page.readiness_recorded = true
			var proof: Dictionary = _native_runtime.call(
				&"submit_completion_proof",
				page.content_identity,
				page.generation,
				submission_id,
				0,
				mini(4, page.unaligned_bytes)
			)
			if not bool(proof.get("accepted", false)):
				return _record_error(
					String(proof.get("status", "PROOF_FAILED")),
					"submit_completion_proof",
					proof
				)
			page.proof_scheduled = true
			page.proof_scheduled_frame = physical_frame
	return ERR_BUSY

func _ensure_submitted_candidate_completion(
	candidates: Array
) -> Error:
	# Godot normally publishes the initial buffer_get_data_async callback
	# without intervention. Some backend/driver combinations can retain the
	# final callback when no later device work exists. For any physically
	# submitted member of the exact Cesium candidate group, a later render
	# event that still observes it pending enqueues one bounded asynchronous
	# marker. The marker's real GPU readback is the completion proof; the
	# render event only decides when to enqueue it and never substitutes for
	# GPU completion. Atomic publication still waits for the complete
	# Cesium-selected set.
	if (
		_native_runtime == null
		or not is_instance_valid(_native_runtime)
		or candidates.is_empty()
	):
		return OK
	var submitted_pages: Array[PageState] = []
	var newest_proof_frame := -1
	for candidate_value: Variant in candidates:
		var candidate: Dictionary = candidate_value
		var base_page: PageState = _pages.get(
			int(candidate.get("page_id", 0)),
			null
		)
		if base_page == null:
			continue
		var candidate_planes: Array[PageState] = [base_page]
		if base_page.enhancement != null:
			candidate_planes.push_back(base_page.enhancement)
		for page: PageState in candidate_planes:
			if page.state == PAGE_READY:
				continue
			if (
				page.state != PAGE_UPLOADING
				or page.final_submission_id <= 0
				or not page.readiness_recorded
				or not page.proof_scheduled
			):
				continue
			submitted_pages.push_back(page)
			newest_proof_frame = maxi(
				newest_proof_frame,
				page.proof_scheduled_frame
			)
	if submitted_pages.is_empty():
		return OK
	for page: PageState in submitted_pages:
		if page.completion_liveness_marker_scheduled:
			return OK
	# This must be a later drawn-frame event than the initial proof request.
	# It is an ordering boundary for the bounded enqueue, not a readiness
	# timeout and not a configurable quality/budget constant.
	if int(Engine.get_frames_drawn()) <= newest_proof_frame:
		return OK
	var native_before: Dictionary = _native_runtime.call(
		&"snapshot"
	)
	if int(native_before.get("pending_completion_proofs", 0)) <= 0:
		_poll_native_runtime()
		return OK
	var marker_page: PageState = submitted_pages.back()
	var marker_result: Dictionary = _native_runtime.call(
		&"submit_completion_liveness_marker",
		marker_page.content_identity,
		marker_page.generation,
		0,
		mini(4, marker_page.unaligned_bytes)
	)
	if not bool(marker_result.get("accepted", false)):
		return _record_error(
			String(
				marker_result.get(
					"status",
					"GDGS_COMPLETION_LIVENESS_MARKER_FAILED"
				)
			),
			"submit_completion_liveness_marker",
			{
				"candidate_count": candidates.size(),
				"native_before": native_before,
				"marker": marker_result
			}
		)
	for page: PageState in submitted_pages:
		page.completion_liveness_marker_scheduled = true
	return OK

func _poll_native_runtime() -> void:
	if _native_runtime == null or not is_instance_valid(_native_runtime):
		return
	for publication_value: Variant in _native_runtime.call(
		&"poll_publications"
	):
		var publication: Dictionary = publication_value
		var page: PageState = _find_page_by_identity(
			String(publication.get("content_identity", ""))
		)
		if (
			page != null
			and page.generation
				== int(publication.get("owner_generation", 0))
			and page.final_submission_id
				== int(publication.get("submission_id", 0))
		):
			page.state = PAGE_READY
			page.ready_frame = int(Engine.get_frames_drawn())
			# PackedByteArray is copy-on-write, so upload did not duplicate the
			# backing allocation. Release even that shared CPU reference once
			# the matching generation is ready; world/resource ownership stays
			# authoritative and no renderer-side decoded cache remains.
			page.payload = PackedByteArray()
			page.payload_source = null
	for retirement_value: Variant in _native_runtime.call(
		&"poll_retirements"
	):
		var retirement: Dictionary = retirement_value
		var retirement_key := "%s#%d" % [
			String(retirement.get("content_identity", "")),
			int(retirement.get("generation", 0))
		]
		_retiring_pages.erase(retirement_key)
		if (
			_transition != null
			and _transition.retirement_keys.has(retirement_key)
		):
			_transition.retirement_keys.erase(retirement_key)
	var retirement_error := _continue_transition_retirements()
	if retirement_error != OK:
		return
	_try_finish_transition_retirement()

func _retire_page(
	page: PageState,
	track_transition: bool = false
) -> Error:
	if page == null or not _pages.has(page.page_id):
		return OK
	if page.enhancement != null:
		var enhancement_error := _request_plane_retirement(
			page.enhancement,
			track_transition
		)
		if enhancement_error != OK:
			return enhancement_error
		page.enhancement = null
	var base_error := _request_plane_retirement(
		page,
		track_transition
	)
	if base_error != OK:
		return base_error
	_pages.erase(page.page_id)
	return OK

func _request_plane_retirement(
	page: PageState,
	track_transition: bool
) -> Error:
	var retired: Dictionary = _native_runtime.call(
		&"request_page_retirement",
		page.content_identity,
		page.generation,
		0,
		mini(4, page.unaligned_bytes)
	)
	if not bool(retired.get("accepted", false)):
		return _record_error(
			String(retired.get("status", "RETIREMENT_FAILED")),
			"request_page_retirement",
			retired
		)
	var retirement_key := "%s#%d" % [
		page.content_identity,
		page.generation
	]
	_retiring_pages[retirement_key] = {
		"submission_id": int(retired.get("submission_id", 0)),
		"class_bytes": page.class_bytes,
		"content_identity": page.content_identity,
		"generation": page.generation
	}
	if track_transition and _transition != null:
		_transition.retirement_keys[retirement_key] = true
	return OK

func _occlusion_summary_descriptor(
	state: ViewState,
	render_target_index: int
):
	if not state.occlusion_summary_enabled:
		# Binding 9 is dynamically disabled by the push constant. Reusing the
		# already-required stats buffer as the inert descriptor preserves the
		# exact occlusion-off allocation set instead of creating a sink buffer.
		return state.descriptors["page_compositor_stats"]
	match render_target_index:
		1:
			return state.descriptors["occlusion_summary_staging"]
		2:
			return state.descriptors["occlusion_summary_staging_2"]
	return state.descriptors["occlusion_summary"]

func _rebuild_view_state(state: ViewState) -> Error:
	var accounting := _compute_view_workspace_accounting(
		state.scratch_point_capacity,
		state.active_references.size(),
		state.texture_size
	)
	var layout: Dictionary = accounting.get("layout", {})
	if not bool(accounting.get("valid", false)):
		return _fail_view(
			state,
			String(
				accounting.get(
					"error_id",
					"GDGS_PAGED_WORKSPACE_EXHAUSTED"
				)
			),
			accounting
		)
	state.accounted_workspace_bytes = int(
		accounting["accounted_workspace_bytes"]
	)
	state.workspace_accounting = accounting.duplicate(true)
	state.speculative_render_target_enabled = bool(
		accounting.get(
			"speculative_render_target_enabled",
			false
		)
	)
	state.render_target_count = int(
		accounting.get("render_target_count", 1)
	)
	state.visible_render_target_index = 0
	if (
		not bool(layout.get("valid", false))
		or int(layout.get("pair_capacity", 0)) <= 0
	):
		return _fail_view(
			state,
			String(
				layout.get(
					"error_id",
					"GDGS_PAGED_WORKSPACE_EXHAUSTED"
				)
			),
			layout
		)
	state.workspace_layout = layout
	state.context = RenderingDeviceContext.create(
		RenderingServer.get_rendering_device()
	)
	var shader_paths := {
		"projection": SHADER_PROJECTION,
		"prefix_blocks": SHADER_PREFIX_BLOCKS,
		"prefix_block_sums": SHADER_PREFIX_BLOCK_SUMS,
		"group_complete": SHADER_GROUP_COMPLETE,
		"admission": SHADER_ADMISSION,
		"emit": SHADER_EMIT,
		"radix_upsweep": SHADER_RADIX_UPSWEEP,
		"radix_spine": SHADER_RADIX_SPINE,
		"radix_downsweep": SHADER_RADIX_DOWNSWEEP,
		"boundaries": SHADER_BOUNDARIES,
		"render": SHADER_RENDER
	}
	if state.page_tile_compositor_enabled:
		shader_paths["radix_upsweep"] = SHADER_PAGE_RADIX_UPSWEEP
		shader_paths["radix_downsweep"] = SHADER_PAGE_RADIX_DOWNSWEEP
		shader_paths["projection_compact"] = (
			SHADER_PROJECTION_COMPACT
		)
		shader_paths["page_prefix_block_sums"] = (
			SHADER_PAGE_PREFIX_BLOCK_SUMS
		)
		shader_paths["page_emit"] = SHADER_PAGE_EMIT
		shader_paths["page_compact_ranges"] = (
			SHADER_PAGE_COMPACT_RANGES
		)
		shader_paths["page_tile_kway"] = SHADER_PAGE_TILE_KWAY
	if state.occlusion_summary_enabled:
		shader_paths["occlusion_query"] = SHADER_OCCLUSION_QUERY
	for shader_name: String in shader_paths:
		var shader: RID = state.context.load_shader(
			shader_paths[shader_name]
		)
		if not shader.is_valid():
			return _fail_view(
				state,
				"GDGS_PAGED_SHADER_CREATE_FAILED",
				{"shader": shader_paths[shader_name]}
			)
		state.shaders[shader_name] = shader

	var pair_capacity := int(layout["pair_capacity"])
	var allocations: Dictionary = layout["allocations"]
	var block_dims := PackedInt32Array()
	block_dims.resize(6)
	block_dims.fill(1)
	block_dims[0] = int(layout["partition_count"])
	block_dims[3] = ceili(pair_capacity / 256.0)

	state.descriptors["culled_splats"] = (
		state.context.create_empty_storage_buffer(
			state.scratch_point_capacity
				* FLOATS_PER_CULLED_SPLAT
				* BYTES_PER_FLOAT
		)
	)
	state.descriptors["projection_ranges"] = (
		state.context.create_empty_storage_buffer(
			int(allocations["projection_ranges"])
		)
	)
	state.descriptors["prefix_block_sums"] = (
		state.context.create_empty_storage_buffer(
			int(allocations["prefix_block_sums"])
		)
	)
	state.descriptors["telemetry"] = (
		state.context.create_empty_storage_buffer(
			Capacity.TELEMETRY_BYTES
		)
	)
	state.descriptors["grid_dimensions"] = (
		state.context.create_storage_buffer(
			6 * 4,
			block_dims.to_byte_array(),
			RenderingDevice.STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT
		)
	)
	state.descriptors["histogram"] = (
		state.context.create_empty_storage_buffer(
			int(allocations["histogram"])
		)
	)
	state.descriptors["sort_keys"] = (
		state.context.create_empty_storage_buffer(
			int(allocations["key_records"])
		)
	)
	state.descriptors["sort_values"] = (
		state.context.create_empty_storage_buffer(
			int(allocations["values"])
		)
	)
	var transform_bytes := _build_transform_bytes(
		state.active_references
	)
	state.descriptors["instance_transforms"] = (
		state.context.create_storage_buffer(
			transform_bytes.size(),
			transform_bytes
		)
	)
	state.descriptors["uniforms"] = (
		state.context.create_uniform_buffer(
			PROJECTION_UNIFORM_BYTES
		)
	)
	state.descriptors["prefix_constants"] = (
		state.context.create_uniform_buffer(
			PREFIX_CONSTANTS_BYTES
		)
	)
	state.descriptors["tile_bounds"] = (
		state.context.create_empty_storage_buffer(
			int(allocations["tile_bounds"])
		)
	)
	state.descriptors["tile_splat_pos"] = (
		state.context.create_empty_storage_buffer(4 * 4)
	)
	if state.page_tile_compositor_enabled:
		state.descriptors["page_pairs"] = (
			state.context.create_empty_storage_buffer(
				int(allocations["page_pairs"])
			)
		)
		state.descriptors["page_tile_ranges"] = (
			state.context.create_empty_storage_buffer(
				int(allocations["page_tile_ranges"])
			)
		)
		state.descriptors["page_stream_info"] = (
			state.context.create_empty_storage_buffer(
				int(allocations["page_stream_info"])
			)
		)
		state.descriptors["page_state"] = (
			state.context.create_empty_storage_buffer(
				int(allocations["page_state"])
			)
		)
		state.descriptors["page_compositor_stats"] = (
			state.context.create_empty_storage_buffer(
				int(allocations["page_compositor_stats"])
			)
		)
	state.descriptors["render_texture"] = state.context.create_texture(
		state.texture_size,
		RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT
	)
	state.descriptors["depth_texture"] = state.context.create_texture(
		state.texture_size,
		RenderingDevice.DATA_FORMAT_R32_SFLOAT
	)
	if state.page_tile_compositor_enabled:
		if state.occlusion_summary_enabled:
			state.descriptors["occlusion_summary"] = (
				state.context.create_empty_storage_buffer(
					state.occlusion_summary_bytes
				)
			)
	if state.speculative_render_target_enabled:
		state.descriptors["render_texture_staging"] = (
			state.context.create_texture(
				state.texture_size,
				RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT
			)
		)
		state.descriptors["depth_texture_staging"] = (
			state.context.create_texture(
				state.texture_size,
				RenderingDevice.DATA_FORMAT_R32_SFLOAT
			)
		)
		if state.occlusion_summary_enabled:
			state.descriptors["occlusion_summary_staging"] = (
				state.context.create_empty_storage_buffer(
					state.occlusion_summary_bytes
				)
			)
	if state.render_target_count >= 3:
		state.descriptors["render_texture_staging_2"] = (
			state.context.create_texture(
				state.texture_size,
				RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT
			)
		)
		state.descriptors["depth_texture_staging_2"] = (
			state.context.create_texture(
				state.texture_size,
				RenderingDevice.DATA_FORMAT_R32_SFLOAT
			)
		)
		if state.occlusion_summary_enabled:
			state.descriptors["occlusion_summary_staging_2"] = (
				state.context.create_empty_storage_buffer(
					state.occlusion_summary_bytes
				)
			)
	for descriptor_name: String in state.descriptors:
		var descriptor = state.descriptors[descriptor_name]
		if descriptor == null or not descriptor.rid.is_valid():
			return _fail_view(
				state,
				"GDGS_PAGED_GPU_ALLOCATION_FAILED",
				{"descriptor": descriptor_name}
			)

	var page_ids: Dictionary = {}
	for reference: Dictionary in state.active_references:
		page_ids[int(reference["page_id"])] = true
	for page_id: Variant in page_ids:
		var page: PageState = _pages.get(page_id, null)
		if (
			page == null
			or page.state != PAGE_READY
			or page.descriptor == null
			or not page.descriptor.rid.is_valid()
		):
			return _fail_view(
				state,
				"GDGS_PAGED_RESIDENT_PAGE_MISSING",
				{"page_id": page_id}
			)
		var borrowed = state.context.wrap_borrowed_storage_buffer(
			page.descriptor.rid
		)
		if page.layout_version == PAGE_LAYOUT_LEGACY:
			state.projection_shader_names[page_id] = "projection"
			state.projection_sh_degrees[page_id] = 3
			state.projection_sets[page_id] = (
				state.context.create_descriptor_set([
					borrowed,
					state.descriptors["culled_splats"],
					state.descriptors["projection_ranges"],
					state.descriptors["instance_transforms"],
					state.descriptors["uniforms"]
				], state.shaders["projection"], 0)
			)
		elif page.layout_version == PAGE_LAYOUT_COMPACT_BASE:
			var enhancement_buffer = state.descriptors[
				"tile_splat_pos"
			]
			var effective_sh_degree := 0
			if (
				_view_enhancement_enabled(state.view_identity)
				and page.enhancement != null
				and page.enhancement.state == PAGE_READY
				and page.enhancement.descriptor != null
				and page.enhancement.descriptor.rid.is_valid()
			):
				enhancement_buffer = (
					state.context.wrap_borrowed_storage_buffer(
						page.enhancement.descriptor.rid
					)
				)
				effective_sh_degree = page.sh_degree
			state.projection_shader_names[page_id] = (
				"projection_compact"
			)
			state.projection_sh_degrees[page_id] = (
				effective_sh_degree
			)
			state.projection_sets[page_id] = (
				state.context.create_descriptor_set([
					borrowed,
					enhancement_buffer,
					state.descriptors["culled_splats"],
					state.descriptors["projection_ranges"],
					state.descriptors["instance_transforms"],
					state.descriptors["uniforms"]
				], state.shaders["projection_compact"], 0)
			)
		else:
			return _fail_view(
				state,
				"GDGS_PAGED_PAGE_LAYOUT_UNSUPPORTED",
				{"page_id": page_id, "layout": page.layout_version}
			)

	var prefix_blocks_set: RID = state.context.create_descriptor_set([
		state.descriptors["projection_ranges"],
		state.descriptors["prefix_block_sums"],
		state.descriptors["uniforms"]
	], state.shaders["prefix_blocks"], 0)
	var prefix_block_sum_descriptors: Array = [
		state.descriptors["prefix_block_sums"],
		state.descriptors["telemetry"],
		state.descriptors["prefix_constants"],
		state.descriptors["grid_dimensions"]
	]
	var prefix_block_sums_shader_name := "prefix_block_sums"
	if state.page_tile_compositor_enabled:
		prefix_block_sum_descriptors.push_back(
			state.descriptors["page_state"]
		)
		prefix_block_sums_shader_name = "page_prefix_block_sums"
	var prefix_block_sums_set: RID = (
		state.context.create_descriptor_set(
			prefix_block_sum_descriptors,
			state.shaders[prefix_block_sums_shader_name],
			0
		)
	)
	var admission_set: RID = state.context.create_descriptor_set([
		state.descriptors["projection_ranges"],
		state.descriptors["prefix_block_sums"],
		state.descriptors["telemetry"],
		state.descriptors["histogram"],
		state.descriptors["uniforms"]
	], state.shaders["admission"], 0)
	var emit_shader_name := (
		"page_emit"
		if state.page_tile_compositor_enabled
		else "emit"
	)
	var emit_set: RID = state.context.create_descriptor_set([
		state.descriptors["projection_ranges"],
		state.descriptors["sort_keys"],
		state.descriptors["sort_values"],
		state.descriptors["telemetry"],
		state.descriptors["uniforms"]
	], state.shaders[emit_shader_name], 0)
	var group_complete_set: RID = state.context.create_descriptor_set([
		state.descriptors["telemetry"],
		state.descriptors["grid_dimensions"]
	], state.shaders["group_complete"], 0)
	var radix_upsweep_set: RID = state.context.create_descriptor_set([
		state.descriptors["histogram"],
		state.descriptors["sort_keys"]
	], state.shaders["radix_upsweep"], 0)
	var radix_spine_set: RID = state.context.create_descriptor_set([
		state.descriptors["histogram"]
	], state.shaders["radix_spine"], 0)
	var radix_downsweep_set: RID = state.context.create_descriptor_set([
		state.descriptors["histogram"],
		state.descriptors["sort_keys"],
		state.descriptors["sort_values"]
	], state.shaders["radix_downsweep"], 0)
	var boundaries_set: RID = state.context.create_descriptor_set([
		state.descriptors["histogram"],
		state.descriptors["sort_keys"],
		state.descriptors["tile_bounds"]
	], state.shaders["boundaries"], 0)
	var render_set: RID = state.context.create_descriptor_set([
		state.descriptors["culled_splats"],
		state.descriptors["sort_values"],
		state.descriptors["tile_bounds"],
		state.descriptors["tile_splat_pos"],
		state.descriptors["render_texture"],
		state.descriptors["depth_texture"],
		state.descriptors["telemetry"]
	], state.shaders["render"], 0)
	var page_compact_ranges_set := RID()
	var page_compositor_set := RID()
	var page_compositor_staging_set := RID()
	var page_compositor_staging_2_set := RID()
	var occlusion_query_set := RID()
	if state.page_tile_compositor_enabled:
		page_compact_ranges_set = state.context.create_descriptor_set([
			state.descriptors["histogram"],
			state.descriptors["sort_keys"],
			state.descriptors["sort_values"],
			state.descriptors["page_pairs"],
			state.descriptors["page_tile_ranges"],
			state.descriptors["page_state"],
			state.descriptors["telemetry"]
		], state.shaders["page_compact_ranges"], 0)
		page_compositor_set = state.context.create_descriptor_set([
			state.descriptors["culled_splats"],
			state.descriptors["page_pairs"],
			state.descriptors["page_tile_ranges"],
			state.descriptors["page_stream_info"],
			state.descriptors["render_texture"],
			state.descriptors["depth_texture"],
			state.descriptors["page_compositor_stats"],
			state.descriptors["telemetry"],
			state.descriptors["tile_splat_pos"],
			_occlusion_summary_descriptor(state, 0)
		], state.shaders["page_tile_kway"], 0)
	if state.occlusion_summary_enabled:
		# The real query/result buffers are frame-owned and replace this set at
		# dispatch. This placeholder creates one bounded pipeline per view
		# without allocating any occlusion-off or per-frame dummy storage.
		var summary_descriptor = _occlusion_summary_descriptor(state, 0)
		occlusion_query_set = state.context.create_descriptor_set([
			summary_descriptor,
			summary_descriptor,
			summary_descriptor
		], state.shaders["occlusion_query"], 0)
	var render_staging_set := RID()
	var render_staging_2_set := RID()
	if state.speculative_render_target_enabled:
		render_staging_set = state.context.create_descriptor_set([
			state.descriptors["culled_splats"],
			state.descriptors["sort_values"],
			state.descriptors["tile_bounds"],
			state.descriptors["tile_splat_pos"],
			state.descriptors["render_texture_staging"],
			state.descriptors["depth_texture_staging"],
			state.descriptors["telemetry"]
		], state.shaders["render"], 0)
		if state.page_tile_compositor_enabled:
			page_compositor_staging_set = (
				state.context.create_descriptor_set([
					state.descriptors["culled_splats"],
					state.descriptors["page_pairs"],
					state.descriptors["page_tile_ranges"],
					state.descriptors["page_stream_info"],
					state.descriptors["render_texture_staging"],
					state.descriptors["depth_texture_staging"],
					state.descriptors["page_compositor_stats"],
					state.descriptors["telemetry"],
					state.descriptors["tile_splat_pos"],
					_occlusion_summary_descriptor(state, 1)
				], state.shaders["page_tile_kway"], 0)
			)
	if state.render_target_count >= 3:
		render_staging_2_set = state.context.create_descriptor_set([
			state.descriptors["culled_splats"],
			state.descriptors["sort_values"],
			state.descriptors["tile_bounds"],
			state.descriptors["tile_splat_pos"],
			state.descriptors["render_texture_staging_2"],
			state.descriptors["depth_texture_staging_2"],
			state.descriptors["telemetry"]
		], state.shaders["render"], 0)
		if state.page_tile_compositor_enabled:
			page_compositor_staging_2_set = (
				state.context.create_descriptor_set([
					state.descriptors["culled_splats"],
					state.descriptors["page_pairs"],
					state.descriptors["page_tile_ranges"],
					state.descriptors["page_stream_info"],
					state.descriptors["render_texture_staging_2"],
					state.descriptors["depth_texture_staging_2"],
					state.descriptors["page_compositor_stats"],
					state.descriptors["telemetry"],
					state.descriptors["tile_splat_pos"],
					_occlusion_summary_descriptor(state, 2)
				], state.shaders["page_tile_kway"], 0)
			)
	var uniform_sets := [
		prefix_blocks_set,
		prefix_block_sums_set,
		admission_set,
		emit_set,
		group_complete_set,
		radix_upsweep_set,
		radix_spine_set,
		radix_downsweep_set,
		boundaries_set,
		render_set
	]
	if state.page_tile_compositor_enabled:
		uniform_sets.push_back(page_compact_ranges_set)
		uniform_sets.push_back(page_compositor_set)
	if state.occlusion_summary_enabled:
		uniform_sets.push_back(occlusion_query_set)
	if state.speculative_render_target_enabled:
		uniform_sets.push_back(render_staging_set)
		if state.page_tile_compositor_enabled:
			uniform_sets.push_back(page_compositor_staging_set)
	if state.render_target_count >= 3:
		uniform_sets.push_back(render_staging_2_set)
		if state.page_tile_compositor_enabled:
			uniform_sets.push_back(page_compositor_staging_2_set)
	for uniform_set: RID in uniform_sets:
		if not uniform_set.is_valid():
			return _fail_view(
				state,
				"GDGS_PAGED_DESCRIPTOR_SET_FAILED",
				{}
			)
	for page_set: RID in state.projection_sets.values():
		if not page_set.is_valid():
			return _fail_view(
				state,
				"GDGS_PAGED_PROJECTION_SET_FAILED",
				{}
			)

	for reference: Dictionary in state.active_references:
		var page_id := int(reference["page_id"])
		var reference_projection_set: RID = state.projection_sets[
			page_id
		]
		var projection_shader_name := String(
			state.projection_shader_names.get(page_id, "")
		)
		if projection_shader_name.is_empty():
			return _fail_view(
				state,
				"GDGS_PAGED_PROJECTION_SHADER_MISSING",
				{"page_id": page_id}
			)
		state.projection_pipelines.push_back(
			state.context.create_pipeline(
				[ceili(int(reference["point_count"]) / 256.0), 1, 1],
				[reference_projection_set],
				state.shaders[projection_shader_name]
			)
		)
	state.pipelines["prefix_blocks"] = state.context.create_pipeline(
		[int(layout["prefix_block_count"]), 1, 1],
		[prefix_blocks_set],
		state.shaders["prefix_blocks"]
	)
	state.pipelines["prefix_block_sums"] = (
		state.context.create_pipeline(
			[1, 1, 1],
			[prefix_block_sums_set],
			state.shaders[prefix_block_sums_shader_name]
		)
	)
	state.pipelines["admission"] = state.context.create_pipeline(
		[ceili(state.scratch_point_capacity / 256.0), 1, 1],
		[admission_set],
		state.shaders["admission"]
	)
	state.pipelines["emit"] = state.context.create_pipeline(
		[ceili(state.scratch_point_capacity / 256.0), 1, 1],
		[emit_set],
		state.shaders[emit_shader_name]
	)
	state.pipelines["group_complete"] = (
		state.context.create_pipeline(
			[1, 1, 1],
			[group_complete_set],
			state.shaders["group_complete"]
		)
	)
	state.pipelines["radix_upsweep"] = state.context.create_pipeline(
		[],
		[radix_upsweep_set],
		state.shaders["radix_upsweep"]
	)
	state.pipelines["radix_spine"] = state.context.create_pipeline(
		[Capacity.RADIX, 1, 1],
		[radix_spine_set],
		state.shaders["radix_spine"]
	)
	state.pipelines["radix_downsweep"] = state.context.create_pipeline(
		[],
		[radix_downsweep_set],
		state.shaders["radix_downsweep"]
	)
	state.pipelines["boundaries"] = state.context.create_pipeline(
		[],
		[boundaries_set],
		state.shaders["boundaries"]
	)
	state.pipelines["render"] = state.context.create_pipeline(
		[state.tile_dims.x, state.tile_dims.y, 1],
		[render_set],
		state.shaders["render"]
	)
	if state.page_tile_compositor_enabled:
		state.pipelines["page_compact_ranges"] = (
			state.context.create_pipeline(
				[],
				[page_compact_ranges_set],
				state.shaders["page_compact_ranges"]
			)
		)
		state.pipelines["page_compositor"] = (
			state.context.create_pipeline(
				[state.tile_dims.x, state.tile_dims.y, 1],
				[page_compositor_set],
				state.shaders["page_tile_kway"]
			)
		)
	if state.occlusion_summary_enabled:
		state.pipelines["occlusion_query"] = (
			state.context.create_pipeline(
				[OCCLUSION_MAXIMUM_QUERIES, 1, 1],
				[occlusion_query_set],
				state.shaders["occlusion_query"]
			)
		)
	if state.speculative_render_target_enabled:
		state.pipelines["render_staging"] = (
			state.context.create_pipeline(
				[state.tile_dims.x, state.tile_dims.y, 1],
				[render_staging_set],
				state.shaders["render"]
			)
		)
		if state.page_tile_compositor_enabled:
			state.pipelines["page_compositor_staging"] = (
				state.context.create_pipeline(
					[state.tile_dims.x, state.tile_dims.y, 1],
					[page_compositor_staging_set],
					state.shaders["page_tile_kway"]
				)
			)
	if state.render_target_count >= 3:
		state.pipelines["render_staging_2"] = (
			state.context.create_pipeline(
				[state.tile_dims.x, state.tile_dims.y, 1],
				[render_staging_2_set],
				state.shaders["render"]
			)
		)
		if state.page_tile_compositor_enabled:
			state.pipelines["page_compositor_staging_2"] = (
				state.context.create_pipeline(
					[state.tile_dims.x, state.tile_dims.y, 1],
					[page_compositor_staging_2_set],
					state.shaders["page_tile_kway"]
				)
			)
	return OK

func _compute_view_workspace_accounting(
	scratch_point_count: int,
	reference_count: int,
	texture_size: Vector2i
) -> Dictionary:
	if (
		_configured_overlap_pairs_per_view <= 0
		or _configured_sort_workspace_bytes_per_view <= 0
	):
		return {
			"valid": false,
			"error_id": "GDGS_CONFIGURED_VIEW_LIMITS_UNAVAILABLE",
			"reason": "Approved per-view workspace limits are unknown"
		}
	var culled_splat_bytes := (
		scratch_point_count * CULLED_SPLAT_BYTES
	)
	var instance_transform_bytes := (
		reference_count * INSTANCE_TRANSFORM_BYTES
	)
	for fixed_storage: Dictionary in [
		{
			"name": "culled_splats",
			"bytes": culled_splat_bytes
		},
		{
			"name": "instance_transforms",
			"bytes": instance_transform_bytes
		}
	]:
		if (
			int(fixed_storage["bytes"])
			> Capacity.PORTABLE_STORAGE_BUFFER_RANGE_BYTES
		):
			return {
				"valid": false,
				"error_id": "GDGS_STORAGE_BUFFER_RANGE_EXCEEDED",
				"reason": (
					"Fixed view storage buffer exceeds the portable "
					+ "Vulkan range"
				),
				"allocation": fixed_storage["name"],
				"allocation_bytes": fixed_storage["bytes"],
				"storage_buffer_range_bytes":
					Capacity.PORTABLE_STORAGE_BUFFER_RANGE_BYTES
			}
	var render_target_bytes := (
		int(texture_size.x)
		* int(texture_size.y)
		* RENDER_TARGET_BYTES_PER_PIXEL
	)
	var fixed_non_target_bytes := (
		culled_splat_bytes
		+ instance_transform_bytes
		+ PROJECTION_UNIFORM_BYTES
		+ PREFIX_CONSTANTS_BYTES
		+ TILE_SPLAT_POSITION_BYTES
	)
	# V3 continuously refreshes a committed page-compositor view. Reserve its
	# non-visible publication target before the pair-capacity search so a large
	# settled viewport cannot consume that target's bytes as sort workspace and
	# then remain permanently unable to publish a refresh. Legacy v1/v2 retain
	# their opportunistic second-target accounting below.
	var requires_speculative_target := is_page_tile_compositor_enabled()
	var speculative_render_target_enabled := requires_speculative_target
	var render_target_count := 2 if requires_speculative_target else 1
	var accounted_render_target_bytes := (
		render_target_bytes * render_target_count
	)
	var accounted_overhead_bytes := (
		fixed_non_target_bytes + accounted_render_target_bytes
	)
	var available_layout_bytes := (
		_configured_sort_workspace_bytes_per_view
		- accounted_overhead_bytes
	)
	if available_layout_bytes <= 0:
		return {
			"valid": false,
			"error_id": "GDGS_VIEW_WORKSPACE_EXCEEDS_APPROVED_LIMIT",
			"reason": (
				"Fixed per-view workspace exceeds the approved ceiling"
			),
			"accounted_workspace_overhead_bytes":
				accounted_overhead_bytes,
			"available_layout_bytes": available_layout_bytes,
			"approved_sort_workspace_bytes_per_view":
				_configured_sort_workspace_bytes_per_view
		}
	# `_workspace_budget_bytes` remains the caller's independent projection/
	# sort ceiling. The approved per-view ceiling is a second, stricter bound
	# over every view-owned allocation, including composite targets. Search
	# only the intersection; never allocate first and reject afterwards.
	var effective_layout_budget_bytes := mini(
		_workspace_budget_bytes,
		available_layout_bytes
	)
	var layout: Dictionary = Capacity.compute_workspace_layout(
		scratch_point_count,
		texture_size,
		effective_layout_budget_bytes,
		_configured_overlap_pairs_per_view,
		reference_count if is_page_tile_compositor_enabled() else 0
	)
	if not bool(layout.get("valid", false)):
		var failed := layout.duplicate(true)
		failed["requested_layout_budget_bytes"] = (
			_workspace_budget_bytes
		)
		failed["effective_layout_budget_bytes"] = (
			effective_layout_budget_bytes
		)
		failed["accounted_workspace_overhead_bytes"] = (
			accounted_overhead_bytes
		)
		failed["available_layout_bytes"] = available_layout_bytes
		failed["approved_sort_workspace_bytes_per_view"] = (
			_configured_sort_workspace_bytes_per_view
		)
		return failed
	var layout_bytes := int(layout.get("total_bytes", 0))
	# The capacity search may stop below its input ceiling because the
	# approved pair cap is reached. Admit the second target from that real
	# post-layout headroom, so it never shrinks the already selected layout.
	if (
		render_target_count == 1
		and
		layout_bytes
		+ accounted_overhead_bytes
		+ render_target_bytes
		<= _configured_sort_workspace_bytes_per_view
	):
		speculative_render_target_enabled = true
		render_target_count = 2
		accounted_render_target_bytes += render_target_bytes
		accounted_overhead_bytes += render_target_bytes
	# A third pair turns the one-frame asynchronous readback gap into a
	# pipeline: one complete visible target plus two independently owned
	# in-flight targets. It is admitted only from remaining real headroom.
	if (
		render_target_count < MAX_RENDER_TARGET_COUNT
		and layout_bytes
			+ accounted_overhead_bytes
			+ render_target_bytes
			<= _configured_sort_workspace_bytes_per_view
	):
		render_target_count += 1
		accounted_render_target_bytes += render_target_bytes
		accounted_overhead_bytes += render_target_bytes
	var accounted_bytes := layout_bytes + accounted_overhead_bytes
	# This is the quantity the frozen contract bounds: the workspace a single
	# view actually accounts for, not the ceiling handed to the capacity
	# search.
	if accounted_bytes > _configured_sort_workspace_bytes_per_view:
		return {
			"valid": false,
			"error_id": "GDGS_VIEW_WORKSPACE_EXCEEDS_APPROVED_LIMIT",
			"reason": "Per-view workspace exceeds the approved ceiling",
			"accounted_workspace_bytes": accounted_bytes,
			"approved_sort_workspace_bytes_per_view":
				_configured_sort_workspace_bytes_per_view
		}
	return {
		"valid": true,
		"schema": "gdgs-view-workspace-accounting-v1",
		"layout": layout,
		"scratch_point_capacity": scratch_point_count,
		"requested_layout_budget_bytes": _workspace_budget_bytes,
		"effective_layout_budget_bytes": effective_layout_budget_bytes,
		"available_layout_bytes": available_layout_bytes,
		"layout_bytes": layout_bytes,
		"culled_splat_bytes": culled_splat_bytes,
		"instance_transform_bytes": instance_transform_bytes,
		"projection_uniform_bytes": PROJECTION_UNIFORM_BYTES,
		"prefix_constants_bytes": PREFIX_CONSTANTS_BYTES,
		"tile_splat_position_bytes": TILE_SPLAT_POSITION_BYTES,
		"render_target_bytes": accounted_render_target_bytes,
		"render_target_bytes_each": render_target_bytes,
		"render_target_count": render_target_count,
		"minimum_render_target_count": (
			2 if requires_speculative_target else 1
		),
		"speculative_render_target_enabled":
			speculative_render_target_enabled,
		"render_target_format": "rgba16f+r32f",
		"storage_buffer_range_bytes":
			Capacity.PORTABLE_STORAGE_BUFFER_RANGE_BYTES,
		"accounted_workspace_overhead_bytes":
			accounted_overhead_bytes,
		"accounted_workspace_bytes": accounted_bytes
	}

func _view_scratch_point_capacity(
	references: Array,
	logical_point_count: int,
	texture_size: Vector2i
) -> int:
	if (
		references.is_empty()
		or logical_point_count <= 0
		or texture_size.x <= 0
		or texture_size.y <= 0
	):
		return 0
	var portable_capacity := mini(
		int(
			Capacity.PORTABLE_STORAGE_BUFFER_RANGE_BYTES
				/ CULLED_SPLAT_BYTES
		),
		int(
			Capacity.PORTABLE_STORAGE_BUFFER_RANGE_BYTES
				/ Capacity.PROJECTION_RANGE_BYTES_PER_SPLAT
		)
	)
	if portable_capacity <= 0:
		return 0
	var upper := mini(logical_point_count, portable_capacity)
	if is_page_tile_compositor_enabled():
		if (
			references.size()
				> Capacity.PAGE_COMPOSITOR_MAXIMUM_STREAMS
			or logical_point_count > upper
			or not _scratch_capacity_fits_workspace(
				logical_point_count,
				references.size(),
				texture_size
			)
		):
			return 0
		return logical_point_count
	var largest_page_points := 0
	for reference_value: Variant in references:
		if not reference_value is Dictionary:
			return 0
		var point_count := int(
			Dictionary(reference_value).get("point_count", 0)
		)
		# A physical page is the indivisible renderer-residency unit. If one
		# page alone cannot fit the portable scratch range, fail closed instead
		# of silently truncating it.
		if point_count <= 0 or point_count > upper:
			return 0
		largest_page_points = maxi(
			largest_page_points,
			point_count
		)
	if largest_page_points <= 0:
		return 0
	if not _scratch_capacity_fits_workspace(
		largest_page_points,
		references.size(),
		texture_size
	):
		return 0
	var low := largest_page_points
	var high := upper
	while low < high:
		var candidate := low + int((high - low + 1) / 2)
		if _scratch_capacity_fits_workspace(
			candidate,
			references.size(),
			texture_size
		):
			low = candidate
		else:
			high = candidate - 1
	return low

func _view_scratch_failure_detail(
	references: Array,
	logical_point_count: int,
	texture_size: Vector2i
) -> Dictionary:
	var detail := {
		"error_id": "GDGS_PAGED_VIEW_SCRATCH_INVALID",
		"logical_point_count": logical_point_count,
		"active_reference_count": references.size()
	}
	var largest_page_points := 0
	for reference_value: Variant in references:
		if not reference_value is Dictionary:
			return detail
		var point_count := int(
			Dictionary(reference_value).get("point_count", 0)
		)
		if point_count <= 0:
			return detail
		largest_page_points = maxi(largest_page_points, point_count)
	if largest_page_points <= 0:
		return detail
	var minimum_page_accounting := _compute_view_workspace_accounting(
		largest_page_points,
		references.size(),
		texture_size
	)
	if not bool(minimum_page_accounting.get("valid", false)):
		detail.merge(minimum_page_accounting, true)
	detail["largest_indivisible_page_points"] = largest_page_points
	return detail

func _scratch_capacity_fits_workspace(
	scratch_point_count: int,
	reference_count: int,
	texture_size: Vector2i
) -> bool:
	var accounting := _compute_view_workspace_accounting(
		scratch_point_count,
		reference_count,
		texture_size
	)
	if not bool(accounting.get("valid", false)):
		return false
	var layout: Dictionary = accounting.get("layout", {})
	# A capacity that cannot retain at least one pair per scratch splat is a
	# formally allocated but unusable batch. Exact multi-bin overlap remains
	# GPU-admitted; this is only the model-independent minimum useful bound.
	return (
		bool(layout.get("valid", false))
		and int(layout.get("pair_capacity", 0))
			>= scratch_point_count
	)

func _build_transform_bytes(
	references: Array[Dictionary]
) -> PackedByteArray:
	var transforms := PackedFloat32Array()
	for reference: Dictionary in references:
		var transform: Transform3D = reference.get(
			"model_transform",
			Transform3D.IDENTITY
		)
		transforms.append_array(PackedFloat32Array([
			transform.basis.x[0],
			transform.basis.x[1],
			transform.basis.x[2],
			1.0,
			transform.basis.y[0],
			transform.basis.y[1],
			transform.basis.y[2],
			0.0,
			transform.basis.z[0],
			transform.basis.z[1],
			transform.basis.z[2],
			0.0,
			transform.origin.x,
			transform.origin.y,
			transform.origin.z,
			1.0
		]))
	return transforms.to_byte_array()

func _find_page_by_upload_id(upload_id: String):
	for page: PageState in _all_page_planes():
		if page.upload_id == upload_id:
			return page
	return null

func _find_page_by_identity(identity: String):
	for page: PageState in _all_page_planes():
		if page.content_identity == identity:
			return page
	return null

func _all_page_planes() -> Array[PageState]:
	var result: Array[PageState] = []
	for page_value: Variant in _pages.values():
		var page: PageState = page_value
		result.push_back(page)
		if page.enhancement != null:
			result.push_back(page.enhancement)
	return result

func _uploading_base_page_count() -> int:
	var count := 0
	for page_value: Variant in _pages.values():
		var page: PageState = page_value
		if page.state == PAGE_UPLOADING:
			count += 1
	return count

func _candidate_bases_pending(candidates: Array) -> bool:
	for candidate_value: Variant in candidates:
		if not candidate_value is Dictionary:
			continue
		var candidate: Dictionary = candidate_value
		var page: PageState = _pages.get(
			int(candidate.get("page_id", 0)),
			null
		)
		if (
			page == null
			or page.content_hash
				!= String(candidate.get("content_hash", ""))
			or page.state != PAGE_READY
		):
			return true
	return false

func _candidate_enhancements_pending(candidates: Array) -> bool:
	for candidate_value: Variant in candidates:
		if not candidate_value is Dictionary:
			continue
		var candidate: Dictionary = candidate_value
		var enhancement_value: Variant = candidate.get("enhancement", {})
		if not enhancement_value is Dictionary:
			continue
		var enhancement: Dictionary = enhancement_value
		if enhancement.is_empty():
			continue
		var page: PageState = _pages.get(
			int(candidate.get("page_id", 0)),
			null
		)
		if (
			page == null
			or page.enhancement == null
			or page.enhancement.state != PAGE_READY
		):
			return true
	return false

func _candidate_is_retiring(candidate: Dictionary) -> bool:
	var identity := String(candidate.get("content_identity", ""))
	var content_hash := String(candidate.get("content_hash", ""))
	for retirement_value: Variant in _retiring_pages.values():
		var retirement: Dictionary = retirement_value
		if (
			String(retirement.get("content_identity", "")) == identity
			and (
				content_hash.is_empty()
				or String(retirement.get("content_hash", content_hash))
					== content_hash
			)
		):
			return true
	return false

func _rollback_unsubmitted_pages(
	pages: Array[PageState]
) -> void:
	for index in range(pages.size() - 1, -1, -1):
		var page: PageState = pages[index]
		if page == null or not _pages.has(page.page_id):
			continue
		var abandoned: Dictionary = _native_runtime.call(
			&"abandon_unsubmitted_page",
			page.content_identity,
			page.generation
		)
		if bool(abandoned.get("accepted", false)):
			_pages.erase(page.page_id)
		else:
			_record_error(
				String(
					abandoned.get(
						"status",
						"GDGS_GROUP_ROLLBACK_FAILED"
					)
				),
				"abandon_unsubmitted_page",
				abandoned
			)

func _state_matches(
	state: ViewState,
	view_generation: int,
	selection_signature: String,
	texture_size: Vector2i,
	logical_point_count: int,
	allow_view_generation_drift: bool = false
) -> bool:
	return (
		state != null
		and state.context != null
		and (
			allow_view_generation_drift
			or state.view_generation == view_generation
		)
		and state.selection_signature == selection_signature
		and state.texture_size == texture_size
		and state.logical_point_count == logical_point_count
	)

func _fail_view(
	state: ViewState,
	error_id: String,
	detail: Dictionary
) -> Error:
	state.last_error = {
		"schema": "gdgs-paged-view-error-v1",
		"error_id": error_id,
		"detail": detail.duplicate(true)
	}
	_last_error = state.last_error.duplicate(true)
	cleanup_view_state(state)
	return ERR_CANT_CREATE

func _record_error(
	error_id: String,
	operation: String,
	detail: Dictionary
) -> Error:
	_last_error = {
		"schema": "gdgs-paged-renderer-error-v1",
		"error_id": error_id,
		"operation": operation,
		"detail": detail.duplicate(true),
		"captured_usec": Time.get_ticks_usec()
	}
	return ERR_CANT_CREATE

func _invalid(error_id: String) -> Dictionary:
	return {
		"valid": false,
		"error_id": error_id
	}
