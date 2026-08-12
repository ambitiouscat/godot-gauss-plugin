extends "res://paged_selection_authority_probe.gd"

const FALLBACK_MARKER := \
	"[gdspatial-gaussian-replacement-fallback] PASS "
const VISIBILITY_MARKER := \
	"[gdspatial-gaussian-replacement-visibility] PASS "
const REPLACEMENT_DELAY_FRAMES := 30
const RETIREMENT_DELAY_FRAMES := 4
const REQUIRED_STABLE_FAILURE_FRAMES := 4
const VISIBILITY_ALPHA_THRESHOLD := 0.001

@export_enum("delayed", "failed", "successful") \
var scenario := "delayed"

var _parent_page_id := 0
var _parent_content_identity := ""
var _parent_generation := 0
var _child_a_candidate: Dictionary = {}
var _child_b_candidate: Dictionary = {}
var _retained_frames := 0
var _held_completion_frames := 0
var _stable_failure_frames := 0
var _stable_failure_signature := ""
var _scenario_evidence: Dictionary = {}
var _visibility_frames: Array[Dictionary] = []
var _visibility_switch_count := 0
var _last_visibility_generation := 0
var _last_parent_visibility_frame := -1
var _first_replacement_visibility_frame := -1
var _last_parent_drawn_frame := -1
var _first_replacement_drawn_frame := -1
var _last_parent_process_frame := -1
var _first_replacement_process_frame := -1
var _witness_pixel := Vector2i(-1, -1)
var _witness_stream_bin := -1
var _parent_retirement_submission_id := 0
var _held_parent_completion_ages: Dictionary = {}
var _held_parent_completion_observed := false
var _last_read_callback_frame := -1
var _last_read_release_after_frame := -1
var _baseline_transition_commit_count := 0
var _baseline_transition_completion_count := 0
var _baseline_transition_cancellation_count := 0
var _baseline_transition_failure_count := 0

func _ready() -> void:
	if (
		scenario != "delayed"
		and scenario != "failed"
		and scenario != "successful"
	):
		_fail("invalid_scenario", {"scenario": scenario})
		return
	if (
		_cache.set_workspace_budget_bytes(
			AUTH_WORKSPACE_BUDGET_BYTES
		) != OK
	):
		_fail("workspace_budget_rejected", {})
		return
	_add_reference(
		"tileset",
		OWNER_PARENT,
		[Vector3(0.0, 0.0, -6.0)],
		Vector3(0.2, 0.8, 0.2)
	)
	_add_reference(
		"tileset",
		OWNER_CHILD_A,
		[Vector3(0.0, 0.0, -3.0)],
		Vector3(0.9, 0.2, 0.2)
	)
	_add_reference(
		"tileset",
		OWNER_CHILD_B,
		[Vector3(0.0, 0.0, -3.5)],
		Vector3(0.2, 0.4, 0.9)
	)
	var supplied := _supply_cesium_selected_set(
		1,
		[OWNER_PARENT]
	)
	if supplied.has("reason"):
		_fail(
			String(supplied["reason"]),
			supplied.get("detail", {})
		)
		return
	_stage = "baseline"

func _advance_on_render_thread() -> Dictionary:
	match _stage:
		"baseline":
			return _advance_baseline()
		"preload_delayed_child":
			return _advance_preload_delayed_child()
		"configure_failed_child":
			return _advance_configure_failed_child()
		"configure_successful_retirement":
			return _advance_configure_successful_retirement()
		"delayed_transition":
			return _advance_delayed_transition()
		"failed_transition":
			return _advance_failed_transition()
		"successful_transition":
			return _advance_successful_transition()
		"successful_retirement":
			return _advance_successful_retirement()
		"retirement":
			return _advance_retirement()
		"shutdown":
			return _advance_shutdown()
	return {}

