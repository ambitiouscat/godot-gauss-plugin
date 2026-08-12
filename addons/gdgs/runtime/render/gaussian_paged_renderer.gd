@tool
extends RefCounted
class_name GaussianPagedRenderer

const RenderingDeviceContext := preload("res://addons/gdgs/runtime/render/gaussian_rendering_device_context.gd")
const Capacity := preload("res://addons/gdgs/runtime/render/gaussian_paged_projection_capacity.gd")
const PagedCacheScript := preload("res://addons/gdgs/runtime/render/gaussian_paged_gpu_state_cache.gd")
const GROUP_PHASE_COUNT := 0
const GROUP_PHASE_FULL := 1
const GROUP_PHASE_SPECULATIVE := 2

func render_for_compositor(
	state_cache: RefCounted,
	world_registry: RefCounted,
	texture_size: Vector2i,
	camera_transform: Transform3D,
	camera_projection: Projection,
	camera_world_position: Vector3,
	view_identity: String,
	view_generation: int,
	depth_capture_alpha: float = 0.5
) -> Dictionary:
	var candidates: Array = (
		world_registry.call(&"get_resident_page_candidates")
	)
	if candidates.is_empty():
		# Retirements are asynchronous native completions. Keep polling even
		# after the last world reference disappears; otherwise this early
		# return strands the final batch in both the native notification queue
		# and the GDScript retirement ledger forever.
		state_cache.call(&"poll_native_runtime")
		state_cache.call(&"commit_empty_view", view_identity)
		state_cache.call(&"commit_resident_pages", candidates)
		state_cache.call(&"poll_native_runtime")
		var world_error: Dictionary = world_registry.call(
			&"get_last_error"
		)
		return (
			{"error": world_error}
			if not world_error.is_empty()
			else {}
		)
	var page_ready_frontier := bool(
		state_cache.call(&"is_page_ready_frontier_enabled")
	)
	if page_ready_frontier:
		# Native owns the Cesium-selected render frontier and flips a reference
		# visible only after its base upload is complete. Advance the bounded
		# physical candidate queue before asking for visible references so an
		# initial page cannot deadlock waiting for a render selection that, by
		# contract, is published only after this upload finishes.
		var background_error: Error = state_cache.call(
			&"advance_resident_pages",
			candidates
		)
		if background_error != OK and background_error != ERR_BUSY:
			# A failed unrelated page is page-local under v3. Keep serving any
			# already displayed frontier instead of poisoning the view-global
			# publication state; native records the failed page identity.
			state_cache.call(&"poll_native_runtime")
	var active_list: Dictionary = world_registry.call(
		&"build_active_reference_list",
		view_identity,
		view_generation
	)
	if (
		not bool(active_list.get("accepted", false))
		or int(active_list.get("logical_splat_count", 0)) <= 0
	):
		# A failed replacement can leave the committed fallback pages in the
		# registry after Cesium has removed every active reference. Native
		# retirement completions must still be drained on this retained-render
		# path; otherwise the final failed candidate remains in the GDScript
		# retirement ledger forever.
		state_cache.call(&"poll_native_runtime")
		return _render_committed_or_retain(
			state_cache,
			view_identity,
			texture_size,
			camera_transform,
			camera_projection,
			camera_world_position,
			depth_capture_alpha,
			active_list
		)
	if page_ready_frontier:
		var frontier_promotion := _promote_ready_initial_frontier(
			state_cache,
			active_list,
			candidates,
			texture_size
		)
		if (
			not frontier_promotion.is_empty()
			and not bool(frontier_promotion.get("accepted", false))
		):
			return _render_committed_or_retain(
				state_cache,
				view_identity,
				texture_size,
				camera_transform,
				camera_projection,
				camera_world_position,
				depth_capture_alpha,
				frontier_promotion
			)
	var selected := _selected_candidate_set(
		active_list,
		candidates
	)
	if not bool(selected.get("accepted", false)):
		return _render_committed_or_retain(
			state_cache,
			view_identity,
			texture_size,
			camera_transform,
			camera_projection,
			camera_world_position,
			depth_capture_alpha,
			selected
		)
	var selected_candidates: Array = selected.get("candidates", [])
	var preparation: Dictionary = state_cache.call(
		&"prepare_selected_set_transition",
		active_list,
		candidates,
		texture_size
	)
	if not bool(preparation.get("accepted", false)):
		if bool(
			state_cache.call(
				&"is_budget_admission_failure",
				preparation
			)
		) and not bool(preparation.get("stable_failure", false)):
			state_cache.call(
				&"fail_selected_set_attempt",
				active_list,
				texture_size,
				"transition_admission_failed",
				preparation
			)
		return _render_committed_or_retain(
			state_cache,
			view_identity,
			texture_size,
			camera_transform,
			camera_projection,
			camera_world_position,
			depth_capture_alpha,
			preparation
		)
	selected_candidates = preparation.get(
		"candidates",
		[]
	)
	# Reserve the complete selected-set transition before admitting any of its
	# physical pages. While a first set or a replacement is pending, spend
	# upload slices only on that selected set; unrelated Cesium-prefetch
	# candidates can resume after a complete committed set is stable.
	var residency_order: Array = selected_candidates
	if (
		state_cache.call(
			&"get_committed_view_state",
			view_identity
		) != null
		and String(
			preparation.get("transition_stage", "")
		) == "none"
	):
		residency_order = _prioritize_candidates(
			candidates,
			selected.get("page_ids", {})
		)
	var advance_error: Error = state_cache.call(
		&"advance_resident_pages",
		residency_order
	)
	if advance_error != OK and advance_error != ERR_BUSY:
		var advance_failure: Dictionary = state_cache.call(
			&"get_last_error"
		)
		var advance_transition: Dictionary = state_cache.call(
			&"get_transition_snapshot"
		)
		if bool(advance_transition.get("active", false)):
			state_cache.call(
				&"fail_selected_set_transition",
				"page_preparation_failed",
				advance_failure
			)
		else:
			state_cache.call(
				&"fail_selected_set_attempt",
				active_list,
				texture_size,
				"page_preparation_failed",
				advance_failure
			)
		return _render_committed_or_retain(
			state_cache,
			view_identity,
			texture_size,
			camera_transform,
			camera_projection,
			camera_world_position,
			depth_capture_alpha,
			{
				"accepted": false,
				"error_id": "GDGS_PAGE_PREPARATION_FAILED",
				"detail": advance_failure
			}
		)
	if not bool(
		state_cache.call(
			&"resident_pages_ready",
			selected_candidates
		)
	):
		return _render_committed_or_retain(
			state_cache,
			view_identity,
			texture_size,
			camera_transform,
			camera_projection,
			camera_world_position,
			depth_capture_alpha,
			{
				"accepted": false,
				"error_id": "GDGS_SELECTED_PAGES_PREPARING",
				"selected_page_count": selected_candidates.size()
			}
		)
	var residency_error: Error = state_cache.call(
		&"ensure_resident_pages",
		selected_candidates
	)
	if residency_error != OK:
		if residency_error != ERR_BUSY:
			var residency_failure: Dictionary = state_cache.call(
				&"get_last_error"
			)
			var transition_snapshot: Dictionary = state_cache.call(
				&"get_transition_snapshot"
			)
			if bool(transition_snapshot.get("active", false)):
				state_cache.call(
					&"fail_selected_set_transition",
					"page_residency_failed",
					residency_failure
				)
			else:
				state_cache.call(
					&"fail_selected_set_attempt",
					active_list,
					texture_size,
					"page_residency_failed",
					residency_failure
				)
		return _render_committed_or_retain(
			state_cache,
			view_identity,
			texture_size,
			camera_transform,
			camera_projection,
			camera_world_position,
			depth_capture_alpha,
			state_cache.call(&"get_last_error")
		)
	# Settled enhancement is best-effort quality work. It is intentionally
	# advanced after every selected base page is ready, and its pending or
	# failed state never prevents the base frontier from being rendered.
	state_cache.call(
		&"advance_selected_enhancement_planes",
		view_identity,
		selected_candidates
	)
	var state = state_cache.call(
		&"get_or_create_view_state",
		active_list,
		texture_size
	)
	if state == null or state.context == null:
		var allocation_failure: Dictionary = state_cache.call(
			&"get_last_error"
		)
		var supersede_readback_pending := (
			String(allocation_failure.get("error_id", ""))
				== "GDGS_GROUP_ADMISSION_SUPERSEDE_PENDING"
		)
		state_cache.call(
			&"cancel_selected_set_transition",
			(
				"candidate_superseded_readback_pending"
				if supersede_readback_pending
				else "candidate_view_allocation_failed"
			)
		)
		return _render_committed_or_retain(
			state_cache,
			view_identity,
			texture_size,
			camera_transform,
			camera_projection,
			camera_world_position,
			depth_capture_alpha,
			(
				{
					"accepted": false,
					"pending": true,
					"error_id":
						"GDGS_GROUP_ADMISSION_SUPERSEDE_PENDING",
					"detail": allocation_failure
				}
				if supersede_readback_pending
				else allocation_failure
			)
		)
	if (
		state_cache.call(
			&"commit_selected_set_transition_pre_switch",
			state
		) != OK
	):
		return _reject_candidate_and_retain(
			state_cache,
			state,
			texture_size,
			camera_transform,
			camera_projection,
			camera_world_position,
			depth_capture_alpha,
			{
				"accepted": false,
				"error_id": "GDGS_TRANSITION_PRE_SWITCH_FAILED",
				"detail": state_cache.call(&"get_last_error")
			}
		)
	var render_input := _build_render_input(
		state_cache,
		active_list,
		state,
		camera_transform,
		camera_projection,
		camera_world_position,
		depth_capture_alpha
	)
	if (
		(render_input.get("camera_matrices", PackedByteArray())
			as PackedByteArray).is_empty()
	):
		return _reject_candidate_and_retain(
			state_cache,
			state,
			texture_size,
			camera_transform,
			camera_projection,
			camera_world_position,
			depth_capture_alpha,
			{
				"accepted": false,
				"error_id": "GDGS_CAMERA_STATE_INVALID"
			}
		)
	if not bool(
		state_cache.call(&"is_committed_view_state", state)
	):
		return _advance_uncommitted_candidate(
			state_cache,
			state,
			candidates,
			render_input
		)
	var committed_result := _consume_committed_admission_result(
		state_cache,
		state
	)
	if (
		not committed_result.is_empty()
		and not bool(committed_result.get("accepted", false))
	):
		return _reject_candidate_and_retain(
			state_cache,
			state,
			texture_size,
			camera_transform,
			camera_projection,
			camera_world_position,
			depth_capture_alpha,
			committed_result
		)
	if bool(
		state_cache.call(
			&"is_group_submission_blocked",
			state
		)
	):
		return _reuse_committed_submission(
			state_cache,
			state,
			{
				"accepted": false,
				"pending": true,
				"error_id": "GDGS_COMMITTED_DIAGNOSTICS_PENDING"
			}
		)
	if _complete_camera_matches(state, render_input):
		state_cache.call(&"commit_resident_pages", candidates)
		return _state_result(
			state,
			_cached_committed_admission(
				state,
				committed_result
			),
			false
		)
	if not state.page_tile_compositor_enabled:
		_apply_render_input(state, render_input)
	var complete_admission := _render_reference_batches(
		state_cache,
		state,
		render_input
	)
	state_cache.call(
		&"record_admission_snapshot",
		state,
		complete_admission
	)
	if not bool(complete_admission.get("accepted", false)):
		if bool(complete_admission.get("pending", false)):
			return _render_committed_or_retain(
				state_cache,
				view_identity,
				texture_size,
				camera_transform,
				camera_projection,
				camera_world_position,
				depth_capture_alpha,
				complete_admission
			)
		return _reject_candidate_and_retain(
			state_cache,
			state,
			texture_size,
			camera_transform,
			camera_projection,
			camera_world_position,
			depth_capture_alpha,
			complete_admission
		)
	state_cache.call(&"commit_resident_pages", candidates)
	return _state_result(state, complete_admission, false)

