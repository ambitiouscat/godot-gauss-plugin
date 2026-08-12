extends "res://paged_overlap_probe.gd"

const AUTH_VIEW_ID := "dg5b-paged-selection-authority-view"
const AUTH_VIEW_GENERATION := 1
const AUTH_TEXTURE_SIZE := Vector2i(64, 64)
const AUTH_WORKSPACE_BUDGET_BYTES := 18_320
const REQUIRED_REJECTION_FRAMES := 3

const OWNER_PARENT := "cesium-parent"
const OWNER_CHILD_A := "cesium-child-a"
const OWNER_CHILD_B := "cesium-child-b"
const OWNER_CHILD_C := "cesium-child-c"
const OWNER_CHILD_D := "cesium-child-d"
const OWNER_UNSELECTED_FALLBACK := "cesium-unselected-fallback"

var _authority_generation := 0
var _authority_supply_count := 0
var _authority_history: Array[Dictionary] = []
var _overflow_attempts: Array[Dictionary] = []
var _overflow_signature := ""
var _parent_pages: Dictionary = {}
var _later_evidence: Dictionary = {}
var _preloaded := false
var _render_camera_transform := Transform3D.IDENTITY
var _render_camera_world_position := Vector3.ZERO
var _bounded_progress_failure: Dictionary = {}
var _candidate_progress_observations: Array[Dictionary] = []
var _maximum_phase_units_per_call := 0
var _camera_shift_during_pending := false
var _stale_candidate_serial := 0
var _fallback_refresh_observed := false
var _candidate_restart_observed := false
var _shifted_camera_completion_observed := false

