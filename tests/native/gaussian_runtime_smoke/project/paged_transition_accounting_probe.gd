extends "res://paged_selection_authority_probe.gd"

const ACCOUNTING_MARKER := \
	"[gdspatial-gaussian-transition-accounting] PASS "

var _baseline_snapshot: Dictionary = {}
var _baseline_transition_counters: Dictionary = {}
var _baseline_workspace_bytes := 0
var _parent_page_id := 0
var _replacement_page_ids: Dictionary = {}
var _reservation_evidence: Dictionary = {}
var _post_switch_evidence: Dictionary = {}
var _settled_evidence: Dictionary = {}
var _retained_frames := 0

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
			var rendered := _render_current_set()
			if rendered.is_empty():
				return {}
			var committed = _cache.get_committed_view_state(
				AUTH_VIEW_ID
			)
			if (
				committed == null
				or committed.selection_generation != 1
				or not bool(
					(rendered.get("admission", {}) as Dictionary)
						.get("accepted", false)
				)
			):
				return _error(
					"baseline_not_committed",
					rendered
				)
			_cache.poll_native_runtime()
			var baseline_transition: Dictionary = (
				_cache.get_transition_snapshot()
			)
			if bool(baseline_transition.get("active", false)):
				return {}
			_baseline_transition_counters = {
				"reservation_count": int(
					baseline_transition.get(
						"reservation_count",
						-1
					)
				),
				"commit_count": int(
					baseline_transition.get(
						"commit_count",
						-1
					)
				),
				"completion_count": int(
					baseline_transition.get(
						"completion_count",
						-1
					)
				),
				"cancellation_count": int(
					baseline_transition.get(
						"cancellation_count",
						-1
					)
				),
				"failure_count": int(
					baseline_transition.get(
						"failure_count",
						-1
					)
				)
			}
			_baseline_snapshot = _cache.get_residency_snapshot()
			var native: Dictionary = _baseline_snapshot.get(
				"native_snapshot",
				{}
			)
			var table: Array = _baseline_snapshot.get(
				"page_table",
				[]
			)
			if (
				table.size() != 1
				or int(_baseline_snapshot.get("page_count", -1)) != 1
				or int(native.get("page_count", -1)) != 1
				or int(
					native.get(
						"physical_attribute_upload_count",
						-1
					)
				) != 1
			):
				return _error(
					"baseline_residency_invalid",
					_baseline_snapshot
				)
			_parent_page_id = int(
				(table[0] as Dictionary).get("page_id", 0)
			)
			_baseline_workspace_bytes = (
				committed.accounted_workspace_bytes
			)
			if (
				_parent_page_id <= 0
				or _baseline_workspace_bytes <= 0
			):
				return _error(
					"baseline_accounting_missing",
					{
						"page_id": _parent_page_id,
						"workspace_bytes":
							_baseline_workspace_bytes
					}
				)
			return {"supply_replacement": true}

		"transition":
			var rendered := _render_current_set()
			if rendered.is_empty():
				return _error(
					"empty_region_frame",
					_cache.get_residency_snapshot()
				)
			var transition: Dictionary = (
				_cache.get_transition_snapshot()
			)
			if (
				_reservation_evidence.is_empty()
				and bool(transition.get("active", false))
			):
				_reservation_evidence = (
					transition.get("current", {}) as Dictionary
				).duplicate(true)
			var committed = _cache.get_committed_view_state(
				AUTH_VIEW_ID
			)
			if committed == null:
				return _error(
					"usable_parent_missing",
					transition
				)
			if committed.selection_generation == 1:
				if not bool(
					rendered.get(
						"retained_previous_submission",
						false
					)
				):
					return _error(
						"parent_not_retained",
						rendered
					)
				_retained_frames += 1
				return {}
			if committed.selection_generation != 2:
				return _error(
					"unexpected_committed_generation",
					{
						"generation":
							committed.selection_generation,
						"transition": transition
					}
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
			):
				return _error(
					"replacement_not_atomic",
					rendered
				)
			var active := _active_set()
			_replacement_page_ids = _page_ids(active)
			if (
				_replacement_page_ids.size() != 2
				or _replacement_page_ids.has(_parent_page_id)
			):
				return _error(
					"replacement_page_set_invalid",
					active
				)
			if bool(transition.get("active", false)):
				_post_switch_evidence = (
					transition.get("current", {}) as Dictionary
				).duplicate(true)
			_stage = "retirement"
			return {"replacement_committed": true}

		"retirement":
			_cache.poll_native_runtime()
			var transition: Dictionary = (
				_cache.get_transition_snapshot()
			)
			if bool(transition.get("active", false)):
				_post_switch_evidence = (
					transition.get("current", {}) as Dictionary
				).duplicate(true)
				return {}
			_settled_evidence = (
				transition.get("last", {}) as Dictionary
			).duplicate(true)
			var validation := _validate_accounting(transition)
			if not validation.is_empty():
				return validation
			var residency := _cache.get_residency_snapshot()
			var resident_ids: Dictionary = {}
			for page_value: Variant in residency.get(
				"page_table",
				[]
			):
				var page: Dictionary = page_value
				resident_ids[int(page["page_id"])] = true
			var native: Dictionary = residency.get(
				"native_snapshot",
				{}
			)
			if (
				resident_ids != _replacement_page_ids
				or int(residency.get("page_count", -1)) != 2
				or int(residency.get("retiring_page_count", -1)) != 0
				or int(
					native.get(
						"physical_attribute_upload_count",
						-1
					)
				) != 3
				or int(native.get("page_count", -1)) != 2
			):
				return _error(
					"settled_residency_invalid",
					residency
				)
			var evidence := {
				"baseline": _compact_baseline(),
				"reservation": _reservation_evidence,
				"post_switch": _post_switch_evidence,
				"settled": _settled_evidence,
				"retained_parent_frames": _retained_frames,
				"replacement_page_ids":
					_replacement_page_ids.keys(),
				"settled_residency": residency
			}
			_cache.shutdown()
			_stage = "shutdown"
			return {"shutdown_started": true, "evidence": evidence}

		"shutdown":
			_cache.poll_native_runtime()
			var snapshot := _cache.get_residency_snapshot()
			var native: Dictionary = snapshot.get(
				"native_snapshot",
				{}
			)
			if String(native.get("phase", "")) != "destroyed":
				return {}
			if (
				not bool(native.get("terminal_zero", false))
				or int(native.get("page_count", -1)) != 0
				or bool(native.get("transition_active", true))
			):
				return _error("terminal_not_zero", snapshot)
			_stage = "done"
			return {"result": native}
	return {}