func _promote_ready_initial_frontier(
	state_cache: RefCounted,
	active_list: Dictionary,
	candidates: Array,
	texture_size: Vector2i
) -> Dictionary:
	# A first-content candidate can finish after Cesium has already expanded
	# the ready frontier. Publish the completed subset at this frame boundary,
	# then let the normal path build the larger frontier over that fallback.
	# Never publish a candidate whose references left the current frontier.
	var view_identity := String(active_list.get("view_identity", ""))
	if (
		view_identity.is_empty()
		or state_cache.call(
			&"get_committed_view_state",
			view_identity
		) != null
	):
		return {}
	var candidate = state_cache.call(
		&"get_candidate_view_state",
		view_identity
	)
	if (
		candidate == null
		or candidate.context == null
		or not candidate.page_tile_compositor_enabled
		or candidate.texture_size != texture_size
		or bool(
			state_cache.call(
				&"is_group_admission_pending",
				candidate
			)
		)
	):
		return {}
	var admission: Dictionary = state_cache.call(
		&"get_group_admission_result",
		candidate
	)
	if admission.is_empty() or not bool(
		admission.get("accepted", false)
	):
		return {}
	if not bool(state_cache.call(
		&"candidate_is_stable_subset_of_active_frontier",
		candidate,
		active_list,
		texture_size
	)):
		return {}
	var candidate_references: Array = candidate.active_references
	var current_references: Array = active_list.get(
		"active_references",
		[]
	)
	_mark_complete_camera_from_candidate(candidate)
	# The admission result has already published this candidate's pixels. Do
	# not carry its terminal `readback` cursor into the committed refresh path:
	# a committed v3 view must start the next camera submission from `idle`.
	_reset_candidate_build(candidate, false)
	var commit_error: Error = state_cache.call(
		&"commit_view_state",
		candidate
	)
	if commit_error != OK:
		return {
			"accepted": false,
			"error_id": "GDGS_INITIAL_FRONTIER_COMMIT_FAILED",
			"detail": state_cache.call(&"get_last_error")
		}
	state_cache.call(
		&"record_admission_snapshot",
		candidate,
		admission
	)
	state_cache.call(
		&"clear_group_admission_result",
		candidate
	)
	var residency_error: Error = state_cache.call(
		&"commit_resident_pages",
		candidates
	)
	if residency_error != OK:
		return {
			"accepted": false,
			"error_id": "GDGS_INITIAL_FRONTIER_RESIDENCY_FAILED",
			"detail": state_cache.call(&"get_last_error")
		}
	return {
		"accepted": true,
		"promoted": true,
		"view_identity": view_identity,
		"displayed_reference_count": candidate_references.size(),
		"current_frontier_reference_count": current_references.size()
	}

func _advance_uncommitted_candidate(
	state_cache: RefCounted,
	state,
	candidates: Array,
	render_input: Dictionary
) -> Dictionary:
	var hole_tolerant_progress := bool(
		state_cache.call(
			&"is_hole_tolerant_candidate_progress_enabled"
		)
	)
	var latest: Dictionary = state_cache.call(
		&"get_group_admission_result",
		state
	)
	if not latest.is_empty():
		var stale_result: bool = (
			state.candidate_build_restart_required
			or not _candidate_build_matches_input(
				state,
				render_input,
				hole_tolerant_progress,
				state.page_tile_compositor_enabled
			)
		)
		if stale_result:
			state_cache.call(
				&"clear_group_admission_result",
				state
			)
			_reset_candidate_build(state, true)
		else:
			var committed = state_cache.call(
				&"get_committed_view_state",
				state.view_identity
			)
			var fallback_result := (
				_consume_committed_admission_result(
					state_cache,
					committed
				)
			)
			var candidate_can_replace_fallback := (
				_hole_tolerant_candidate_can_replace_fallback(
					latest,
					hole_tolerant_progress
				)
			)
			if (
				not fallback_result.is_empty()
				and not bool(
					fallback_result.get("accepted", false)
				)
				and not candidate_can_replace_fallback
			):
				return _reuse_committed_submission(
					state_cache,
					committed,
					fallback_result
				)
			if (
				bool(latest.get("accepted", false))
				and committed != null
				and bool(
					state_cache.call(
						&"is_group_submission_blocked",
						committed
					)
				)
				and not candidate_can_replace_fallback
			):
				return _reuse_committed_submission(
					state_cache,
					committed,
					{
						"accepted": false,
						"pending": true,
						"error_id":
							"GDGS_FALLBACK_DIAGNOSTICS_PENDING",
						"candidate_admission_ready": true
					}
				)
			state_cache.call(
				&"record_admission_snapshot",
				state,
				latest
			)
			state_cache.call(
				&"clear_group_admission_result",
				state
			)
			if not bool(latest.get("accepted", false)):
				if _is_candidate_pair_capacity_rejection(
					state,
					latest,
					hole_tolerant_progress
				):
					var retry_key := (
						_candidate_pair_capacity_retry_key(
							state,
							latest
						)
					)
					var view_identity: String = state.view_identity
					var hold_error: Error = state_cache.call(
						&"defer_candidate_pair_capacity_retry",
						state,
						latest,
						retry_key
					)
					if hold_error == OK:
						return _render_committed_or_retain(
							state_cache,
							view_identity,
							state.texture_size,
							render_input["camera_transform"],
							render_input["camera_projection"],
							render_input[
								"camera_world_position"
							],
							float(render_input[
								"depth_capture_alpha"
							]),
							latest
						)
				return _reject_candidate_and_retain(
					state_cache,
					state,
					state.texture_size,
					render_input["camera_transform"],
					render_input["camera_projection"],
					render_input["camera_world_position"],
					float(render_input["depth_capture_alpha"]),
					latest
				)
			_mark_complete_camera_from_candidate(state)
			# The completed candidate becomes the committed reusable workspace.
			# Clear its terminal build cursor so the next camera generation can
			# acquire a speculative target and begin a fresh submission.
			_reset_candidate_build(state, false)
			if state_cache.call(&"commit_view_state", state) != OK:
				return _reject_candidate_and_retain(
					state_cache,
					state,
					state.texture_size,
					render_input["camera_transform"],
					render_input["camera_projection"],
					render_input["camera_world_position"],
					float(render_input["depth_capture_alpha"]),
					{
						"accepted": false,
						"error_id": "GDGS_VIEW_COMMIT_FAILED"
					}
				)
			state_cache.call(&"commit_resident_pages", candidates)
			return _state_result(state, latest, false)

	if bool(
		state_cache.call(
			&"is_group_submission_blocked",
			state
		)
	):
		if not _candidate_build_matches_input(
			state,
			render_input,
			hole_tolerant_progress,
			state.page_tile_compositor_enabled
		):
			state.candidate_build_restart_required = true
		return _serve_candidate_fallback(
			state_cache,
			state,
			render_input,
			{
				"accepted": false,
				"pending": true,
				"error_id": (
					"GDGS_GROUP_ADMISSION_STALE_PENDING"
					if state.candidate_build_restart_required
					else "GDGS_GROUP_ADMISSION_PENDING"
				)
			}
		)

	if (
		state.candidate_build_phase != "idle"
		and not _candidate_build_matches_input(
			state,
			render_input,
			hole_tolerant_progress,
			state.page_tile_compositor_enabled
		)
	):
		_reset_candidate_build(state, true)

	var committed = state_cache.call(
		&"get_committed_view_state",
		state.view_identity
	)
	if committed != null:
		var fallback_result := _consume_committed_admission_result(
			state_cache,
			committed
		)
		if (
			not fallback_result.is_empty()
			and not bool(fallback_result.get("accepted", false))
		):
			return _reuse_committed_submission(
				state_cache,
				committed,
				fallback_result
			)
		var fallback_blocked := bool(
			state_cache.call(
				&"is_group_submission_blocked",
				committed
			)
		)
		if fallback_blocked and not hole_tolerant_progress:
			return _reuse_committed_submission(
				state_cache,
				committed,
				{
					"accepted": false,
					"pending": true,
					"error_id":
						"GDGS_FALLBACK_DIAGNOSTICS_PENDING"
				}
			)
		var fallback_matches_camera := _complete_camera_matches(
			committed,
			render_input
		)
		var candidate_has_priority := (
			hole_tolerant_progress
			and _hole_tolerant_candidate_has_priority(
				state,
				committed,
				render_input,
				fallback_blocked
			)
		)
		if not fallback_matches_camera and not candidate_has_priority:
			if hole_tolerant_progress:
				state.candidate_fallback_refresh_submitted = true
				state.candidate_fallback_refresh_view_generation = int(
					render_input["view_generation"]
				)
			return _render_committed_or_retain(
				state_cache,
				state.view_identity,
				state.texture_size,
				render_input["camera_transform"],
				render_input["camera_projection"],
				render_input["camera_world_position"],
				float(render_input["depth_capture_alpha"]),
				{
					"accepted": false,
					"pending": true,
					"error_id":
						"GDGS_CANDIDATE_WAITING_FOR_FALLBACK_REFRESH"
				}
			)

	var progress := _render_reference_batches(
		state_cache,
		state,
		render_input
	)
	state_cache.call(
		&"record_admission_snapshot",
		state,
		progress
	)
	if (
		not bool(progress.get("accepted", false))
		and not bool(progress.get("pending", false))
	):
		return _reject_candidate_and_retain(
			state_cache,
			state,
			state.texture_size,
			render_input["camera_transform"],
			render_input["camera_projection"],
			render_input["camera_world_position"],
			float(render_input["depth_capture_alpha"]),
			progress
		)
	if committed != null:
		return _reuse_committed_submission(
			state_cache,
			committed,
			progress
		)
	# First content has no drawable fallback. Its invisible candidate still
	# advances one bounded phase unit per compositor call.
	return {}