func _advance_baseline() -> Dictionary:
	var rendered := _render_current_set()
	if rendered.is_empty():
		return {}
	var committed = _cache.get_committed_view_state(AUTH_VIEW_ID)
	if (
		committed == null
		or committed.selection_generation != 1
		or not bool(
			(rendered.get("admission", {}) as Dictionary)
				.get("accepted", false)
		)
		or bool(
			rendered.get(
				"retained_previous_submission",
				true
			)
		)
	):
		return _error("baseline_not_committed", rendered)
	var active := _active_set()
	var active_error := _validate_active_set(
		active,
		[OWNER_PARENT],
		1
	)
	if not active_error.is_empty():
		return active_error
	_parent_page_id = int(
		(active["active_references"][0] as Dictionary).get(
			"page_id",
			0
		)
	)
	var baseline_oracle := _record_visibility_oracle(
		rendered,
		[_parent_page_id],
		1,
		"baseline"
	)
	if not baseline_oracle.is_empty():
		return baseline_oracle
	var candidates: Array = _registry.get_resident_page_candidates()
	if (
		candidates.size() != 3
		or int((candidates[0] as Dictionary)["page_id"])
			!= _parent_page_id
	):
		return _error(
			"candidate_registration_order",
			{
				"parent_page_id": _parent_page_id,
				"candidates": candidates
			}
		)
	_child_a_candidate = (
		(candidates[1] as Dictionary).duplicate(true)
	)
	_child_b_candidate = (
		(candidates[2] as Dictionary).duplicate(true)
	)
	var parent_table: Array = (
		_cache.get_residency_snapshot().get("page_table", [])
	)
	if parent_table.size() != 1:
		return _error(
			"baseline_parent_residency_shape",
			{"page_table": parent_table}
		)
	_parent_content_identity = String(
		(parent_table[0] as Dictionary).get(
			"content_identity",
			""
		)
	)
	_parent_generation = int(
		(parent_table[0] as Dictionary).get("generation", 0)
	)
	if (
		_parent_content_identity.is_empty()
		or _parent_generation <= 0
	):
		return _error(
			"baseline_parent_identity_missing",
			parent_table[0]
		)
	var baseline_transition := _cache.get_transition_snapshot()
	if bool(baseline_transition.get("active", false)):
		return _error(
			"baseline_transition_not_settled",
			baseline_transition
		)
	_baseline_transition_commit_count = int(
		baseline_transition.get("commit_count", 0)
	)
	_baseline_transition_completion_count = int(
		baseline_transition.get("completion_count", 0)
	)
	_baseline_transition_cancellation_count = int(
		baseline_transition.get("cancellation_count", 0)
	)
	_baseline_transition_failure_count = int(
		baseline_transition.get("failure_count", 0)
	)
	_baseline_evidence = {
		"parent_page_id": _parent_page_id,
		"parent_content_identity": _parent_content_identity,
		"parent_generation": _parent_generation,
		"child_a_page_id": int(_child_a_candidate["page_id"]),
		"child_b_page_id": int(_child_b_candidate["page_id"]),
		"transition": baseline_transition.duplicate(true),
		"native": (
			_cache.get_residency_snapshot()
				.get("native_snapshot", {}) as Dictionary
		).duplicate(true)
	}
	return {"baseline_ready": true}

func _advance_preload_delayed_child() -> Dictionary:
	var preload_error := _cache.ensure_resident_pages([
		_child_a_candidate
	])
	if preload_error == ERR_BUSY:
		return {}
	if preload_error != OK:
		return _error(
			"delayed_child_preload_failed",
			_cache.get_last_error()
		)
	var native: Object = _native_runtime()
	if native == null:
		return _error("native_runtime_missing", {})
	var configured: Dictionary = native.call(
		&"configure_completion_delay_for_test",
		REPLACEMENT_DELAY_FRAMES
	)
	if not bool(configured.get("accepted", false)):
		return _error(
			"completion_delay_configuration_failed",
			configured
		)
	return {"supply_replacement": true}

func _advance_configure_failed_child() -> Dictionary:
	var native: Object = _native_runtime()
	if native == null:
		return _error("native_runtime_missing", {})
	var configured: Dictionary = native.call(
		&"configure_upload_failure_for_test",
		String(_child_b_candidate["content_identity"]),
		1
	)
	if not bool(configured.get("accepted", false)):
		return _error(
			"upload_failure_configuration_failed",
			configured
		)
	return {"supply_replacement": true}

func _advance_configure_successful_retirement() -> Dictionary:
	var native: Object = _native_runtime()
	if native == null:
		return _error("native_runtime_missing", {})
	var configured: Dictionary = native.call(
		&"configure_retirement_completion_delay_for_test",
		RETIREMENT_DELAY_FRAMES
	)
	if not bool(configured.get("accepted", false)):
		return _error(
			"retirement_delay_configuration_failed",
			configured
		)
	# This tick used to configure the hook and return without rendering, which
	# left exactly one drawn frame of the successful scenario unobserved by the
	# oracle. Godot draws a frame here regardless, so the parent is captured
	# like any other frame and the oracle covers every drawn frame in the
	# scenario rather than every stage-machine tick.
	if scenario == "successful":
		var rendered := _render_current_set()
		if rendered.is_empty():
			return _error(
				"configure_stage_empty_region_frame",
				_cache.get_residency_snapshot()
			)
		var oracle_error := _record_visibility_oracle(
			rendered,
			[_parent_page_id],
			1,
			"configure"
		)
		if not oracle_error.is_empty():
			return oracle_error
	return {"supply_replacement": true}