func _validate_accounting(
	transition_snapshot: Dictionary
) -> Dictionary:
	if (
		_reservation_evidence.is_empty()
		or _settled_evidence.is_empty()
		or _retained_frames <= 0
	):
		return _error(
			"transition_lifecycle_evidence_missing",
			{
				"reservation": _reservation_evidence,
				"settled": _settled_evidence,
				"retained_frames": _retained_frames
			}
		)
	var before: Dictionary = _reservation_evidence.get(
		"reservation_native_before",
		{}
	)
	var after: Dictionary = _reservation_evidence.get(
		"reservation_native_after",
		{}
	)
	if (
		int(before.get("page_count", -1)) != 1
		or int(after.get("page_count", -1)) != 1
		or int(before.get("allocation_count", -1))
			!= int(after.get("allocation_count", -2))
		or int(before.get("physical_attribute_upload_count", -1))
			!= int(
				after.get(
					"physical_attribute_upload_count",
					-2
				)
			)
		or bool(before.get("transition_active", true))
		or not bool(after.get("transition_active", false))
	):
		return _error(
			"reservation_allocated_physical_state",
			{"before": before, "after": after}
		)
	var reservation: Dictionary = _reservation_evidence.get(
		"reservation",
		{}
	)
	for stage_name: String in [
		"baseline",
		"pre_switch",
		"post_switch",
		"settled"
	]:
		var stage: Dictionary = reservation.get(stage_name, {})
		var category_error := _validate_stage_categories(
			stage_name,
			stage
		)
		if not category_error.is_empty():
			return category_error
	var measurement: Dictionary = _reservation_evidence.get(
		"measurement",
		{}
	)
	var category_membership: Dictionary = measurement.get(
		"category_membership",
		{}
	)
	var incoming_members: Array = category_membership.get(
		"incoming_replacement_pages",
		[]
	)
	var allocation_alignment := int(
		before.get("allocation_alignment_bytes", 0)
	)
	var expected_staging_peak := 0
	var simultaneous_staging_sum := 0
	for member_value: Variant in incoming_members:
		var member: Dictionary = member_value
		var unaligned_bytes := int(
			member.get("unaligned_bytes", 0)
		)
		var aligned_bytes := (
			(
				unaligned_bytes
				+ allocation_alignment
				- 1
			)
			/ allocation_alignment
		) * allocation_alignment
		expected_staging_peak = maxi(
			expected_staging_peak,
			aligned_bytes
		)
		simultaneous_staging_sum += aligned_bytes
	var measured_staging := int(
		(
			measurement.get(
				"upload_staging",
				{}
			) as Dictionary
		).get("bytes", -1)
	)
	if (
		allocation_alignment <= 0
		or incoming_members.size() != 2
		or expected_staging_peak <= 0
		or expected_staging_peak >= simultaneous_staging_sum
		or measured_staging != expected_staging_peak
	):
		return _error(
			"staging_peak_not_progressively_bounded",
			{
				"allocation_alignment": allocation_alignment,
				"incoming_members": incoming_members,
				"expected_staging_peak": expected_staging_peak,
				"simultaneous_staging_sum":
					simultaneous_staging_sum,
				"measured_staging": measured_staging,
				"measurement": measurement
			}
		)
	var outgoing_workspace := int(
		(
			measurement.get(
				"outgoing_per_view_workspace",
				{}
			) as Dictionary
		).get("bytes", -1)
	)
	var replacement_workspaces: Array = measurement.get(
		"replacement_per_view_workspaces",
		[]
	)
	if replacement_workspaces.size() != 1:
		return _error(
			"replacement_workspace_membership",
			measurement
		)
	var replacement_workspace := int(
		(replacement_workspaces[0] as Dictionary).get(
			"bytes",
			-1
		)
	)
	var baseline: Dictionary = reservation["baseline"]
	var pre_switch: Dictionary = reservation["pre_switch"]
	var post_switch: Dictionary = reservation["post_switch"]
	var settled: Dictionary = reservation["settled"]
	if (
		outgoing_workspace != _baseline_workspace_bytes
		or replacement_workspace <= 0
		or replacement_workspace == outgoing_workspace
		or int(baseline["existing_per_view_workspace"])
			!= outgoing_workspace
		or int(
			pre_switch[
				"incremental_per_view_transition_workspace"
			]
		) != replacement_workspace
		or int(post_switch["existing_per_view_workspace"])
			!= replacement_workspace
		or int(settled["existing_per_view_workspace"])
			!= replacement_workspace
	):
		return _error(
			"view_workspace_reclassification_invalid",
			{
				"measurement": measurement,
				"reservation": reservation
			}
		)
	var required_peak := 0
	var required_reserve := 0
	for stage_name: String in [
		"baseline",
		"pre_switch",
		"post_switch",
		"settled"
	]:
		var stage: Dictionary = reservation[stage_name]
		required_peak = maxi(
			required_peak,
			int(stage["required_peak"])
		)
		required_reserve = maxi(
			required_reserve,
			int(stage["transition_delta"])
		)
	if (
		int(reservation.get("required_device_peak", -1))
			!= required_peak
		or int(
			reservation.get(
				"required_transition_reserve",
				-1
			)
		) != required_reserve
		or required_peak
			> int(
				after.get(
					"configured_total_device_budget_bytes",
					0
				)
			)
		or required_reserve
			> int(
				after.get(
					"configured_transition_reserve_limit_bytes",
					0
				)
			)
	):
		return _error(
			"independent_ceiling_accounting_invalid",
			reservation
		)
	if (
		String(_settled_evidence.get("stage", "")) != "settled"
		or _baseline_transition_counters.is_empty()
		or int(transition_snapshot.get("reservation_count", -1))
			- int(
				_baseline_transition_counters.get(
					"reservation_count",
					-1
				)
			) != 1
		or int(transition_snapshot.get("commit_count", -1))
			- int(
				_baseline_transition_counters.get(
					"commit_count",
					-1
				)
			) != 1
		or int(transition_snapshot.get("completion_count", -1))
			- int(
				_baseline_transition_counters.get(
					"completion_count",
					-1
				)
			) != 1
		or int(transition_snapshot.get("cancellation_count", -1))
			!= int(
				_baseline_transition_counters.get(
					"cancellation_count",
					-2
				)
			)
		or int(transition_snapshot.get("failure_count", -1))
			!= int(
				_baseline_transition_counters.get(
					"failure_count",
					-2
				)
			)
	):
		return _error(
			"transition_counter_reconciliation",
			{
				"baseline": _baseline_transition_counters,
				"settled": transition_snapshot
			}
		)
	return {}