func _build_render_input(
	state_cache: RefCounted,
	active_list: Dictionary,
	state,
	camera_transform: Transform3D,
	camera_projection: Projection,
	camera_world_position: Vector3,
	depth_capture_alpha: float
) -> Dictionary:
	var camera_view := Projection(camera_transform.affine_inverse())
	var frontier_token: Dictionary = {}
	if (
		state_cache != null
		and bool(state_cache.call(&"is_page_ready_frontier_enabled"))
	):
		frontier_token = state_cache.call(&"get_frontier_render_token")
	var frontier_payload_epoch := int(
		frontier_token.get("payload_epoch", 0)
	)
	var frontier_selection_generation := int(
		frontier_token.get(
			"payload_selection_generation",
			state.selection_generation
		)
	)
	return {
		"camera_transform": camera_transform,
		"camera_projection": camera_projection,
		"camera_view": camera_view,
		"camera_matrices":
			RenderingDeviceContext.create_push_constant(
				_projection_to_column_major_floats(camera_view)
				+ _projection_to_column_major_floats(
					camera_projection
				)
			),
		"camera_world_position": camera_world_position,
		"depth_capture_alpha": clampf(
			depth_capture_alpha,
			0.0,
			1.0
		),
		"view_generation": int(
			active_list.get("view_generation", state.view_generation)
		),
		"registry_revision": int(
			active_list.get(
				"registry_revision",
				state.registry_revision
			)
		),
		"selection_generation": state.selection_generation,
		"selection_signature": state.selection_signature,
		"frontier_payload_epoch": frontier_payload_epoch,
		"frontier_selection_generation": (
			frontier_selection_generation
			if frontier_payload_epoch > 0
			else state.selection_generation
		)
	}

func _apply_render_input(state, render_input: Dictionary) -> void:
	state.camera_view = render_input["camera_view"]
	state.camera_projection = render_input["camera_projection"]
	state.camera_matrices = (
		render_input["camera_matrices"] as PackedByteArray
	).duplicate()
	state.camera_world_position = (
		render_input["camera_world_position"]
	)
	state.depth_capture_alpha = float(
		render_input["depth_capture_alpha"]
	)

func _candidate_build_matches_input(
	state,
	render_input: Dictionary,
	allow_camera_drift: bool = false,
	allow_generation_drift: bool = false
) -> bool:
	return (
		state.candidate_build_phase != "idle"
		and (
			allow_camera_drift
			or (
				state.candidate_build_camera_view
					== render_input["camera_view"]
				and state.candidate_build_camera_projection
					== render_input["camera_projection"]
				and state.candidate_build_camera_world_position
					== render_input["camera_world_position"]
				and state.candidate_build_depth_capture_alpha
					== float(render_input["depth_capture_alpha"])
			)
		)
		and (
			allow_generation_drift
			or state.candidate_build_view_generation
				== int(render_input["view_generation"])
		)
		and (
			allow_camera_drift
			or (
				state.candidate_build_registry_revision
					== int(render_input["registry_revision"])
				and state.candidate_build_selection_generation
					== int(render_input["selection_generation"])
			)
		)
		and state.candidate_build_selection_signature
			== String(render_input["selection_signature"])
		and state.candidate_build_frontier_payload_epoch
			== int(render_input.get("frontier_payload_epoch", 0))
	)

func _is_candidate_pair_capacity_rejection(
	state,
	rejection: Dictionary,
	hole_tolerant_progress: bool
) -> bool:
	return (
		state != null
		and state.page_tile_compositor_enabled
		and hole_tolerant_progress
		and String(rejection.get("error_id", ""))
			== "GDGS_PAIR_CAPACITY_EXCEEDED"
	)

func _candidate_pair_capacity_retry_key(
	state,
	rejection: Dictionary
) -> Dictionary:
	if state == null:
		return {}
	var pair_capacity := int(rejection.get(
		"pair_capacity",
		state.workspace_layout.get("pair_capacity", 0)
	))
	if (
		state.selection_signature.is_empty()
		or state.texture_size.x <= 0
		or state.texture_size.y <= 0
		or pair_capacity <= 0
	):
		return {}
	return {
		"schema": "gdgs-pair-capacity-retry-key-v1",
		"selection_signature": state.selection_signature,
		"frontier_payload_epoch": int(rejection.get(
			"submission_frontier_payload_epoch",
			state.candidate_build_frontier_payload_epoch
		)),
		"texture_size": state.texture_size,
		"pair_capacity": pair_capacity
	}

func _hole_tolerant_candidate_has_priority(
	state,
	committed,
	render_input: Dictionary,
	fallback_blocked: bool
) -> bool:
	return (
		(
			state.candidate_fallback_refresh_submitted
			and state.candidate_fallback_refresh_view_generation
				== int(render_input["view_generation"])
		)
		or fallback_blocked
		or _complete_camera_matches(committed, render_input)
	)

func _hole_tolerant_candidate_can_replace_fallback(
	latest: Dictionary,
	hole_tolerant_progress: bool
) -> bool:
	return (
		hole_tolerant_progress
		and bool(latest.get("accepted", false))
	)

func _reset_candidate_build(
	state,
	count_restart: bool
) -> void:
	if count_restart:
		state.candidate_build_restart_count += 1
	state.candidate_build_phase = "idle"
	state.candidate_build_batches.clear()
	state.candidate_build_batch_index = 0
	state.candidate_build_completed_phase_units = 0
	state.candidate_build_group_serial = 0
	state.candidate_build_time_seconds = 0.0
	state.candidate_build_camera_matrices = PackedByteArray()
	state.candidate_build_view_generation = 0
	state.candidate_build_registry_revision = 0
	state.candidate_build_selection_generation = 0
	state.candidate_build_selection_signature = ""
	state.candidate_build_frontier_payload_epoch = 0
	state.candidate_build_frontier_selection_generation = 0
	state.candidate_build_restart_required = false
	state.candidate_fallback_refresh_submitted = false
	state.candidate_fallback_refresh_view_generation = 0
	state.candidate_build_render_target_index = -1

func _mark_complete_camera(
	state,
	render_input: Dictionary
) -> void:
	state.last_complete_camera_valid = true
	state.last_complete_camera_view = render_input["camera_view"]
	state.last_complete_camera_projection = (
		render_input["camera_projection"]
	)
	state.last_complete_camera_world_position = (
		render_input["camera_world_position"]
	)
	state.last_complete_depth_capture_alpha = float(
		render_input["depth_capture_alpha"]
	)
	state.last_complete_frontier_payload_epoch = int(
		render_input.get("frontier_payload_epoch", 0)
	)
	state.last_complete_selection_generation = int(
		render_input.get(
			"frontier_selection_generation",
			state.selection_generation
		)
	)

func _mark_complete_camera_from_candidate(state) -> void:
	state.last_complete_camera_valid = true
	state.last_complete_camera_view = (
		state.candidate_build_camera_view
	)
	state.last_complete_camera_projection = (
		state.candidate_build_camera_projection
	)
	state.last_complete_camera_world_position = (
		state.candidate_build_camera_world_position
	)
	state.last_complete_depth_capture_alpha = (
		state.candidate_build_depth_capture_alpha
	)
	state.last_complete_frontier_payload_epoch = (
		state.candidate_build_frontier_payload_epoch
	)
	state.last_complete_selection_generation = (
		state.candidate_build_frontier_selection_generation
	)

func _mark_complete_camera_from_admission(
	state,
	admission: Dictionary
) -> void:
	if (
		not admission.has("submission_camera_view")
		or not admission.has("submission_camera_projection")
		or not admission.has("submission_camera_world_position")
		or not admission.has("submission_depth_capture_alpha")
	):
		return
	state.last_complete_camera_valid = true
	state.last_complete_camera_view = admission[
		"submission_camera_view"
	]
	state.last_complete_camera_projection = admission[
		"submission_camera_projection"
	]
	state.last_complete_camera_world_position = admission[
		"submission_camera_world_position"
	]
	state.last_complete_depth_capture_alpha = float(
		admission["submission_depth_capture_alpha"]
	)
	state.last_complete_frontier_payload_epoch = int(
		admission.get("submission_frontier_payload_epoch", 0)
	)
	state.last_complete_selection_generation = int(
		admission.get(
			"submission_selection_generation",
			state.selection_generation
		)
	)

func _consume_committed_admission_result(
	state_cache: RefCounted,
	state
) -> Dictionary:
	if state == null:
		return {}
	var result: Dictionary = state_cache.call(
		&"get_group_admission_result",
		state
	)
	if result.is_empty():
		return {}
	state_cache.call(
		&"clear_group_admission_result",
		state
	)
	state_cache.call(
		&"record_admission_snapshot",
		state,
		result
	)
	if bool(result.get("accepted", false)):
		_mark_complete_camera_from_admission(state, result)
	if (
		int(result.get("submission_serial", 0))
			== state.candidate_build_group_serial
	):
		_reset_candidate_build(state, false)
	return result

func _cached_committed_admission(
	state,
	latest: Dictionary = {}
) -> Dictionary:
	var source: Dictionary = (
		latest
		if not latest.is_empty()
		else state.last_admission
	)
	return {
		"schema": "gdgs-paged-committed-cache-v1",
		"accepted": true,
		"cached": true,
		"error_id": "",
		"view_identity": state.view_identity,
		"view_generation": state.view_generation,
		"registry_revision": state.registry_revision,
		"requested_pairs": int(
			source.get("requested_pairs", 0)
		),
		"admitted_pairs": int(
			source.get("admitted_pairs", 0)
		),
		"emitted_pairs": int(
			source.get("emitted_pairs", 0)
		),
		"rejected_pairs": int(
			source.get("rejected_pairs", 0)
		),
		"flags": int(source.get("flags", 0)),
		"retained_previous_submission": false
	}