func _advance_successful_transition() -> Dictionary:
	var rendered := _render_current_set()
	if rendered.is_empty():
		return _error(
			"successful_switch_empty_region_frame",
			_cache.get_residency_snapshot()
		)
	var committed = _cache.get_committed_view_state(AUTH_VIEW_ID)
	if committed == null:
		return _error(
			"successful_transition_committed_state_missing",
			_cache.get_residency_snapshot()
		)
	if committed.selection_generation == 1:
		if not bool(
			rendered.get(
				"retained_previous_submission",
				false
			)
		):
			return _error(
				"successful_transition_parent_not_retained",
				rendered
			)
		var retained_oracle_error := (
			_record_visibility_oracle(
				rendered,
				[_parent_page_id],
				1,
				"replacement_upload"
			)
		)
		if not retained_oracle_error.is_empty():
			return retained_oracle_error
		_retained_frames += 1
		return {}
	if committed.selection_generation != 2:
		return _error(
			"successful_transition_generation_jump",
			{
				"generation":
					committed.selection_generation,
				"rendered": rendered
			}
		)
	var child_page_ids := [
		int(_child_a_candidate["page_id"]),
		int(_child_b_candidate["page_id"])
	]
	var oracle_error := _record_visibility_oracle(
		rendered,
		child_page_ids,
		2,
		"switch"
	)
	if not oracle_error.is_empty():
		return oracle_error
	if (
		bool(
			rendered.get(
				"retained_previous_submission",
				true
			)
		)
		or not bool(
			(rendered.get("admission", {}) as Dictionary)
				.get("accepted", false)
		)
	):
		return _error(
			"successful_replacement_not_committed",
			rendered
		)
	var transition := _cache.get_transition_snapshot()
	var residency := _cache.get_residency_snapshot()
	var retiring_pages: Array = residency.get(
		"retiring_pages",
		[]
	)
	if (
		not bool(transition.get("active", false))
		or String(
			(transition.get("current", {}) as Dictionary)
				.get("stage", "")
		) != "post_switch"
		or int(transition.get("commit_count", -1))
			!= _baseline_transition_commit_count + 1
		or int(transition.get("completion_count", -1))
			!= _baseline_transition_completion_count
		or int(transition.get("cancellation_count", -1))
			!= _baseline_transition_cancellation_count
		or int(residency.get("retiring_page_count", -1)) != 1
		or retiring_pages.size() != 1
	):
		return _error(
			"successful_post_switch_state",
			{
				"transition": transition,
				"residency": residency
			}
		)
	var retiring: Dictionary = retiring_pages[0]
	_parent_retirement_submission_id = int(
		retiring.get("submission_id", 0)
	)
	if (
		_parent_retirement_submission_id <= 0
		or String(retiring.get("content_identity", ""))
			!= _parent_content_identity
		or int(retiring.get("generation", 0))
			!= _parent_generation
	):
		return _error(
			"parent_retirement_identity_mismatch",
			retiring
		)
	_stage = "successful_retirement"
	return {}

func _advance_successful_retirement() -> Dictionary:
	var rendered := _render_current_set()
	if rendered.is_empty():
		return _error(
			"successful_retirement_empty_region_frame",
			_cache.get_residency_snapshot()
		)
	var child_page_ids := [
		int(_child_a_candidate["page_id"]),
		int(_child_b_candidate["page_id"])
	]
	var oracle_error := _record_visibility_oracle(
		rendered,
		child_page_ids,
		2,
		"retirement"
	)
	if not oracle_error.is_empty():
		return oracle_error
	var native: Object = _native_runtime()
	if native == null:
		return _error("native_runtime_missing", {})
	var before_pump: Dictionary = native.call(&"snapshot")
	var held_error := _validate_held_parent_completion(
		before_pump
	)
	if not held_error.is_empty():
		return held_error
	var pumped: Dictionary = native.call(
		&"pump_completion_delay_for_test"
	)
	if not bool(pumped.get("accepted", false)):
		return _error(
			"successful_retirement_delay_pump_failed",
			pumped
		)
	_cache.poll_native_runtime()
	var transition := _cache.get_transition_snapshot()
	if bool(transition.get("active", false)):
		return {}
	var settled := (
		transition.get("last", {}) as Dictionary
	).duplicate(true)
	var residency := _cache.get_residency_snapshot()
	var native_snapshot: Dictionary = residency.get(
		"native_snapshot",
		{}
	)
	for required_age in range(1, RETIREMENT_DELAY_FRAMES + 1):
		if not _held_parent_completion_ages.has(required_age):
			return _error(
				"missing_parent_completion_hold_age",
				{
					"required_age": required_age,
					"held_ages":
						_held_parent_completion_ages,
					"native": native_snapshot
				}
			)
	# Every observed drawn frame must be contiguous with the previous one.
	# Without this the oracle could skip a drawn frame and still report a clean
	# switch, which is exactly the hole a pure configuration tick used to leave.
	# A gap here means some rendered frame went unexamined.
	var drawn_gaps: Array[Dictionary] = []
	for index in range(1, _visibility_frames.size()):
		var previous_drawn := int(
			_visibility_frames[index - 1]["drawn_frame"]
		)
		var current_drawn := int(
			_visibility_frames[index]["drawn_frame"]
		)
		if current_drawn != previous_drawn + 1:
			drawn_gaps.push_back({
				"after_capture_index": index - 1,
				"previous_drawn_frame": previous_drawn,
				"next_drawn_frame": current_drawn
			})
	if not drawn_gaps.is_empty():
		return _error("unobserved_drawn_frames", {
			"gaps": drawn_gaps,
			"frames": _visibility_frames
		})
	if (
		not _held_parent_completion_observed
		or _visibility_switch_count != 1
		or _first_replacement_visibility_frame
			!= _last_parent_visibility_frame + 1
		or _first_replacement_drawn_frame
			!= _last_parent_drawn_frame + 1
		or _first_replacement_process_frame
			!= _last_parent_process_frame + 1
		or int(transition.get("commit_count", -1))
			!= _baseline_transition_commit_count + 1
		or int(transition.get("completion_count", -1))
			!= _baseline_transition_completion_count + 1
		or int(transition.get("cancellation_count", -1))
			!= _baseline_transition_cancellation_count
		or String(settled.get("stage", "")) != "settled"
		or int(residency.get("retiring_page_count", -1)) != 0
		or not (
			residency.get("retiring_pages", []) as Array
		).is_empty()
		or int(
			native_snapshot.get(
				"physical_retiring_page_count",
				-1
			)
		) != 0
		or int(
			native_snapshot.get(
				"test_held_completion_proofs",
				-1
			)
		) != 0
	):
		return _error(
			"successful_retirement_not_settled",
			{
				"transition": transition,
				"residency": residency,
				"visibility_switch_count":
					_visibility_switch_count,
				"last_parent_frame":
					_last_parent_visibility_frame,
				"first_replacement_frame":
					_first_replacement_visibility_frame,
				"held_ages":
					_held_parent_completion_ages
			}
		)
	_scenario_evidence = {
		"scenario": scenario,
		"visibility_oracle": {
			"frame_count": _visibility_frames.size(),
			"switch_count": _visibility_switch_count,
			"empty_region_frames": 0,
			"partial_or_mixed_frames": 0,
			"unobserved_drawn_frames": 0,
			"drawn_frames_contiguous": true,
			"last_parent_frame":
				_last_parent_visibility_frame,
			"first_replacement_frame":
				_first_replacement_visibility_frame,
			"last_parent_drawn_frame":
				_last_parent_drawn_frame,
			"first_replacement_drawn_frame":
				_first_replacement_drawn_frame,
			"last_parent_process_frame":
				_last_parent_process_frame,
			"first_replacement_process_frame":
				_first_replacement_process_frame,
			"witness_pixel": [
				_witness_pixel.x,
				_witness_pixel.y
			],
			"witness_stream_bin": _witness_stream_bin,
			"frames": _visibility_frames
		},
		"parent_retirement": {
			"content_identity": _parent_content_identity,
			"generation": _parent_generation,
			"submission_id":
				_parent_retirement_submission_id,
			"proof_purpose": "page_retirement",
			"completion_callback_frame":
				_last_read_callback_frame,
			"completion_release_after_frame":
				_last_read_release_after_frame,
			"configured_delay_frames": RETIREMENT_DELAY_FRAMES,
			"held_completion_ages":
				_held_parent_completion_ages.keys()
		},
		"settled_transition": {
			"stage": String(settled.get("stage", "")),
			"identity": String(
				settled.get("identity", "")
			),
			"selection_generation": int(
				settled.get("selection_generation", -1)
			),
			"retirement_submission_count": 1,
			"retirement_keys_remaining": (
				settled.get(
					"retirement_keys",
					{}
				) as Dictionary
			).size()
		},
		"settled_residency": {
			"page_count": int(
				residency.get("page_count", -1)
			),
			"ready_page_count": int(
				residency.get("ready_page_count", -1)
			),
			"retiring_page_count": int(
				residency.get("retiring_page_count", -1)
			),
			"native_page_count": int(
				native_snapshot.get("page_count", -1)
			),
			"native_physical_retiring_page_count": int(
				native_snapshot.get(
					"physical_retiring_page_count",
					-1
				)
			),
			"native_pending_completion_proofs": int(
				native_snapshot.get(
					"pending_completion_proofs",
					-1
				)
			)
		}
	}
	_cache.shutdown()
	_stage = "shutdown"
	return {}