func _ready() -> void:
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
		Vector3(0.9, 0.5, 0.2)
	)
	_add_reference(
		"tileset",
		OWNER_CHILD_C,
		[Vector3(0.0, 0.0, -4.0)],
		Vector3(0.2, 0.5, 0.9)
	)
	_add_reference(
		"tileset",
		OWNER_CHILD_D,
		[Vector3(0.0, 0.0, -4.5)],
		Vector3(0.5, 0.2, 0.9)
	)
	# This physically resident lower-detail page is deliberately never in
	# any supplied set. A renderer-side fallback choice would expose its ID.
	_add_reference(
		"tileset",
		OWNER_UNSELECTED_FALLBACK,
		[Vector3(0.0, 0.0, -9.0)],
		Vector3(0.1, 0.1, 0.1)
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
			if not _preloaded:
				var preload_error := _cache.ensure_resident_pages(
					_registry.get_resident_page_candidates()
				)
				if preload_error == ERR_BUSY:
					return {}
				if preload_error != OK:
					return _error(
						"preload_failed",
						_cache.get_last_error()
					)
				_preloaded = true
			var rendered := _render_current_set()
			if rendered.is_empty():
				return {}
			var admission: Dictionary = rendered.get(
				"admission",
				{}
			)
			if (
				not bool(admission.get("accepted", false))
				or bool(
					rendered.get(
						"retained_previous_submission",
						true
					)
				)
			):
				return _error("baseline_not_admitted", rendered)
			var active := _active_set()
			var active_error := _validate_active_set(
				active,
				[OWNER_PARENT],
				1
			)
			if not active_error.is_empty():
				return active_error
			var committed = _cache.get_committed_view_state(
				AUTH_VIEW_ID
			)
			var stream: Dictionary = _cache.collect_stream(committed)
			if (
				int(stream.get("requested_pairs", -1)) != 4
				or int(stream.get("admitted_pairs", -1)) != 4
				or int(stream.get("emitted_pairs", -1)) != 4
			):
				return _error("baseline_stream_invalid", stream)
			_parent_pages = _page_ids(active)
			if (
				_parent_pages.size() != 1
				or _stream_page_ids(stream) != _parent_pages
			):
				return _error(
					"baseline_page_identity",
					{
						"active": active,
						"stream": stream
					}
				)
			_baseline_evidence = {
				"active": _active_summary(active),
				"stream": _stream_summary(stream),
				"page_ids": _parent_pages.keys()
			}
			return {"supply_overflow": true}

		"overflow":
			var rendered := _render_current_set()
			if rendered.is_empty():
				return {}
			var admission: Dictionary = rendered.get(
				"admission",
				{}
			)
			if bool(admission.get("pending", false)):
				return {}
			var active := _active_set()
			var active_error := _validate_active_set(
				active,
				[
					OWNER_CHILD_A,
					OWNER_CHILD_B,
					OWNER_CHILD_C,
					OWNER_CHILD_D
				],
				2
			)
			if not active_error.is_empty():
				return active_error
			var committed = _cache.get_committed_view_state(
				AUTH_VIEW_ID
			)
			var retained_stream: Dictionary = (
				_cache.collect_stream(committed)
			)
			var outcome := {
				"status": String(admission.get("error_id", "")),
				"requested_pairs":
					int(admission.get("requested_pairs", -1)),
				"pair_capacity":
					int(admission.get("pair_capacity", -1)),
				"admitted_pairs":
					int(admission.get("admitted_pairs", -1)),
				"emitted_pairs":
					int(admission.get("emitted_pairs", -1)),
				"rejected_pairs":
					int(admission.get("rejected_pairs", -1)),
				"retained_previous_submission": bool(
					admission.get(
						"retained_previous_submission",
						false
					)
				),
				"selection_generation": _authority_generation
			}
			if (
				outcome["status"]
					!= "GDGS_PAIR_CAPACITY_EXCEEDED"
				or int(outcome["requested_pairs"]) != 16
				or int(outcome["pair_capacity"]) != 10
				or int(outcome["admitted_pairs"]) != 0
				or int(outcome["emitted_pairs"]) != 0
				or int(outcome["rejected_pairs"]) != 16
				or not bool(
					outcome["retained_previous_submission"]
				)
				or not bool(
					rendered.get(
						"retained_previous_submission",
						false
					)
				)
			):
				return _error(
					"unstable_overflow_outcome",
					{
						"outcome": outcome,
						"rendered": rendered
					}
				)
			if _stream_page_ids(retained_stream) != _parent_pages:
				return _error(
					"overflow_changed_usable_set",
					{
						"parent_pages": _parent_pages,
						"retained_stream": retained_stream
					}
				)
			var active_pages := _page_ids(active)
			if (
				active_pages.has(_parent_pages.keys()[0])
				or _stream_contains_owner_pages(
					retained_stream,
					active_pages
				)
			):
				return _error(
					"overflow_partially_published_candidate",
					{
						"active_pages": active_pages,
						"retained_stream": retained_stream
					}
				)
			var signature := JSON.stringify(outcome)
			if (
				not _overflow_signature.is_empty()
				and signature != _overflow_signature
			):
				return _error(
					"overflow_result_changed",
					{
						"first": _overflow_signature,
						"current": signature
					}
				)
			_overflow_signature = signature
			_overflow_attempts.push_back(outcome)
			if (
				_overflow_attempts.size()
					< REQUIRED_REJECTION_FRAMES
			):
				return {}
			return {"supply_later": true}

		"later":
			var rendered := _render_current_set()
			if not _bounded_progress_failure.is_empty():
				return _error(
					"candidate_progress_not_bounded",
					_bounded_progress_failure
				)
			if rendered.is_empty():
				return {}
			var admission: Dictionary = rendered.get(
				"admission",
				{}
			)
			if bool(admission.get("pending", false)):
				return {}
			if (
				not bool(admission.get("accepted", false))
				or bool(
					rendered.get(
						"retained_previous_submission",
						true
					)
				)
			):
				return _error(
					"later_selection_not_admitted",
					rendered
				)
			var active := _active_set()
			var active_error := _validate_active_set(
				active,
				[OWNER_CHILD_A, OWNER_CHILD_B],
				3
			)
			if not active_error.is_empty():
				return active_error
			var committed = _cache.get_committed_view_state(
				AUTH_VIEW_ID
			)
			_shifted_camera_completion_observed = (
				committed != null
				and committed.last_complete_camera_valid
				and committed.last_complete_camera_view
					== Projection(
						_render_camera_transform.affine_inverse()
					)
				and committed.last_complete_camera_world_position
					== _render_camera_world_position
			)
			if (
				not _camera_shift_during_pending
				or _stale_candidate_serial <= 0
				or not _fallback_refresh_observed
				or not _candidate_restart_observed
				or not _shifted_camera_completion_observed
				or _maximum_phase_units_per_call > 1
			):
				return _error(
					"camera_stale_candidate_contract",
					_camera_candidate_evidence()
				)
			var stream: Dictionary = _cache.collect_stream(committed)
			var later_pages := _page_ids(active)
			if (
				int(stream.get("requested_pairs", -1)) != 8
				or int(stream.get("admitted_pairs", -1)) != 8
				or int(stream.get("emitted_pairs", -1)) != 8
				or _stream_page_ids(stream) != later_pages
				or _stream_page_ids(stream) == _parent_pages
			):
				return _error(
					"later_selection_stream_invalid",
					{
						"active": active,
						"stream": stream,
						"parent_pages": _parent_pages
					}
				)
			_later_evidence = {
				"active": _active_summary(active),
				"stream": _stream_summary(stream),
				"page_ids": later_pages.keys()
			}
			_stage = "transition_retirement"
			return {"replacement_committed": true}

		"transition_retirement":
			_cache.poll_native_runtime()
			var transition: Dictionary = (
				_cache.get_transition_snapshot()
			)
			if bool(transition.get("active", true)):
				return {}
			_cache.shutdown()
			_stage = "shutdown"
			return {"shutdown_started": true}

		"shutdown":
			_cache.poll_native_runtime()
			var snapshot: Dictionary = _cache.get_residency_snapshot()
			var native: Dictionary = snapshot.get(
				"native_snapshot",
				{}
			)
			if String(native.get("phase", "")) != "destroyed":
				return {}
			if (
				not bool(native.get("terminal_zero", false))
				or int(native.get("active_pages", -1)) != 0
				or int(native.get("quarantined_pages", -1)) != 0
				or int(
					native.get(
						"physical_resident_page_count",
						-1
					)
				) != 0
			):
				return _error(
					"terminal_not_zero",
					snapshot
				)
			_stage = "done"
			return {
				"result": {
					"baseline": _baseline_evidence,
					"overflow_attempts": _overflow_attempts,
					"later": _later_evidence,
					"camera_stale_candidate":
						_camera_candidate_evidence(),
					"selection_history": _authority_history,
					"authority_supply_count":
						_authority_supply_count,
					"renderer_lod_choice_count": 0,
					"final": native
				}
			}
	return {}

func _render_current_set() -> Dictionary:
	var rendered := _render_once()
	if (
		_stage == "later"
		and not _camera_shift_during_pending
	):
		var candidate := _candidate_snapshot(
			_cache.get_residency_snapshot()
		)
		if bool(candidate.get("group_readback_pending", false)):
			_stale_candidate_serial = int(
				candidate.get("build_group_serial", 0)
			)
			_render_camera_transform = Transform3D(
				Basis.IDENTITY,
				Vector3(0.125, 0.0, 0.0)
			)
			_render_camera_world_position = Vector3(
				0.125,
				0.0,
				0.0
			)
			_camera_shift_during_pending = true
			rendered = _render_once()
			var admission: Dictionary = rendered.get(
				"admission",
				{}
			)
			_fallback_refresh_observed = bool(
				admission.get(
					"retained_render_refreshed",
					false
				)
			)
	return rendered

func _render_once() -> Dictionary:
	var before := _candidate_snapshot(
		_cache.get_residency_snapshot()
	)
	var rendered := _renderer.render_for_compositor(
		_cache,
		_registry,
		AUTH_TEXTURE_SIZE,
		_render_camera_transform,
		_projection,
		_render_camera_world_position,
		AUTH_VIEW_ID,
		AUTH_VIEW_GENERATION,
		0.5
	)
	var after := _candidate_snapshot(
		_cache.get_residency_snapshot()
	)
	_observe_candidate_progress(before, after)
	return rendered

func _candidate_snapshot(snapshot: Dictionary) -> Dictionary:
	for candidate_value: Variant in snapshot.get(
		"candidate_views",
		[]
	):
		if not candidate_value is Dictionary:
			continue
		var candidate: Dictionary = candidate_value
		if String(candidate.get("view_identity", "")) == AUTH_VIEW_ID:
			return candidate.duplicate(true)
	return {}

func _observe_candidate_progress(
	before: Dictionary,
	after: Dictionary
) -> void:
	if _bounded_progress_failure.is_empty():
		var before_serial := int(
			before.get("build_group_serial", 0)
		)
		var after_serial := int(
			after.get("build_group_serial", 0)
		)
		if (
			before_serial > 0
			and before_serial == after_serial
		):
			var phase_delta := (
				int(after.get("completed_phase_units", 0))
				- int(before.get("completed_phase_units", 0))
			)
			_maximum_phase_units_per_call = maxi(
				_maximum_phase_units_per_call,
				phase_delta
			)
			if phase_delta < 0 or phase_delta > 1:
				_bounded_progress_failure = {
					"phase_delta": phase_delta,
					"before": before,
					"after": after
				}
	if int(after.get("restart_count", 0)) > 0:
		_candidate_restart_observed = true
	if not before.is_empty() or not after.is_empty():
		_candidate_progress_observations.push_back({
			"before": before,
			"after": after
		})

func _camera_candidate_evidence() -> Dictionary:
	return {
		"camera_shift_during_pending":
			_camera_shift_during_pending,
		"stale_candidate_serial": _stale_candidate_serial,
		"fallback_refresh_observed":
			_fallback_refresh_observed,
		"candidate_restart_observed":
			_candidate_restart_observed,
		"shifted_camera_completion_observed":
			_shifted_camera_completion_observed,
		"maximum_phase_units_per_call":
			_maximum_phase_units_per_call,
		"progress_observations":
			_candidate_progress_observations
	}

func _active_set() -> Dictionary:
	return _registry.build_active_reference_list(
		AUTH_VIEW_ID,
		AUTH_VIEW_GENERATION
	)

func _supply_cesium_selected_set(
	generation: int,
	owners: Array[String]
) -> Dictionary:
	if generation <= _authority_generation or owners.is_empty():
		return _error(
			"invalid_cesium_selection_generation",
			{
				"current": _authority_generation,
				"incoming": generation,
				"owners": owners
			}
		)
	var owner_set: Dictionary = {}
	for owner: String in owners:
		if owner_set.has(owner):
			return _error(
				"duplicate_cesium_selection_owner",
				{"owner": owner}
			)
		owner_set[owner] = true
	var known_owners: Dictionary = {}
	for node_value: Variant in _references:
		var node = node_value
		known_owners[node.owner_identity] = true
	if known_owners.size() != _references.size():
		return _error(
			"duplicate_registered_owner",
			known_owners
		)
	for owner: String in owners:
		if not known_owners.has(owner):
			return _error(
				"unknown_cesium_selection_owner",
				{"owner": owner}
			)
	for node_value: Variant in _references:
		var node = node_value
		node.selected = owner_set.has(node.owner_identity)
		node.selection_generation = generation
	var revision_before := _registry.get_revision()
	var dirty: Dictionary = _registry.mark_selection_dirty(
		_references[0]
	)
	if not bool(dirty.get("changed", false)):
		return _error("selection_dirty_rejected", dirty)
	_authority_generation = generation
	_authority_supply_count += 1
	_authority_history.push_back({
		"generation": generation,
		"owners": owners.duplicate(),
		"registry_revision_before": revision_before,
		"registry_revision_after": _registry.get_revision()
	})
	return {"accepted": true}

func _validate_active_set(
	active: Dictionary,
	expected_owners: Array[String],
	expected_generation: int
) -> Dictionary:
	if (
		not bool(active.get("accepted", false))
		or int(active.get("active_reference_count", -1))
			!= expected_owners.size()
		or int(active.get("tileset_reference_count", -1))
			!= expected_owners.size()
		or int(active.get("standalone_reference_count", -1)) != 0
	):
		return _error(
			"active_set_shape",
			{
				"expected_owners": expected_owners,
				"active": active
			}
		)
	var observed: Dictionary = {}
	for reference: Dictionary in active["active_references"]:
		var owner := String(reference["owner_identity"])
		if (
			observed.has(owner)
			or int(reference.get("selection_generation", -1))
				!= expected_generation
		):
			return _error(
				"active_set_generation",
				{
					"expected_generation":
						expected_generation,
					"reference": reference
				}
			)
		observed[owner] = true
	var expected: Dictionary = {}
	for owner: String in expected_owners:
		expected[owner] = true
	if observed != expected:
		return _error(
			"active_set_identity",
			{
				"expected": expected,
				"observed": observed
			}
		)
	if _authority_generation != expected_generation:
		return _error(
			"authority_generation_changed",
			{
				"expected": expected_generation,
				"actual": _authority_generation
			}
		)
	return {}

func _page_ids(active: Dictionary) -> Dictionary:
	var pages: Dictionary = {}
	for reference: Dictionary in active.get(
		"active_references",
		[]
	):
		pages[int(reference["page_id"])] = true
	return pages

func _stream_page_ids(stream: Dictionary) -> Dictionary:
	var pages: Dictionary = {}
	for entry: Dictionary in stream.get("entries", []):
		pages[int(entry["page_id"])] = true
	return pages

func _stream_contains_owner_pages(
	stream: Dictionary,
	owner_pages: Dictionary
) -> bool:
	for page_id: Variant in _stream_page_ids(stream):
		if owner_pages.has(page_id):
			return true
	return false

func _active_summary(active: Dictionary) -> Dictionary:
	var owners := PackedStringArray()
	var pages := PackedInt64Array()
	var generations := PackedInt64Array()
	for reference: Dictionary in active.get(
		"active_references",
		[]
	):
		owners.push_back(String(reference["owner_identity"]))
		pages.push_back(int(reference["page_id"]))
		generations.push_back(
			int(reference.get("selection_generation", 0))
		)
	return {
		"reference_count":
			int(active.get("active_reference_count", -1)),
		"owners": owners,
		"page_ids": pages,
		"selection_generations": generations,
		"registry_revision":
			int(active.get("registry_revision", -1))
	}

func _stream_summary(stream: Dictionary) -> Dictionary:
	return {
		"requested_pairs":
			int(stream.get("requested_pairs", -1)),
		"admitted_pairs":
			int(stream.get("admitted_pairs", -1)),
		"emitted_pairs":
			int(stream.get("emitted_pairs", -1)),
		"pair_capacity":
			int(stream.get("pair_capacity", -1)),
		"page_ids": _stream_page_ids(stream).keys()
	}

func _consume_render_step(outcome: Dictionary) -> void:
	_render_step_pending = false
	if outcome.has("reason"):
		_fail(
			String(outcome["reason"]),
			outcome.get("detail", {})
		)
		return
	if bool(outcome.get("supply_overflow", false)):
		var supplied := _supply_cesium_selected_set(
			2,
			[
				OWNER_CHILD_A,
				OWNER_CHILD_B,
				OWNER_CHILD_C,
				OWNER_CHILD_D
			]
		)
		if supplied.has("reason"):
			_fail(
				String(supplied["reason"]),
				supplied.get("detail", {})
			)
			return
		_stage = "overflow"
		return
	if bool(outcome.get("supply_later", false)):
		var supplied := _supply_cesium_selected_set(
			3,
			[OWNER_CHILD_A, OWNER_CHILD_B]
		)
		if supplied.has("reason"):
			_fail(
				String(supplied["reason"]),
				supplied.get("detail", {})
			)
			return
		_stage = "later"
		return
	if outcome.has("result"):
		var result: Dictionary = outcome["result"]
		if (
			int(result.get("authority_supply_count", -1)) != 3
			or (result.get("selection_history", []) as Array)
				.size() != 3
			or int(
				result.get(
					"renderer_lod_choice_count",
					-1
				)
			) != 0
		):
			_fail("authority_accounting", result)
			return
		print(
			"[gdspatial-gaussian-selection-authority] PASS ",
			JSON.stringify(result)
		)
		get_tree().quit(0)

func _fail(reason: String, detail: Variant) -> void:
	push_error(
		"[gdspatial-gaussian-selection-authority] FAIL %s %s" % [
			reason,
			JSON.stringify(detail)
		]
	)
	get_tree().quit(1)