func _complete_camera_matches(
	state,
	render_input: Dictionary
) -> bool:
	return (
		state != null
		and state.last_complete_camera_valid
		and state.last_complete_camera_view
			== render_input["camera_view"]
		and state.last_complete_camera_projection
			== render_input["camera_projection"]
		and state.last_complete_camera_world_position
			== render_input["camera_world_position"]
		and state.last_complete_depth_capture_alpha
			== float(render_input["depth_capture_alpha"])
		and (
			int(render_input.get("frontier_payload_epoch", 0)) <= 0
			or state.last_complete_frontier_payload_epoch
				== int(render_input["frontier_payload_epoch"])
		)
	)

func _serve_candidate_fallback(
	state_cache: RefCounted,
	candidate,
	render_input: Dictionary,
	reason: Dictionary
) -> Dictionary:
	var committed = state_cache.call(
		&"get_committed_view_state",
		candidate.view_identity
	)
	if committed == null:
		return {}
	if (
		bool(
			state_cache.call(
				&"is_group_submission_blocked",
				committed
			)
		)
		or _complete_camera_matches(committed, render_input)
	):
		return _reuse_committed_submission(
			state_cache,
			committed,
			reason
		)
	return _render_committed_or_retain(
		state_cache,
		candidate.view_identity,
		candidate.texture_size,
		render_input["camera_transform"],
		render_input["camera_projection"],
		render_input["camera_world_position"],
		float(render_input["depth_capture_alpha"]),
		reason
	)

func _reuse_committed_submission(
	state_cache: RefCounted,
	committed,
	reason: Dictionary
) -> Dictionary:
	if (
		committed == null
		or committed.context == null
		or not committed.has_complete_submission
	):
		return {}
	var retained := reason.duplicate(true)
	retained["retained_previous_submission"] = true
	retained["retained_render_refreshed"] = false
	state_cache.call(&"note_retained_submission")
	state_cache.call(
		&"record_admission_snapshot",
		committed,
		retained
	)
	return _state_result(committed, retained, true)

func _selected_candidate_set(
	active_list: Dictionary,
	candidates: Array
) -> Dictionary:
	var candidate_by_page: Dictionary = {}
	for candidate_value: Variant in candidates:
		var candidate: Dictionary = candidate_value
		candidate_by_page[int(candidate.get("page_id", 0))] = candidate
	var selected_page_ids: Dictionary = {}
	for reference_value: Variant in active_list.get(
		"active_references",
		[]
	):
		var reference: Dictionary = reference_value
		var page_id := int(reference.get("page_id", 0))
		if page_id <= 0 or not candidate_by_page.has(page_id):
			return {
				"accepted": false,
				"error_id": "GDGS_ACTIVE_PAGE_MISSING",
				"page_id": page_id
			}
		selected_page_ids[page_id] = true
	var selected_candidates: Array[Dictionary] = []
	for candidate_value: Variant in candidates:
		var candidate: Dictionary = candidate_value
		if selected_page_ids.has(int(candidate.get("page_id", 0))):
			selected_candidates.push_back(candidate)
	return {
		"accepted": not selected_candidates.is_empty(),
		"error_id": (
			""
			if not selected_candidates.is_empty()
			else "GDGS_ACTIVE_PAGE_SET_EMPTY"
		),
		"page_ids": selected_page_ids,
		"candidates": selected_candidates
	}

func _prioritize_candidates(
	candidates: Array,
	selected_page_ids: Dictionary
) -> Array:
	var selected: Array = []
	var prepared_cache: Array = []
	for candidate_value: Variant in candidates:
		var candidate: Dictionary = candidate_value
		if selected_page_ids.has(int(candidate.get("page_id", 0))):
			selected.push_back(candidate)
		else:
			prepared_cache.push_back(candidate)
	selected.append_array(prepared_cache)
	return selected

func _render_reference_batches(
	state_cache: RefCounted,
	state,
	render_input: Dictionary = {}
) -> Dictionary:
	if state == null:
		return {
			"accepted": false,
			"error_id": "GDGS_RENDER_STATE_INVALID"
		}
	if state.page_tile_compositor_enabled:
		return _advance_candidate_reference_batches(
			state_cache,
			state,
			render_input
		)
	if state.committed:
		if state.speculative_render_target_enabled:
			return _render_reference_batches_speculative(
				state_cache,
				state
			)
		return _render_reference_batches_immediate(
			state_cache,
			state
		)
	return _advance_candidate_reference_batches(
		state_cache,
		state,
		render_input
	)

func _advance_candidate_reference_batches(
	state_cache: RefCounted,
	state,
	render_input: Dictionary
) -> Dictionary:
	if render_input.is_empty():
		return {
			"accepted": false,
			"error_id": "GDGS_CANDIDATE_RENDER_INPUT_MISSING"
		}
	if state.candidate_build_phase == "idle":
		var started := _start_candidate_build(
			state_cache,
			state,
			render_input
		)
		if not bool(started.get("accepted", false)):
			return started

	var batches: Array[Dictionary] = (
		state.candidate_build_batches
	)
	var batch_count := batches.size()
	if (
		batch_count <= 0
		or state.candidate_build_batch_index < 0
		or state.candidate_build_batch_index >= batch_count
		or state.candidate_build_group_serial <= 0
	):
		return {
			"accepted": false,
			"error_id": "GDGS_CANDIDATE_BUILD_STATE_INVALID",
			"phase": state.candidate_build_phase,
			"batch_index": state.candidate_build_batch_index,
			"batch_count": batch_count
		}
	# V3 must publish a coalesced camera in at most three compositor calls.
	# The quota is derived from the real stream count, so it stays bounded by
	# the approved 32-stream compositor limit and has no scene-size table.
	var phase_unit_budget := (
		ceili(float(batch_count * 2) / 3.0)
		if state.page_tile_compositor_enabled
		else 1
	)
	while phase_unit_budget > 0:
		var batch_index: int = state.candidate_build_batch_index
		var batch: Dictionary = batches[batch_index]
		if state.candidate_build_phase == "count":
			var counted := _prepare_candidate_count(
				state,
				batch,
				GROUP_PHASE_COUNT,
				batch_count,
				state.candidate_build_group_serial,
				state.candidate_build_time_seconds
			)
			if not bool(counted.get("accepted", false)):
				return counted
			state.candidate_build_completed_phase_units += 1
			state.candidate_build_batch_index += 1
			phase_unit_budget -= 1
			if state.candidate_build_batch_index >= batch_count:
				state.candidate_build_phase = "full"
				state.candidate_build_batch_index = 0
			continue
		if state.candidate_build_phase == "full":
			var prepared := _prepare_candidate_count(
				state,
				batch,
				GROUP_PHASE_FULL,
				batch_count,
				state.candidate_build_group_serial,
				state.candidate_build_time_seconds
			)
			if not bool(prepared.get("accepted", false)):
				return prepared
			if state.page_tile_compositor_enabled:
				_scatter_sort_and_compact_page(
					state,
					batch_index,
					batch_count,
					state.candidate_build_group_serial
				)
			else:
				_scatter_sort_and_render(
					state,
					batch_index > 0,
					batch_index,
					batch_count,
					state.candidate_build_group_serial
				)
			state.candidate_build_completed_phase_units += 1
			state.candidate_build_batch_index += 1
			phase_unit_budget -= 1
			if state.candidate_build_batch_index < batch_count:
				continue
			if state.page_tile_compositor_enabled:
				_render_page_tile_compositor(
					state,
					batch_count,
					state.candidate_build_render_target_index
				)
			var readback: Dictionary = state_cache.call(
				&"request_group_admission_readback",
				state,
				state.candidate_build_group_serial,
				state.candidate_build_render_target_index
			)
			if not bool(readback.get("accepted", false)):
				return readback
			state.candidate_build_phase = "readback"
			state.candidate_build_batch_index = batch_count
			return _candidate_progress_snapshot(state)
		break
	return _candidate_progress_snapshot(state)
	return {
		"accepted": false,
		"pending": true,
		"error_id": "GDGS_GROUP_ADMISSION_PENDING",
		"phase": state.candidate_build_phase,
		"submission_serial": state.candidate_build_group_serial
	}