func _validate_held_parent_completion(
	native_snapshot: Dictionary
) -> Dictionary:
	var held_count := int(
		native_snapshot.get(
			"test_held_completion_proofs",
			0
		)
	)
	if held_count == 0:
		return {}
	var held_entries: Array = native_snapshot.get(
		"test_held_completion_entries",
		[]
	)
	if held_count != 1 or held_entries.size() != 1:
		return _error(
			"held_parent_completion_shape",
			native_snapshot
		)
	var held: Dictionary = held_entries[0]
	var callback_frame := int(
		held.get("callback_frame", -1)
	)
	var release_after_frame := int(
		held.get("release_after_frame", -1)
	)
	var current_frame := int(Engine.get_frames_drawn())
	var age := current_frame - callback_frame
	var residency := _cache.get_residency_snapshot()
	var retiring_pages: Array = residency.get(
		"retiring_pages",
		[]
	)
	if (
		int(held.get("submission_id", 0))
			!= _parent_retirement_submission_id
		or String(held.get("purpose", ""))
			!= "page_retirement"
		or String(held.get("content_identity", ""))
			!= _parent_content_identity
		or int(held.get("generation", 0))
			!= _parent_generation
		or int(held.get("expected_bytes", 0)) != 4
		or callback_frame < 0
		or release_after_frame - callback_frame
			!= RETIREMENT_DELAY_FRAMES
		or age < 0
		or age > RETIREMENT_DELAY_FRAMES + 1
		or int(
			native_snapshot.get(
				"physical_retiring_page_count",
				-1
			)
		) != 1
		or int(
			native_snapshot.get(
				"pending_completion_proofs",
				-1
			)
		) != 1
		or int(
			native_snapshot.get("quarantined_pages", -1)
		) != 1
		or int(residency.get("retiring_page_count", -1)) != 1
		or retiring_pages.size() != 1
		or int(
			(retiring_pages[0] as Dictionary).get(
				"submission_id",
				0
			)
		) != _parent_retirement_submission_id
	):
		return _error(
			"parent_released_before_last_read_completion",
			{
				"held": held,
				"current_frame": current_frame,
				"age": age,
				"native": native_snapshot,
				"residency": residency
			}
		)
	_held_parent_completion_observed = true
	_last_read_callback_frame = callback_frame
	_last_read_release_after_frame = release_after_frame
	if age > 0 and age <= RETIREMENT_DELAY_FRAMES:
		_held_parent_completion_ages[age] = true
	return {}