func _validate_stage_categories(
	stage_name: String,
	stage: Dictionary
) -> Dictionary:
	var steady := (
		int(stage.get("retained_active_pages", -1))
		+ int(
			stage.get(
				"other_non_transition_resident_pages",
				-1
			)
		)
		+ int(
			stage.get(
				"existing_per_view_workspace",
				-1
			)
		)
	)
	var delta := (
		int(stage.get("incoming_replacement_pages", -1))
		+ int(stage.get("upload_staging_peak", -1))
		+ int(stage.get("pending_retirement_bytes", -1))
		+ int(
			stage.get(
				"incremental_per_view_transition_workspace",
				-1
			)
		)
		+ int(
			stage.get(
				"transition_alignment_and_metadata",
				-1
			)
		)
	)
	var entry_bytes := 0
	var identities: Dictionary = {}
	for entry_value: Variant in stage.get("entries", []):
		var entry: Dictionary = entry_value
		var identity := String(entry.get("identity", ""))
		if identity.is_empty() or identities.has(identity):
			return _error(
				"duplicate_stage_identity",
				{"stage": stage_name, "entry": entry}
			)
		identities[identity] = true
		entry_bytes += int(entry.get("bytes", 0))
	if (
		not bool(stage.get("mutually_exclusive", false))
		or steady != int(stage.get("steady_committed", -2))
		or delta != int(stage.get("transition_delta", -2))
		or steady + delta
			!= int(stage.get("required_peak", -2))
		or entry_bytes != steady + delta
	):
		return _error(
			"stage_category_reconciliation",
			{"stage": stage_name, "snapshot": stage}
		)
	return {}

func _compact_baseline() -> Dictionary:
	var native: Dictionary = _baseline_snapshot.get(
		"native_snapshot",
		{}
	)
	return {
		"page_count": int(_baseline_snapshot.get("page_count", -1)),
		"workspace_bytes": _baseline_workspace_bytes,
		"parent_page_id": _parent_page_id,
		"native_page_count": int(native.get("page_count", -1)),
		"physical_attribute_upload_count": int(
			native.get("physical_attribute_upload_count", -1)
		)
	}

func _consume_render_step(outcome: Dictionary) -> void:
	_render_step_pending = false
	if outcome.has("reason"):
		_fail(
			String(outcome["reason"]),
			outcome.get("detail", {})
		)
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
		_stage = "transition"
		return
	if outcome.has("evidence"):
		_later_evidence = outcome["evidence"]
	if outcome.has("result"):
		_later_evidence["terminal"] = outcome["result"]
		print(
			ACCOUNTING_MARKER,
			JSON.stringify(_later_evidence)
		)
		get_tree().quit(0)

func _fail(reason: String, detail: Variant) -> void:
	push_error(
		"[gdspatial-gaussian-transition-accounting] FAIL %s %s"
		% [reason, JSON.stringify(detail)]
	)
	get_tree().quit(1)