func _start_candidate_build(
	state_cache: RefCounted,
	state,
	render_input: Dictionary
) -> Dictionary:
	_apply_render_input(state, render_input)
	state.registry_revision = int(
		render_input.get("registry_revision", 0)
	)
	state.selection_generation = int(
		render_input.get("selection_generation", 0)
	)
	var batches := _build_reference_batches(state)
	if batches.is_empty():
		return {
			"accepted": false,
			"error_id": "GDGS_RENDER_BATCH_PLAN_EMPTY",
			"logical_point_count": state.logical_point_count,
			"scratch_point_capacity":
				state.scratch_point_capacity
		}
	for batch_index in batches.size():
		var batch: Dictionary = batches[batch_index]
		batch["batch_index"] = batch_index
		batches[batch_index] = batch
	# Freeze the generation before initializing GPU group telemetry. V3 may
	# reuse this workspace while newer live-camera generations arrive, but the
	# pixels and admission proof for this candidate remain one coherent camera.
	state.candidate_build_view_generation = int(
		render_input["view_generation"]
	)
	var group_begin: Dictionary = state_cache.call(
		&"begin_group_submission",
		state,
		batches.size(),
		bool(state.committed and state.page_tile_compositor_enabled),
		state.candidate_build_view_generation,
		int(render_input.get("frontier_payload_epoch", 0)),
		int(render_input.get(
			"frontier_selection_generation",
			state.selection_generation
		))
	)
	if not bool(group_begin.get("accepted", false)):
		return group_begin
	state.render_batch_count = batches.size()
	state.candidate_build_batches.assign(batches)
	state.candidate_build_batch_index = 0
	state.candidate_build_completed_phase_units = 0
	state.candidate_build_group_serial = int(
		group_begin.get("submission_serial", 0)
	)
	state.candidate_build_render_target_index = int(
		group_begin.get("render_target_index", -1)
	)
	if state.page_tile_compositor_enabled:
		var stream_words := PackedInt32Array()
		stream_words.resize(batches.size() * 2)
		for stream_index in batches.size():
			var stream_batch: Dictionary = batches[stream_index]
			var stream_references: Array = stream_batch.get(
				"references",
				[]
			)
			if stream_references.size() != 1:
				return {
					"accepted": false,
					"error_id": "GDGS_PAGE_STREAM_PLAN_INVALID"
				}
			var stream_reference: Dictionary = stream_references[0]
			var reference_index := int(
				stream_reference.get("reference_index", -1)
			)
			if (
				reference_index < 0
				or reference_index >= state.active_references.size()
			):
				return {
					"accepted": false,
					"error_id": "GDGS_PAGE_STREAM_REFERENCE_INVALID"
				}
			var reference: Dictionary = state.active_references[
				reference_index
			]
			stream_words[stream_index * 2] = int(
				reference.get("page_id", 0)
			)
			stream_words[stream_index * 2 + 1] = int(
				stream_reference.get("logical_output_base", 0)
			)
		state.context.device.buffer_clear(
			state.descriptors["page_tile_ranges"].rid,
			0,
			int(state.workspace_layout["allocations"][
				"page_tile_ranges"
			])
		)
		state.context.device.buffer_clear(
			state.descriptors["page_compositor_stats"].rid,
			0,
			Capacity.PAGE_COMPOSITOR_STATS_BYTES
		)
		var stream_bytes := stream_words.to_byte_array()
		state.context.device.buffer_update(
			state.descriptors["page_stream_info"].rid,
			0,
			stream_bytes.size(),
			stream_bytes
		)
	state.candidate_build_time_seconds = (
		Time.get_ticks_msec() * 1e-3
	)
	state.candidate_build_camera_projection = (
		render_input["camera_projection"]
	)
	state.candidate_build_camera_view = render_input["camera_view"]
	state.candidate_build_camera_matrices = (
		render_input["camera_matrices"] as PackedByteArray
	).duplicate()
	state.candidate_build_camera_world_position = (
		render_input["camera_world_position"]
	)
	state.candidate_build_depth_capture_alpha = float(
		render_input["depth_capture_alpha"]
	)
	state.candidate_build_registry_revision = int(
		render_input["registry_revision"]
	)
	state.candidate_build_selection_generation = int(
		render_input["selection_generation"]
	)
	state.candidate_build_selection_signature = String(
		render_input["selection_signature"]
	)
	state.candidate_build_frontier_payload_epoch = int(
		render_input.get("frontier_payload_epoch", 0)
	)
	state.candidate_build_frontier_selection_generation = int(
		render_input.get(
			"frontier_selection_generation",
			state.selection_generation
		)
	)
	state.candidate_build_restart_required = false
	state.candidate_build_phase = "count"
	return {
		"accepted": true,
		"submission_serial": state.candidate_build_group_serial,
		"batch_count": batches.size()
	}

func _candidate_progress_snapshot(state) -> Dictionary:
	return {
		"schema": "gdgs-paged-candidate-progress-v1",
		"accepted": false,
		"pending": true,
		"error_id": "GDGS_GROUP_ADMISSION_PENDING",
		"view_identity": state.view_identity,
		"view_generation": _render_submission_view_generation(state),
		"registry_revision":
			state.candidate_build_registry_revision,
		"selection_generation":
			state.candidate_build_selection_generation,
		"selection_signature":
			state.candidate_build_selection_signature,
		"frontier_payload_epoch":
			state.candidate_build_frontier_payload_epoch,
		"frontier_selection_generation":
			state.candidate_build_frontier_selection_generation,
		"phase": state.candidate_build_phase,
		"batch_index": state.candidate_build_batch_index,
		"batch_count": state.candidate_build_batches.size(),
		"submission_serial":
			state.candidate_build_group_serial,
		"completed_phase_units":
			state.candidate_build_completed_phase_units,
		"restart_count": state.candidate_build_restart_count,
		"retained_previous_submission": false
	}

func _render_submission_view_generation(state) -> int:
	return (
		state.candidate_build_view_generation
		if state.candidate_build_view_generation > 0
		else state.view_generation
	)

func _render_reference_batches_speculative(
	state_cache: RefCounted,
	state
) -> Dictionary:
	var batches := _build_reference_batches(state)
	if batches.is_empty():
		return {
			"accepted": false,
			"error_id": "GDGS_RENDER_BATCH_PLAN_EMPTY",
			"logical_point_count": state.logical_point_count,
			"scratch_point_capacity":
				state.scratch_point_capacity
		}
	for batch_index in batches.size():
		var batch: Dictionary = batches[batch_index]
		batch["batch_index"] = batch_index
		batches[batch_index] = batch
	state.render_batch_count = batches.size()
	var group_begin: Dictionary = state_cache.call(
		&"begin_group_submission",
		state,
		batches.size(),
		true
	)
	if not bool(group_begin.get("accepted", false)):
		return group_begin
	var group_serial := int(
		group_begin.get("submission_serial", 0)
	)
	var frame_time_seconds := Time.get_ticks_msec() * 1e-3
	var render_target_index := int(
		group_begin.get("render_target_index", -1)
	)

	# Each batch projects once into the non-visible target. GPU group
	# telemetry still aggregates every batch; only the final asynchronous
	# accepted result publishes the target. A late overflow therefore
	# discards all speculative pixels and leaves the complete visible target
	# untouched.
	for batch_index in batches.size():
		var batch: Dictionary = batches[batch_index]
		var prepared := _prepare_candidate_count(
			state,
			batch,
			GROUP_PHASE_SPECULATIVE,
			batches.size(),
			group_serial,
			frame_time_seconds
		)
		if not bool(prepared.get("accepted", false)):
			var rejected := prepared.duplicate(true)
			rejected["schema"] = (
				"gdgs-paged-speculative-group-v1"
			)
			rejected["phase"] = "speculative"
			rejected["batch_count"] = batches.size()
			rejected["completed_batch_count"] = batch_index
			return rejected
		_scatter_sort_and_render(
			state,
			batch_index > 0,
			batch_index,
			batches.size(),
			group_serial,
			render_target_index
		)

	var readback: Dictionary = state_cache.call(
		&"request_group_admission_readback",
		state,
		group_serial,
		render_target_index
	)
	if not bool(readback.get("accepted", false)):
		return readback
	return {
		"schema": "gdgs-paged-speculative-group-submitted-v1",
		"accepted": true,
		"error_id": "",
		"view_identity": state.view_identity,
		"view_generation": state.view_generation,
		"registry_revision": state.registry_revision,
		"logical_point_count": state.logical_point_count,
		"scratch_point_capacity":
			state.scratch_point_capacity,
		"batch_count": batches.size(),
		"submission_serial": group_serial,
		"publication_pending": true,
		"render_target_index": render_target_index,
		"diagnostics_pending": true,
		"requested_pairs": 0,
		"admitted_pairs": 0,
		"emitted_pairs": 0,
		"rejected_pairs": 0,
		"pair_capacity_per_batch": int(
			state.workspace_layout.get("pair_capacity", 0)
		),
		"flags": 0,
		"retained_previous_submission": true
	}

func _render_reference_batches_immediate(
	state_cache: RefCounted,
	state
) -> Dictionary:
	var batches := _build_reference_batches(state)
	if batches.is_empty():
		return {
			"accepted": false,
			"error_id": "GDGS_RENDER_BATCH_PLAN_EMPTY",
			"logical_point_count": state.logical_point_count,
			"scratch_point_capacity":
				state.scratch_point_capacity
		}
	state.render_batch_count = batches.size()
	var group_begin: Dictionary = state_cache.call(
		&"begin_group_submission",
		state,
		batches.size()
	)
	if not bool(group_begin.get("accepted", false)):
		return group_begin
	var group_serial := int(
		group_begin.get("submission_serial", 0)
	)
	var frame_time_seconds := Time.get_ticks_msec() * 1e-3

	# Pass A computes every batch's exact overlap count before any batch may
	# touch the previously complete target. The final prefix dispatch writes
	# the group decision entirely on the GPU.
	for batch_index in batches.size():
		var batch: Dictionary = batches[batch_index]
		batch["batch_index"] = batch_index
		batches[batch_index] = batch
		var counted := _prepare_candidate_count(
			state,
			batch,
			GROUP_PHASE_COUNT,
			batches.size(),
			group_serial,
			frame_time_seconds
		)
		if not bool(counted.get("accepted", false)):
			var rejected := counted.duplicate(true)
			rejected["schema"] = "gdgs-paged-group-admission-v1"
			rejected["phase"] = "count"
			rejected["batch_count"] = batches.size()
			rejected["completed_batch_count"] = batch_index
			return rejected

	# Pass B repeats projection with the exact same camera/time uniforms. Its
	# indirect work and target writes are gated by Pass A's complete-group
	# decision, so an overflow in any batch leaves the old target untouched.
	for batch_index in batches.size():
		var batch: Dictionary = batches[batch_index]
		var prepared := _prepare_candidate_count(
			state,
			batch,
			GROUP_PHASE_FULL,
			batches.size(),
			group_serial,
			frame_time_seconds
		)
		if not bool(prepared.get("accepted", false)):
			var rejected := prepared.duplicate(true)
			rejected["schema"] = "gdgs-paged-group-admission-v1"
			rejected["phase"] = "full"
			rejected["batch_count"] = batches.size()
			rejected["completed_batch_count"] = batch_index
			return rejected
		_scatter_sort_and_render(
			state,
			batch_index > 0,
			batch_index,
			batches.size(),
			group_serial
		)

	var readback: Dictionary = state_cache.call(
		&"request_group_admission_readback",
		state,
		group_serial
	)
	if not bool(readback.get("accepted", false)):
		return readback
	if not state.has_complete_submission:
		return {
			"schema": "gdgs-paged-group-admission-v1",
			"accepted": false,
			"pending": true,
			"error_id": "GDGS_GROUP_ADMISSION_PENDING",
			"view_identity": state.view_identity,
			"view_generation": state.view_generation,
			"registry_revision": state.registry_revision,
			"submission_serial": group_serial,
			"batch_count": batches.size(),
			"retained_previous_submission": false
		}
	var latest: Dictionary = state_cache.call(
		&"get_group_admission_result",
		state
	)
	return {
		"schema": "gdgs-paged-group-submitted-v1",
		"accepted": true,
		"error_id": "",
		"view_identity": state.view_identity,
		"view_generation": state.view_generation,
		"registry_revision": state.registry_revision,
		"logical_point_count": state.logical_point_count,
		"scratch_point_capacity":
			state.scratch_point_capacity,
		"batch_count": batches.size(),
		"submission_serial": group_serial,
		"diagnostics_pending": bool(
			readback.get("scheduled", false)
			or readback.get("already_pending", false)
		),
		"requested_pairs": int(
			latest.get("requested_pairs", 0)
		),
		"admitted_pairs": int(
			latest.get("admitted_pairs", 0)
		),
		"emitted_pairs": int(
			latest.get("emitted_pairs", 0)
		),
		"rejected_pairs": int(
			latest.get("rejected_pairs", 0)
		),
		"pair_capacity_per_batch": int(
			state.workspace_layout.get("pair_capacity", 0)
		),
		"flags": int(latest.get("flags", 0)),
		"retained_previous_submission": false,
		"latest_async_admission": latest
	}