func _record_visibility_oracle(
	rendered: Dictionary,
	expected_page_ids: Array,
	expected_generation: int,
	phase: String
) -> Dictionary:
	var committed = _cache.get_committed_view_state(
		AUTH_VIEW_ID
	)
	if (
		committed == null
		or committed.selection_generation
			!= expected_generation
	):
		return _error(
			"visibility_committed_generation",
			{
				"phase": phase,
				"expected_generation":
					expected_generation,
				"actual_generation": (
					-1
					if committed == null
					else committed.selection_generation
				)
			}
		)
	var stream: Dictionary = _cache.collect_stream(committed)
	var observed_pages := _stream_page_ids(stream)
	var expected_pages: Dictionary = {}
	for page_id: Variant in expected_page_ids:
		expected_pages[int(page_id)] = true
	var admission: Dictionary = rendered.get("admission", {})
	var color_texture: RID = rendered.get(
		"color_alpha_texture",
		RID()
	)
	var depth_texture: RID = rendered.get(
		"depth_texture",
		RID()
	)
	if (
		observed_pages != expected_pages
		or expected_pages.is_empty()
		or int(stream.get("requested_pairs", 0)) <= 0
		or int(stream.get("admitted_pairs", -1))
			!= int(stream.get("requested_pairs", -2))
		or int(stream.get("emitted_pairs", -1))
			!= int(stream.get("admitted_pairs", -2))
		or int(stream.get("dropped_pairs", -1)) != 0
		or int(stream.get("flags", -1)) != 0
		or (
			not bool(admission.get("accepted", false))
			and not bool(
				rendered.get(
					"retained_previous_submission",
					false
				)
			)
		)
		or not color_texture.is_valid()
		or not depth_texture.is_valid()
	):
		return _error(
			"visibility_stream_hole_or_partial_set",
			{
				"phase": phase,
				"expected_pages": expected_pages,
				"stream": stream,
				"admission": admission
			}
		)
	var texture_sample := _texture_visibility_sample(
		color_texture
	)
	if not bool(texture_sample.get("valid", false)):
		return _error(
			"visibility_texture_hole",
			{
				"phase": phase,
				"sample": texture_sample
			}
		)
	if _witness_pixel.x < 0:
		var maximum_pixel: Array = texture_sample.get(
			"maximum_alpha_pixel",
			[]
		)
		if maximum_pixel.size() != 2:
			return _error(
				"visibility_witness_pixel_missing",
				texture_sample
			)
		_witness_pixel = Vector2i(
			int(maximum_pixel[0]),
			int(maximum_pixel[1])
		)
		var grid_result := PagedCapacity.checked_bin_grid(
			AUTH_TEXTURE_SIZE
		)
		if not bool(grid_result.get("valid", false)):
			return _error(
				"visibility_grid_invalid",
				grid_result
			)
		var grid: Vector2i = grid_result["grid"]
		_witness_stream_bin = int(
			(_witness_pixel.y / PagedCapacity.TILE_SIZE)
				* grid.x
			+ (_witness_pixel.x / PagedCapacity.TILE_SIZE)
		)
		texture_sample = _texture_visibility_sample(
			color_texture
		)
	var stream_bins := _stream_bin_ids(stream)
	if (
		float(
			texture_sample.get("witness_alpha", 0.0)
		) <= VISIBILITY_ALPHA_THRESHOLD
		or not stream_bins.has(_witness_stream_bin)
	):
		return _error(
			"visibility_witness_region_empty",
			{
				"phase": phase,
				"witness_pixel": _witness_pixel,
				"witness_stream_bin":
					_witness_stream_bin,
				"stream_bins": stream_bins,
				"sample": texture_sample
			}
		)
	var capture_index := _visibility_frames.size()
	if (
		_last_visibility_generation != 0
		and _last_visibility_generation
			!= expected_generation
	):
		if (
			_last_visibility_generation != 1
			or expected_generation != 2
		):
			return _error(
				"visibility_generation_jump",
				{
					"previous":
						_last_visibility_generation,
					"current": expected_generation
				}
			)
		_visibility_switch_count += 1
		_first_replacement_visibility_frame = capture_index
		_first_replacement_drawn_frame = int(
			Engine.get_frames_drawn()
		)
		_first_replacement_process_frame = _frame_count
	if expected_generation == 1:
		_last_parent_visibility_frame = capture_index
		_last_parent_drawn_frame = int(
			Engine.get_frames_drawn()
		)
		_last_parent_process_frame = _frame_count
	elif (
		expected_generation == 2
		and _first_replacement_visibility_frame < 0
	):
		_first_replacement_visibility_frame = capture_index
		_first_replacement_drawn_frame = int(
			Engine.get_frames_drawn()
		)
		_first_replacement_process_frame = _frame_count
	_last_visibility_generation = expected_generation
	var page_ids: Array = observed_pages.keys()
	page_ids.sort()
	_visibility_frames.push_back({
		"capture_index": capture_index,
		"process_frame": _frame_count,
		"drawn_frame": int(Engine.get_frames_drawn()),
		"phase": phase,
		"selection_generation": expected_generation,
		"page_ids": page_ids,
		"requested_pairs":
			int(stream.get("requested_pairs", -1)),
		"emitted_pairs":
			int(stream.get("emitted_pairs", -1)),
		"nonzero_alpha_pixels":
			int(
				texture_sample.get(
					"nonzero_alpha_pixels",
					-1
				)
			),
		"maximum_alpha":
			float(texture_sample.get("maximum_alpha", 0.0)),
		"witness_alpha":
			float(texture_sample.get("witness_alpha", 0.0)),
		"retained_previous_submission":
			bool(
				rendered.get(
					"retained_previous_submission",
					false
				)
			)
	})
	return {}