func _build_reference_batches(state) -> Array[Dictionary]:
	if (
		state == null
		or state.scratch_point_capacity <= 0
		or state.active_references.is_empty()
	):
		return []
	var ordered_indices: Array[int] = []
	var behind_camera_culled_count := 0
	var behind_camera_culled_points := 0
	for index in state.active_references.size():
		var reference: Dictionary = state.active_references[index]
		if _reference_is_fully_outside_frustum(
			reference,
			state.camera_view,
			state.camera_projection
		):
			behind_camera_culled_count += 1
			behind_camera_culled_points += int(
				reference.get("point_count", 0)
			)
			continue
		ordered_indices.push_back(index)
	# An empty raster set requires an explicit clear-only group, which is not
	# part of the v1 atomic publication contract. Fail open to the prior full
	# list in that uncommon look-away case instead of treating a valid
	# Cesium-selected set as a renderer failure.
	if ordered_indices.is_empty():
		behind_camera_culled_count = 0
		behind_camera_culled_points = 0
		for index in state.active_references.size():
			ordered_indices.push_back(index)
	state.raster_reference_count = ordered_indices.size()
	state.behind_camera_culled_reference_count = (
		behind_camera_culled_count
	)
	state.raster_point_count = (
		state.logical_point_count - behind_camera_culled_points
	)
	if state.page_tile_compositor_enabled:
		var page_batches: Array[Dictionary] = []
		for reference_index: int in ordered_indices:
			var reference: Dictionary = state.active_references[
				reference_index
			]
			var point_count := int(reference.get("point_count", 0))
			if (
				point_count <= 0
				or point_count > state.scratch_point_capacity
			):
				return []
			page_batches.push_back({
				"point_count": point_count,
				"references": [{
					"reference_index": reference_index,
					"output_base": 0,
					"logical_output_base": int(
						reference.get("output_base", 0)
					)
				}]
			})
		return page_batches
	# Reordering only helps when the complete logical set must be split across
	# multiple scratch batches. Preserve the registry's logical order for the
	# common one-batch path so diagnostic range identities remain stable.
	if state.logical_point_count > state.scratch_point_capacity:
		ordered_indices.sort_custom(
			func(left: int, right: int) -> bool:
				var left_reference: Dictionary = (
					state.active_references[left]
				)
				var right_reference: Dictionary = (
					state.active_references[right]
				)
				var left_distance := _reference_distance_squared(
					left_reference,
					state.camera_world_position
				)
				var right_distance := _reference_distance_squared(
					right_reference,
					state.camera_world_position
				)
				if left_distance != right_distance:
					return left_distance < right_distance
				var left_page := int(
					left_reference.get("page_id", 0)
				)
				var right_page := int(
					right_reference.get("page_id", 0)
				)
				if left_page != right_page:
					return left_page < right_page
				return int(
					left_reference.get("reference_id", 0)
				) < int(right_reference.get("reference_id", 0))
		)
	var batches: Array[Dictionary] = []
	var batch_references: Array[Dictionary] = []
	var batch_points := 0
	for reference_index: int in ordered_indices:
		var reference: Dictionary = state.active_references[
			reference_index
		]
		var point_count := int(reference.get("point_count", 0))
		if (
			point_count <= 0
			or point_count > state.scratch_point_capacity
		):
			return []
		if (
			not batch_references.is_empty()
			and batch_points + point_count
				> state.scratch_point_capacity
		):
			batches.push_back({
				"point_count": batch_points,
				"references": batch_references
			})
			batch_references = []
			batch_points = 0
		batch_references.push_back({
			"reference_index": reference_index,
			"output_base": batch_points
		})
		batch_points += point_count
	if not batch_references.is_empty():
		batches.push_back({
			"point_count": batch_points,
			"references": batch_references
		})
	# Canonicalize the camera-invariant suffix of the approved tuple before
	# the stable camera radix passes. Batch grouping remains distance-derived;
	# only equal-depth tie ordering inside each complete batch changes.
	for batch_index in batches.size():
		var batch: Dictionary = batches[batch_index]
		var references: Array = batch.get("references", [])
		references.sort_custom(
			func(left: Dictionary, right: Dictionary) -> bool:
				var left_reference: Dictionary = state.active_references[
					int(left.get("reference_index", -1))
				]
				var right_reference: Dictionary = state.active_references[
					int(right.get("reference_index", -1))
				]
				var left_page := int(
					left_reference.get("page_id", 0)
				)
				var right_page := int(
					right_reference.get("page_id", 0)
				)
				if left_page != right_page:
					return left_page < right_page
				return int(
					left_reference.get("reference_id", 0)
				) < int(right_reference.get("reference_id", 0))
		)
		var canonical_output_base := 0
		for reference_slot in references.size():
			var batch_reference: Dictionary = references[reference_slot]
			var reference_index := int(
				batch_reference.get("reference_index", -1)
			)
			var reference: Dictionary = state.active_references[
				reference_index
			]
			batch_reference["output_base"] = canonical_output_base
			batch_reference["logical_output_base"] = int(
				reference.get("output_base", canonical_output_base)
			)
			references[reference_slot] = batch_reference
			canonical_output_base += int(
				reference.get("point_count", 0)
			)
		batch["references"] = references
		batches[batch_index] = batch
	return batches

func _reference_is_fully_behind_camera(
	reference: Dictionary,
	camera_view: Projection
) -> bool:
	var minimum_value: Variant = reference.get(
		"local_aabb_min",
		null
	)
	var maximum_value: Variant = reference.get(
		"local_aabb_max",
		null
	)
	var transform_value: Variant = reference.get(
		"model_transform",
		null
	)
	if (
		typeof(minimum_value) != TYPE_VECTOR3
		or typeof(maximum_value) != TYPE_VECTOR3
		or typeof(transform_value) != TYPE_TRANSFORM3D
	):
		return false
	var minimum: Vector3 = minimum_value
	var maximum: Vector3 = maximum_value
	var model_transform: Transform3D = transform_value
	for corner_index in 8:
		var local_corner := Vector3(
			maximum.x if (corner_index & 1) != 0 else minimum.x,
			maximum.y if (corner_index & 2) != 0 else minimum.y,
			maximum.z if (corner_index & 4) != 0 else minimum.z
		)
		var world_corner := model_transform * local_corner
		var view_corner: Vector4 = camera_view * Vector4(
			world_corner.x,
			world_corner.y,
			world_corner.z,
			1.0
		)
		if not is_finite(view_corner.z):
			return false
		# The projection shader rejects every splat whose transformed centre
		# has view-space z >= 0. If even one AABB corner is in front, retain
		# the whole immutable page; this is a conservative draw optimization,
		# not a second selection or LOD decision.
		if view_corner.z < 0.0:
			return false
	return true

func _reference_is_fully_outside_frustum(
	reference: Dictionary,
	camera_view: Projection,
	camera_projection: Projection
) -> bool:
	var minimum_value: Variant = reference.get(
		"local_aabb_min",
		null
	)
	var maximum_value: Variant = reference.get(
		"local_aabb_max",
		null
	)
	var transform_value: Variant = reference.get(
		"model_transform",
		null
	)
	if (
		typeof(minimum_value) != TYPE_VECTOR3
		or typeof(maximum_value) != TYPE_VECTOR3
		or typeof(transform_value) != TYPE_TRANSFORM3D
	):
		return false
	var minimum: Vector3 = minimum_value
	var maximum: Vector3 = maximum_value
	var model_transform: Transform3D = transform_value
	var corners: Array[Vector3] = []
	var any_in_front := false
	var all_behind := true
	for corner_index in 8:
		var local_corner := Vector3(
			maximum.x if (corner_index & 1) != 0 else minimum.x,
			maximum.y if (corner_index & 2) != 0 else minimum.y,
			maximum.z if (corner_index & 4) != 0 else minimum.z
		)
		var world_corner := model_transform * local_corner
		var view_corner: Vector4 = camera_view * Vector4(
			world_corner.x,
			world_corner.y,
			world_corner.z,
			1.0
		)
		if (
			not is_finite(view_corner.x)
			or not is_finite(view_corner.y)
			or not is_finite(view_corner.z)
		):
			return false
		corners.push_back(
			Vector3(view_corner.x, view_corner.y, view_corner.z)
		)
		if view_corner.z < 0.0:
			any_in_front = true
			all_behind = false
	# Every corner behind the camera plane: the existing conservative cull.
	if all_behind:
		return true
	# A box crossing the camera plane stays eligible; view-space side tests
	# are only meaningful when every corner is in front.
	if not any_in_front or _corners_cross_camera_plane(corners):
		return false
	# Orthographic projections do not share the perspective side-plane
	# geometry; keep the behind-camera result only.
	if camera_projection.w.w != 0.0:
		return false
	# Perspective side planes through the camera origin. Inside the frustum
	# means |x| <= -z * tan(hfov/2) and |y| <= -z * tan(vfov/2); Godot's
	# perspective Projection stores 1/tan in x.x and y.y.
	var tan_h := 1.0 / maxf(absf(camera_projection.x.x), 1e-6)
	var tan_v := 1.0 / maxf(absf(camera_projection.y.y), 1e-6)
	var all_right := true
	var all_left := true
	var all_top := true
	var all_bottom := true
	for corner: Vector3 in corners:
		var depth := -corner.z
		if not corner.x > depth * tan_h:
			all_right = false
		if not corner.x < -depth * tan_h:
			all_left = false
		if not corner.y > depth * tan_v:
			all_top = false
		if not corner.y < -depth * tan_v:
			all_bottom = false
	# Fully past one side plane means no splat of the immutable page can
	# reach the viewport; same conservative draw optimization as the
	# behind-camera cull, never a selection or LOD decision.
	return all_right or all_left or all_top or all_bottom

func _corners_cross_camera_plane(corners: Array[Vector3]) -> bool:
	for corner: Vector3 in corners:
		if corner.z >= 0.0:
			return true
	return false

func _reference_distance_squared(
	reference: Dictionary,
	camera_world_position: Vector3
) -> float:
	var transform: Transform3D = reference.get(
		"model_transform",
		Transform3D.IDENTITY
	)
	var local_center: Vector3 = reference.get(
		"local_aabb_center",
		Vector3.ZERO
	)
	return camera_world_position.distance_squared_to(
		transform * local_center
	)

func _prepare_candidate_count(
	state,
	batch: Dictionary,
	group_phase: int,
	group_batch_count: int,
	group_serial: int,
	frame_time_seconds: float
) -> Dictionary:
	var batch_point_count := int(
		batch.get("point_count", 0)
	)
	var batch_references: Array = batch.get("references", [])
	if (
		batch_point_count <= 0
		or batch_point_count > state.scratch_point_capacity
		or batch_references.is_empty()
		or (
			group_phase != GROUP_PHASE_COUNT
			and group_phase != GROUP_PHASE_FULL
			and group_phase != GROUP_PHASE_SPECULATIVE
		)
		or group_batch_count <= 0
		or group_serial <= 0
	):
		return {
			"accepted": false,
			"error_id": "GDGS_RENDER_BATCH_INVALID",
			"batch": batch.duplicate(true),
			"scratch_point_capacity":
				state.scratch_point_capacity
		}
	var uniforms := RenderingDeviceContext.create_push_constant([
		state.camera_world_position.x,
		state.camera_world_position.y,
		state.camera_world_position.z,
		frame_time_seconds,
		state.texture_size.x,
		state.texture_size.y,
		batch_point_count,
		0
	])
	uniforms.append_array(state.camera_matrices)
	assert(
		uniforms.size()
			== PagedCacheScript.PROJECTION_UNIFORM_BYTES
	)
	state.context.device.buffer_update(
		state.descriptors["uniforms"].rid,
		0,
		uniforms.size(),
		uniforms
	)
	if (
		group_phase == GROUP_PHASE_FULL
		or group_phase == GROUP_PHASE_SPECULATIVE
	):
		state.context.device.buffer_clear(
			state.descriptors["histogram"].rid,
			0,
			4 + Capacity.RADIX_PASSES * Capacity.RADIX * 4
		)
		state.context.device.buffer_clear(
			state.descriptors["tile_bounds"].rid,
			0,
			state.tile_dims.x * state.tile_dims.y * 2 * 4
		)
	var pair_capacity := int(
		state.workspace_layout["pair_capacity"]
	)
	var prefix_constants := (
		RenderingDeviceContext.create_push_constant([
			batch_point_count,
			ceili(batch_point_count / 256.0),
			pair_capacity,
			_render_submission_view_generation(state),
			state.tile_dims.x,
			state.tile_dims.y,
			int(state.workspace_layout["total_bytes"]),
			int(state.workspace_layout.get(
				"layout_version",
				Capacity.WORKSPACE_LAYOUT_VERSION
			))
		])
	)
	assert(
		prefix_constants.size()
			== PagedCacheScript.PREFIX_CONSTANTS_BYTES
	)
	state.context.device.buffer_update(
		state.descriptors["prefix_constants"].rid,
		0,
		prefix_constants.size(),
		prefix_constants
	)

	var compute_list: int = state.context.compute_list_begin()
	for batch_reference_value: Variant in batch_references:
		var batch_reference: Dictionary = batch_reference_value
		var instance_index := int(
			batch_reference.get("reference_index", -1)
		)
		if (
			instance_index < 0
			or instance_index >= state.active_references.size()
			or instance_index >= state.projection_pipelines.size()
		):
			continue
		var reference: Dictionary = state.active_references[
			instance_index
		]
		var point_count := int(reference["point_count"])
		var page_id := int(reference["page_id"])
		var logical_output_base := int(
			batch_reference.get(
				"logical_output_base",
				batch_reference["output_base"]
			)
		)
		var push_constants := (
			RenderingDeviceContext.create_push_constant([
				point_count,
				int(batch_reference["output_base"]),
				instance_index,
				page_id,
				logical_output_base,
				int(state.projection_sh_degrees.get(page_id, 0)),
				(
					logical_output_base
					if state.page_tile_compositor_enabled
					else int(batch_reference["output_base"])
				),
				state.logical_point_count
			])
		)
		state.projection_pipelines[instance_index].call(
			state.context,
			compute_list,
			push_constants
		)
	state.context.compute_list_end()

	compute_list = state.context.compute_list_begin()
	state.pipelines["prefix_blocks"].call(
		state.context,
		compute_list,
		PackedByteArray()
	)
	state.pipelines["prefix_block_sums"].call(
		state.context,
		compute_list,
		RenderingDeviceContext.create_push_constant([
			group_phase,
			int(batch.get("batch_index", -1)),
			group_batch_count,
			group_serial
		])
	)
	state.context.compute_list_end()
	return {
		"schema": "gdgs-paged-gpu-admission-submitted-v1",
		"accepted": true,
		"error_id": "",
		"group_phase": group_phase,
		"group_serial": group_serial,
		"batch_index": int(batch.get("batch_index", -1)),
		"batch_point_count": batch_point_count,
		"batch_reference_count": batch_references.size()
	}

func _scatter_sort_and_render(
	state,
	accumulate_previous_batches: bool,
	group_batch_index: int,
	group_batch_count: int,
	group_serial: int,
	render_target_index: int = 0
) -> void:
	var pair_capacity := int(
		state.workspace_layout["pair_capacity"]
	)
	var compute_list: int = state.context.compute_list_begin()
	state.pipelines["admission"].call(
		state.context,
		compute_list,
		PackedByteArray()
	)
	state.pipelines["emit"].call(
		state.context,
		compute_list,
		PackedByteArray()
	)
	state.pipelines["group_complete"].call(
		state.context,
		compute_list,
		RenderingDeviceContext.create_push_constant([
			group_batch_index,
			group_batch_count,
			group_serial,
			_render_submission_view_generation(state)
		])
	)
	state.context.compute_list_end()

	compute_list = state.context.compute_list_begin()
	# Batch input is canonical in the two camera-invariant tie-break words
	# (page_id, point_index). The radix implementation is stable, so sorting
	# only ordered_depth and screen_bin_id produces the exact same approved
	# four-word tuple while halving camera-motion radix dispatches.
	for radix_pass in range(
		Capacity.CAMERA_RADIX_FIRST_PASS,
		Capacity.RADIX_PASSES
	):
		var sort_push_constant := (
			RenderingDeviceContext.create_push_constant([
				radix_pass,
				pair_capacity * (radix_pass % 2),
				pair_capacity * (1 - (radix_pass % 2)),
				0
			])
		)
		state.pipelines["radix_upsweep"].call(
			state.context,
			compute_list,
			sort_push_constant,
			[],
			state.descriptors["grid_dimensions"].rid,
			0
		)
		state.pipelines["radix_spine"].call(
			state.context,
			compute_list,
			sort_push_constant
		)
		state.pipelines["radix_downsweep"].call(
			state.context,
			compute_list,
			sort_push_constant,
			[],
			state.descriptors["grid_dimensions"].rid,
			0
		)
	state.context.compute_list_end()

	compute_list = state.context.compute_list_begin()
	state.pipelines["boundaries"].call(
		state.context,
		compute_list,
		PackedByteArray(),
		[],
		state.descriptors["grid_dimensions"].rid,
		3 * 4
	)
	state.context.compute_list_end()

	compute_list = state.context.compute_list_begin()
	var render_pipeline_name := _render_pipeline_name(
		render_target_index
	)
	state.pipelines[render_pipeline_name].call(
		state.context,
		compute_list,
		RenderingDeviceContext.create_push_constant([
			0.0,
			-1,
			state.depth_capture_alpha,
			accumulate_previous_batches
		])
	)
	state.context.compute_list_end()

func _scatter_sort_and_compact_page(
	state,
	group_batch_index: int,
	group_batch_count: int,
	group_serial: int
) -> void:
	var pair_capacity := int(state.workspace_layout["pair_capacity"])
	var compute_list: int = state.context.compute_list_begin()
	state.pipelines["admission"].call(
		state.context,
		compute_list,
		PackedByteArray()
	)
	state.pipelines["emit"].call(
		state.context,
		compute_list,
		PackedByteArray()
	)
	state.pipelines["group_complete"].call(
		state.context,
		compute_list,
		RenderingDeviceContext.create_push_constant([
			group_batch_index,
			group_batch_count,
			group_serial,
			_render_submission_view_generation(state)
		])
	)
	state.context.compute_list_end()

	compute_list = state.context.compute_list_begin()
	for radix_pass in range(
		Capacity.CAMERA_RADIX_FIRST_PASS,
		Capacity.RADIX_PASSES
	):
		var sort_push_constant := (
			RenderingDeviceContext.create_push_constant([
				radix_pass,
				pair_capacity * (radix_pass % 2),
				pair_capacity * (1 - (radix_pass % 2)),
				0
			])
		)
		state.pipelines["radix_upsweep"].call(
			state.context,
			compute_list,
			sort_push_constant,
			[],
			state.descriptors["grid_dimensions"].rid,
			0
		)
		state.pipelines["radix_spine"].call(
			state.context,
			compute_list,
			sort_push_constant
		)
		state.pipelines["radix_downsweep"].call(
			state.context,
			compute_list,
			sort_push_constant,
			[],
			state.descriptors["grid_dimensions"].rid,
			0
		)
	state.context.compute_list_end()

	compute_list = state.context.compute_list_begin()
	state.pipelines["page_compact_ranges"].call(
		state.context,
		compute_list,
		RenderingDeviceContext.create_push_constant([
			state.logical_point_count,
			0,
			0,
			0
		]),
		[],
		state.descriptors["grid_dimensions"].rid,
		3 * 4
	)
	state.context.compute_list_end()