func _texture_visibility_sample(
	color_texture: RID
) -> Dictionary:
	var device := RenderingServer.get_rendering_device()
	if device == null or not color_texture.is_valid():
		return {
			"valid": false,
			"reason": "rendering_device_or_texture_missing"
		}
	var bytes: PackedByteArray = device.texture_get_data(
		color_texture,
		0
	)
	var expected_bytes := (
		AUTH_TEXTURE_SIZE.x
		* AUTH_TEXTURE_SIZE.y
		* 4
		* 2
	)
	if bytes.size() != expected_bytes:
		return {
			"valid": false,
			"reason": "texture_readback_size",
			"expected_bytes": expected_bytes,
			"actual_bytes": bytes.size()
		}
	var maximum_alpha := -INF
	var maximum_index := -1
	var nonzero_alpha_pixels := 0
	for pixel_index in (
		AUTH_TEXTURE_SIZE.x * AUTH_TEXTURE_SIZE.y
	):
		var alpha := bytes.decode_half(
			pixel_index * 8 + 6
		)
		if not is_finite(alpha):
			return {
				"valid": false,
				"reason": "nonfinite_texture_alpha",
				"pixel_index": pixel_index,
				"alpha": alpha
			}
		if alpha > maximum_alpha:
			maximum_alpha = alpha
			maximum_index = pixel_index
		if alpha > VISIBILITY_ALPHA_THRESHOLD:
			nonzero_alpha_pixels += 1
	var witness_pixel := _witness_pixel
	if witness_pixel.x < 0 and maximum_index >= 0:
		witness_pixel = Vector2i(
			maximum_index % AUTH_TEXTURE_SIZE.x,
			int(maximum_index / AUTH_TEXTURE_SIZE.x)
		)
	var witness_alpha := 0.0
	if (
		witness_pixel.x >= 0
		and witness_pixel.x < AUTH_TEXTURE_SIZE.x
		and witness_pixel.y >= 0
		and witness_pixel.y < AUTH_TEXTURE_SIZE.y
	):
		var witness_index := (
			witness_pixel.y * AUTH_TEXTURE_SIZE.x
			+ witness_pixel.x
		)
		witness_alpha = bytes.decode_half(
			witness_index * 8 + 6
		)
	return {
		"valid": (
			nonzero_alpha_pixels > 0
			and maximum_alpha > VISIBILITY_ALPHA_THRESHOLD
			and witness_alpha > VISIBILITY_ALPHA_THRESHOLD
		),
		"maximum_alpha": maximum_alpha,
		"maximum_alpha_pixel": [
			maximum_index % AUTH_TEXTURE_SIZE.x,
			int(maximum_index / AUTH_TEXTURE_SIZE.x)
		],
		"nonzero_alpha_pixels": nonzero_alpha_pixels,
		"witness_alpha": witness_alpha
	}

func _stream_bin_ids(stream: Dictionary) -> Dictionary:
	var bins: Dictionary = {}
	for entry: Dictionary in stream.get("entries", []):
		bins[int(entry.get("screen_bin_id", -1))] = true
	return bins

func _advance_delayed_transition() -> Dictionary:
	var native: Object = _native_runtime()
	if native == null:
		return _error("native_runtime_missing", {})
	var pumped: Dictionary = native.call(
		&"pump_completion_delay_for_test"
	)
	if not bool(pumped.get("accepted", false)):
		return _error("completion_delay_pump_failed", pumped)
	var rendered := _render_current_set()
	if rendered.is_empty():
		return _error(
			"delayed_empty_region_frame",
			_cache.get_residency_snapshot()
		)
	var committed = _cache.get_committed_view_state(AUTH_VIEW_ID)
	if committed == null:
		return _error(
			"delayed_usable_parent_missing",
			_cache.get_transition_snapshot()
		)
	var native_snapshot: Dictionary = native.call(&"snapshot")
	if int(native_snapshot.get("test_held_completion_proofs", 0)) > 0:
		_held_completion_frames += 1
	if committed.selection_generation == 1:
		var retained_error := _validate_parent_retained(
			rendered,
			"delayed"
		)
		if not retained_error.is_empty():
			return retained_error
		_retained_frames += 1
		return {}
	if committed.selection_generation != 2:
		return _error(
			"delayed_unexpected_generation",
			{"generation": committed.selection_generation}
		)
	if (
		bool(
			rendered.get(
				"retained_previous_submission",
				true
			)
		)
		or not bool(
			(rendered.get("admission", {}) as Dictionary)
				.get("accepted", false)
		)
		or _retained_frames < REPLACEMENT_DELAY_FRAMES
		or _held_completion_frames <= 0
	):
		return _error(
			"delayed_replacement_not_atomic",
			{
				"rendered": rendered,
				"retained_frames": _retained_frames,
				"held_completion_frames":
					_held_completion_frames,
				"native": native_snapshot
			}
		)
	_scenario_evidence = {
		"scenario": scenario,
		"configured_delay_frames": REPLACEMENT_DELAY_FRAMES,
		"retained_parent_frames": _retained_frames,
		"held_completion_frames": _held_completion_frames,
		"replacement_generation":
			committed.selection_generation,
		"transition": _cache.get_transition_snapshot(),
		"native": native_snapshot
	}
	_stage = "retirement"
	return {}