func _render_page_tile_compositor(
	state,
	page_count: int,
	render_target_index: int
) -> void:
	var pipeline_name := _page_compositor_pipeline_name(
		render_target_index
	)
	if state.occlusion_summary_enabled:
		var summary_name := _occlusion_summary_buffer_name(
			render_target_index
		)
		state.context.device.buffer_clear(
			state.descriptors[summary_name].rid,
			0,
			state.occlusion_summary_bytes
		)
	for phase in 2:
		var compute_list: int = state.context.compute_list_begin()
		state.pipelines[pipeline_name].call(
			state.context,
			compute_list,
			RenderingDeviceContext.create_push_constant([
				page_count,
				state.logical_point_count,
				8192,
				phase,
				state.depth_capture_alpha,
				-1,
				state.occlusion_opaque_threshold,
				int(state.occlusion_summary_enabled)
			])
		)
		state.context.compute_list_end()

func _occlusion_summary_buffer_name(
	render_target_index: int
) -> String:
	match render_target_index:
		1:
			return "occlusion_summary_staging"
		2:
			return "occlusion_summary_staging_2"
	return "occlusion_summary"

func _page_compositor_pipeline_name(
	render_target_index: int
) -> String:
	match render_target_index:
		1:
			return "page_compositor_staging"
		2:
			return "page_compositor_staging_2"
	return "page_compositor"

func _render_pipeline_name(render_target_index: int) -> String:
	match render_target_index:
		0:
			return "render"
		1:
			return "render_staging"
		2:
			return "render_staging_2"
	return "render"

func _render_texture_name(render_target_index: int) -> String:
	match render_target_index:
		0:
			return "render_texture"
		1:
			return "render_texture_staging"
		2:
			return "render_texture_staging_2"
	return "render_texture"

func _depth_texture_name(render_target_index: int) -> String:
	match render_target_index:
		0:
			return "depth_texture"
		1:
			return "depth_texture_staging"
		2:
			return "depth_texture_staging_2"
	return "depth_texture"

func _reject_candidate_and_retain(
	state_cache: RefCounted,
	state,
	texture_size: Vector2i,
	camera_transform: Transform3D,
	camera_projection: Projection,
	camera_world_position: Vector3,
	depth_capture_alpha: float,
	rejection: Dictionary
) -> Dictionary:
	var was_committed := bool(
		state_cache.call(&"is_committed_view_state", state)
	)
	if not was_committed:
		state_cache.call(
			&"discard_candidate_view_state",
			state
		)
	if was_committed and state.has_complete_submission:
		var retained := rejection.duplicate(true)
		retained["retained_previous_submission"] = true
		retained["retained_render_refreshed"] = false
		state_cache.call(&"note_retained_submission")
		state_cache.call(
			&"record_admission_snapshot",
			state,
			retained
		)
		return _state_result(state, retained, true)
	return _render_committed_or_retain(
		state_cache,
		state.view_identity,
		texture_size,
		camera_transform,
		camera_projection,
		camera_world_position,
		depth_capture_alpha,
		rejection
	)

func _render_committed_or_retain(
	state_cache: RefCounted,
	view_identity: String,
	texture_size: Vector2i,
	camera_transform: Transform3D,
	camera_projection: Projection,
	camera_world_position: Vector3,
	depth_capture_alpha: float,
	rejection: Dictionary
) -> Dictionary:
	var committed = state_cache.call(
		&"get_committed_view_state",
		view_identity
	)
	if (
		committed == null
		or committed.context == null
		or not committed.has_complete_submission
	):
		return {}
	var committed_result := _consume_committed_admission_result(
		state_cache,
		committed
	)
	if (
		not committed_result.is_empty()
		and not bool(committed_result.get("accepted", false))
	):
		return _reuse_committed_submission(
			state_cache,
			committed,
			committed_result
		)
	if bool(
		state_cache.call(
			&"is_group_submission_blocked",
			committed
		)
	):
		return _reuse_committed_submission(
			state_cache,
			committed,
			rejection
		)
	var render_input := _build_render_input(
		state_cache,
		{},
		committed,
		camera_transform,
		camera_projection,
		camera_world_position,
		depth_capture_alpha
	)
	if _complete_camera_matches(committed, render_input):
		return _reuse_committed_submission(
			state_cache,
			committed,
			rejection
		)
	if not committed.page_tile_compositor_enabled:
		_apply_render_input(committed, render_input)
	var complete_admission := _render_reference_batches(
		state_cache,
		committed,
		render_input
	)
	if bool(complete_admission.get("accepted", false)):
		var retained_fresh := rejection.duplicate(true)
		retained_fresh["retained_previous_submission"] = true
		retained_fresh["retained_render_refreshed"] = true
		retained_fresh["retained_requested_pairs"] = int(
			complete_admission.get("requested_pairs", 0)
		)
		state_cache.call(&"note_retained_submission")
		state_cache.call(
			&"record_admission_snapshot",
			committed,
			retained_fresh
		)
		return _state_result(
			committed,
			retained_fresh,
			true
		)
	var retained := rejection.duplicate(true)
	retained["retained_previous_submission"] = true
	retained["retained_render_refreshed"] = false
	state_cache.call(&"note_retained_submission")
	state_cache.call(
		&"record_admission_snapshot",
		committed,
		retained
	)
	return _state_result(committed, retained, true)

func _complete_admission_snapshot(
	state,
	stream: Dictionary
) -> Dictionary:
	var requested := int(stream.get("requested_pairs", 0))
	var admitted := int(stream.get("admitted_pairs", 0))
	var emitted := int(stream.get("emitted_pairs", 0))
	var dropped := int(
		stream.get(
			"rejected_pairs",
			stream.get("dropped_pairs", 0)
		)
	)
	var flags := int(stream.get("flags", 0))
	var accepted := (
		not stream.is_empty()
		and flags == 0
		and dropped == 0
		and admitted == requested
		and emitted == admitted
	)
	return {
		"schema": "gdgs-paged-atomic-admission-v1",
		"accepted": accepted,
		"error_id": (
			""
			if accepted
			else "GDGS_ATOMIC_SCATTER_INVARIANT"
		),
		"view_identity": state.view_identity,
		"view_generation": state.view_generation,
		"registry_revision": state.registry_revision,
		"requested_pairs": requested,
		"admitted_pairs": admitted,
		"emitted_pairs": emitted,
		"rejected_pairs": dropped,
		"pair_capacity": int(stream.get("pair_capacity", 0)),
		"flags": flags,
		"retained_previous_submission": false
	}

func _state_result(
	state,
	admission: Dictionary,
	retained_previous: bool
) -> Dictionary:
	var render_texture_name := _render_texture_name(
		state.visible_render_target_index
	)
	var depth_texture_name := _depth_texture_name(
		state.visible_render_target_index
	)
	var displayed_content_identities: Array[String] = []
	for reference_value: Variant in state.active_references:
		if reference_value is Dictionary:
			displayed_content_identities.push_back(String(
				(reference_value as Dictionary).get(
					"content_identity",
					""
				)
			))
	displayed_content_identities.sort()
	var occlusion_summary_buffer := RID()
	var occlusion_summary_available: bool = (
		state.occlusion_summary_enabled
		and state.last_complete_camera_valid
		and state.last_published_gpu_completion_token > 0
		and state.last_published_group_serial > 0
		and state.occlusion_tileset_generation > 0
		and state.view_group_identity > 0
		and state.occlusion_policy_identity > 0
	)
	if occlusion_summary_available:
		occlusion_summary_buffer = state.descriptors[
			_occlusion_summary_buffer_name(
				state.visible_render_target_index
			)
		].rid
	var result := {
		"color_alpha_texture":
			state.descriptors[render_texture_name].rid,
		"color_alpha_format":
			RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT,
		"depth_texture":
			state.descriptors[depth_texture_name].rid,
		# A quality-state transition can request a new internal size while the
		# replacement target is still being built. The compositor can resample
		# the complete old target, so expose its real dimensions instead of
		# pretending that it already matches the requested size.
		"source_texture_size": state.texture_size,
		"view_identity": state.view_identity,
		"view_generation": state.view_generation,
		"selection_generation": (
			state.last_complete_selection_generation
			if (
				state.last_complete_frontier_payload_epoch > 0
				and state.last_complete_selection_generation > 0
			)
			else state.selection_generation
		),
		"frontier_payload_epoch":
			state.last_complete_frontier_payload_epoch,
		"presented_camera_frame": state.last_published_camera_frame,
		"publication_serial": state.last_published_group_serial,
		"visible_render_target_index":
			state.visible_render_target_index,
		"occlusion_summary_available":
			occlusion_summary_available,
		"occlusion_summary_buffer": occlusion_summary_buffer,
		"occlusion_summary_grid": state.occlusion_summary_grid,
		"occlusion_summary_bytes": state.occlusion_summary_bytes,
		"occlusion_tileset_node_id":
			state.occlusion_tileset_node_id,
		"occlusion_tileset_generation":
			state.occlusion_tileset_generation,
		"occlusion_view_group_identity":
			state.view_group_identity,
		"occlusion_gpu_completion_token":
			state.last_published_gpu_completion_token,
		"occlusion_policy_identity":
			state.occlusion_policy_identity,
		"displayed_content_identities":
			displayed_content_identities,
		"workspace_layout_version":
			int(state.workspace_layout.get(
				"layout_version",
				Capacity.WORKSPACE_LAYOUT_VERSION
			)),
		"retained_previous_submission": retained_previous,
		"admission": admission.duplicate(true)
	}
	if occlusion_summary_available:
		# These are the exact matrices that produced the visible, completed
		# target. The render-thread bridge and main-thread Cesium sample compare
		# the same column-major values before any occlusion result is consumed.
		result["occlusion_presented_world_to_view"] = (
			state.last_complete_camera_view
		)
		result["occlusion_presented_view_to_clip"] = (
			state.last_complete_camera_projection
		)
	return result

func _update_camera_from_transform(
	state,
	camera_transform: Transform3D,
	camera_projection: Projection
) -> void:
	var view := Projection(camera_transform.affine_inverse())
	if (
		view != state.camera_view
		or camera_projection != state.camera_projection
	):
		state.camera_view = view
		state.camera_projection = camera_projection
		state.camera_matrices = (
			RenderingDeviceContext.create_push_constant(
				_projection_to_column_major_floats(view)
				+ _projection_to_column_major_floats(
					camera_projection
				)
			)
		)

func _projection_to_column_major_floats(
	matrix: Projection
) -> Array:
	return [
		matrix.x[0], matrix.x[1], matrix.x[2], matrix.x[3],
		matrix.y[0], matrix.y[1], matrix.y[2], matrix.y[3],
		matrix.z[0], matrix.z[1], matrix.z[2], matrix.z[3],
		matrix.w[0], matrix.w[1], matrix.w[2], matrix.w[3]
	]