func _advance_failed_transition() -> Dictionary:
	var rendered := _render_current_set()
	if rendered.is_empty():
		return _error(
			"failed_empty_region_frame",
			_cache.get_residency_snapshot()
		)
	var committed = _cache.get_committed_view_state(AUTH_VIEW_ID)
	if committed == null or committed.selection_generation != 1:
		return _error(
			"failed_parent_withdrawn",
			{
				"committed_generation": (
					-1
					if committed == null
					else committed.selection_generation
				),
				"rendered": rendered
			}
		)
	var retained_error := _validate_parent_retained(
		rendered,
		"failed"
	)
	if not retained_error.is_empty():
		return retained_error
	var transition := _cache.get_transition_snapshot()
	var stable_error := _cache.get_last_error()
	var residency := _cache.get_residency_snapshot()
	var native: Dictionary = residency.get("native_snapshot", {})
	if bool(transition.get("active", false)):
		var admission: Dictionary = rendered.get("admission", {})
		if (
			String(admission.get("error_id", ""))
				!= "GDGS_SELECTED_PAGES_PREPARING"
			or not bool(
				admission.get(
					"retained_previous_submission",
					false
				)
			)
			or int(transition.get("failure_count", 0)) != 0
			or int(transition.get("cancellation_count", 0)) != 0
			or int(native.get("test_upload_failure_injected", 0))
				> 1
			or int(native.get("test_upload_failure_remaining", -1))
				< 0
		):
			return _error(
				"failed_transition_preparing_invalid",
				{
					"rendered": rendered,
					"transition": transition,
					"native": native
				}
			)
		# Upload admission is intentionally paced. The configured failure page
		# may not be the one page admitted this frame, so the complete parent
		# must remain visible until that exact member reaches the native queue.
		_retained_frames += 1
		return {}
	if (
		int(transition.get("failure_count", 0))
			!= _baseline_transition_failure_count + 1
		or int(transition.get("cancellation_count", 0))
			!= _baseline_transition_cancellation_count + 1
		or String(stable_error.get("error_id", ""))
			!= "GDGS_TRANSITION_MEMBER_FAILED"
	):
		return _error(
			"failed_transition_not_stable",
			{
				"transition": transition,
				"stable_error": stable_error,
				"rendered": rendered
			}
		)
	var signature := JSON.stringify(stable_error)
	if (
		not _stable_failure_signature.is_empty()
		and signature != _stable_failure_signature
	):
		return _error(
			"stable_failure_signature_changed",
			{
				"first": _stable_failure_signature,
				"current": signature
			}
		)
	_stable_failure_signature = signature
	_stable_failure_frames += 1
	_retained_frames += 1
	if (
		int(native.get("test_upload_failure_injected", 0)) != 1
		or int(native.get("test_upload_failure_remaining", -1)) != 0
		or int(residency.get("page_count", -1)) != 1
		or int(
			(residency.get("page_table", [])[0] as Dictionary)
				.get("page_id", 0)
		) != _parent_page_id
	):
		return _error(
			"failed_candidate_not_atomic",
			residency
		)
	if (
		_stable_failure_frames
			< REQUIRED_STABLE_FAILURE_FRAMES
		or int(residency.get("retiring_page_count", -1)) != 0
	):
		return {}
	_scenario_evidence = {
		"scenario": scenario,
		"retained_parent_frames": _retained_frames,
		"stable_failure_frames": _stable_failure_frames,
		"stable_failure": stable_error,
		"transition": transition,
		"residency": residency
	}
	_cache.shutdown()
	_stage = "shutdown"
	return {}

func _advance_retirement() -> Dictionary:
	var native: Object = _native_runtime()
	if native == null:
		return _error("native_runtime_missing", {})
	var pumped: Dictionary = native.call(
		&"pump_completion_delay_for_test"
	)
	if not bool(pumped.get("accepted", false)):
		return _error("retirement_delay_pump_failed", pumped)
	_cache.poll_native_runtime()
	var transition := _cache.get_transition_snapshot()
	if bool(transition.get("active", false)):
		return {}
	_scenario_evidence["settled_transition"] = (
		transition.get("last", {}) as Dictionary
	).duplicate(true)
	_scenario_evidence["settled_residency"] = (
		_cache.get_residency_snapshot()
	)
	_cache.shutdown()
	_stage = "shutdown"
	return {}

func _advance_shutdown() -> Dictionary:
	var native: Object = _native_runtime()
	if (
		native != null
		and (
			scenario == "delayed"
			or scenario == "successful"
		)
	):
		var pumped: Dictionary = native.call(
			&"pump_completion_delay_for_test"
		)
		if not bool(pumped.get("accepted", false)):
			return _error("shutdown_delay_pump_failed", pumped)
	_cache.poll_native_runtime()
	var snapshot := _cache.get_residency_snapshot()
	var native_snapshot: Dictionary = snapshot.get(
		"native_snapshot",
		{}
	)
	if (
		String(native_snapshot.get("phase", "")) == "running"
		and String(
			_cache.get_last_error().get("error_id", "")
		) == "COMPLETION_PENDING"
	):
		# The test hook intentionally holds retirement completion proofs after
		# the first shutdown request. Pumping releases those proofs, but the
		# cache must be asked to resume its idempotent shutdown drain before the
		# native lifecycle can advance from running to destroyed.
		_cache.shutdown()
		snapshot = _cache.get_residency_snapshot()
		native_snapshot = snapshot.get("native_snapshot", {})
	if String(native_snapshot.get("phase", "")) != "destroyed":
		return {}
	if (
		not bool(native_snapshot.get("terminal_zero", false))
		or int(native_snapshot.get("page_count", -1)) != 0
		or int(native_snapshot.get("pending_completion_proofs", -1))
			!= 0
		or int(native_snapshot.get("test_held_completion_proofs", -1))
			!= 0
	):
		return _error("terminal_not_zero", snapshot)
	if scenario == "successful":
		_scenario_evidence["terminal"] = {
			"phase": String(
				native_snapshot.get("phase", "")
			),
			"terminal_zero": bool(
				native_snapshot.get(
					"terminal_zero",
					false
				)
			),
			"page_count": int(
				native_snapshot.get("page_count", -1)
			),
			"physical_resident_page_count": int(
				native_snapshot.get(
					"physical_resident_page_count",
					-1
				)
			),
			"physical_retiring_page_count": int(
				native_snapshot.get(
					"physical_retiring_page_count",
					-1
				)
			),
			"pending_completion_proofs": int(
				native_snapshot.get(
					"pending_completion_proofs",
					-1
				)
			),
			"transition_active": bool(
				native_snapshot.get(
					"transition_active",
					true
				)
			),
			"transition_admission_count": int(
				native_snapshot.get(
					"transition_admission_count",
					-1
				)
			),
			"transition_cancellation_count": int(
				native_snapshot.get(
					"transition_cancellation_count",
					-1
				)
			)
		}
	else:
		_scenario_evidence["terminal"] = native_snapshot
	_stage = "done"
	return {"result": _scenario_evidence}

func _validate_parent_retained(
	rendered: Dictionary,
	prefix: String
) -> Dictionary:
	if not bool(
		rendered.get("retained_previous_submission", false)
	):
		return _error(
			"%s_parent_not_retained" % prefix,
			rendered
		)
	var committed = _cache.get_committed_view_state(AUTH_VIEW_ID)
	var stream: Dictionary = _cache.collect_stream(committed)
	var observed_pages := _stream_page_ids(stream)
	if (
		observed_pages.size() != 1
		or not observed_pages.has(_parent_page_id)
	):
		return _error(
			"%s_partial_replacement" % prefix,
			{
				"parent_page_id": _parent_page_id,
				"stream": stream
			}
		)
	return {}

func _native_runtime():
	if not Engine.has_singleton(
		"GDSpatialGaussianRuntimeInternal"
	):
		return null
	return Engine.get_singleton(
		"GDSpatialGaussianRuntimeInternal"
	)

func _consume_render_step(outcome: Dictionary) -> void:
	_render_step_pending = false
	if outcome.has("reason"):
		_fail(
			String(outcome["reason"]),
			outcome.get("detail", {})
		)
		return
	if bool(outcome.get("baseline_ready", false)):
		if scenario == "delayed":
			_stage = "preload_delayed_child"
		elif scenario == "failed":
			_stage = "configure_failed_child"
		else:
			_stage = "configure_successful_retirement"
		return
	if bool(outcome.get("supply_replacement", false)):
		var supplied := _supply_cesium_selected_set(
			2,
			[OWNER_CHILD_A, OWNER_CHILD_B]
		)
		if supplied.has("reason"):
			_fail(
				String(supplied["reason"]),
				supplied.get("detail", {})
			)
			return
		if scenario == "delayed":
			_stage = "delayed_transition"
		elif scenario == "failed":
			_stage = "failed_transition"
		else:
			_stage = "successful_transition"
		return
	if outcome.has("result"):
		var result: Dictionary = outcome["result"]
		if scenario == "successful":
			result["baseline"] = {
				"parent_page_id": _parent_page_id,
				"parent_content_identity":
					_parent_content_identity,
				"parent_generation":
					_parent_generation,
				"child_a_page_id": int(
					_child_a_candidate["page_id"]
				),
				"child_b_page_id": int(
					_child_b_candidate["page_id"]
				)
			}
		else:
			result["baseline"] = _baseline_evidence
		print(
			(
				VISIBILITY_MARKER
				if scenario == "successful"
				else FALLBACK_MARKER
			),
			JSON.stringify(result)
		)
		get_tree().quit(0)

func _fail(reason: String, detail: Variant) -> void:
	push_error(
		"[gdspatial-gaussian-replacement-fallback] FAIL %s %s"
		% [reason, JSON.stringify(detail)]
	)
	get_tree().quit(1)
