extends Node3D

# Task 5.5, active-view half: enforce the approved active-view limit.
#
# The approved budget sets maximum_active_views = 2. Until the gates were
# derived from that budget, the effective GDScript gate was 4, so a third view
# was admitted. This fixture proves the third view now fails predictably with
# no increase in resident attribute bytes and no impact on the existing two.
#
# All three views select already-resident pages, so page admission always
# succeeds and the only thing that can fail is view-state creation. That is
# what isolates the active-view limit from every other rejection path.

const WorldRegistryScript := preload("res://addons/gdgs/runtime/render/gaussian_world_registry.gd")
const PagedCacheScript := preload("res://addons/gdgs/runtime/render/gaussian_paged_gpu_state_cache.gd")
const PagedRendererScript := preload("res://addons/gdgs/runtime/render/gaussian_paged_renderer.gd")
const GaussianResourceScript := preload("res://addons/gdgs/runtime/resources/gaussian_resource.gd")

const MARKER := "[gdspatial-gaussian-view-limit] PASS "

const VIEW_A_ID := "dg5b-view-limit-view-a"
const VIEW_B_ID := "dg5b-view-limit-view-b"
const VIEW_C_ID := "dg5b-view-limit-view-c"
const VIEW_GENERATION := 1
const SELECTION_GENERATION_A := 1
const SELECTION_GENERATION_B := 2
const SELECTION_GENERATION_C := 3

# The frozen approved contract values. Asserted literally so a silent contract
# edit cannot pass this fixture.
const APPROVED_MAXIMUM_ACTIVE_VIEWS := 2
const APPROVED_SORT_WORKSPACE_BYTES_PER_VIEW := 536_870_912
const APPROVED_OVERLAP_PAIRS_PER_VIEW := 8_388_608

const TEXTURE_SIZE := Vector2i(64, 64)
const WORKSPACE_BUDGET_BYTES := 131_072
const REQUIRED_STABLE_FRAMES := 2
const REQUIRED_REJECTION_FRAMES := 3
const FRAME_LIMIT := 1600

class ReferenceNode:
	extends Node3D

	var gaussian: Resource
	var source_kind := "tileset"
	var owner_identity := ""
	var selected_views: Dictionary = {}
	var selection_generations: Dictionary = {}

	func get_active_gaussian() -> Resource:
		return gaussian

	func get_gaussian_reference_source() -> String:
		return source_kind

	func get_gaussian_owner_identity() -> String:
		return owner_identity

	func is_gaussian_selected_for_view(view_identity: String) -> bool:
		return bool(selected_views.get(view_identity, false))

	func get_gaussian_selection_generation(
		view_identity: String
	) -> int:
		return int(selection_generations.get(view_identity, 0))

var _registry = WorldRegistryScript.new()
var _cache = PagedCacheScript.new()
var _renderer = PagedRendererScript.new()
var _references: Array[ReferenceNode] = []

var _projection := Projection.create_perspective(60.0, 1.0, 0.1, 100.0)
var _camera_by_view: Dictionary = {}

var _stage := "warmup"
var _render_step_pending := false
var _frame_count := 0
var _stable_frames := 0
var _rejection_frames := 0

var _limits_evidence: Dictionary = {}
var _two_view_evidence: Dictionary = {}
var _rejection_evidence: Dictionary = {}
var _recovery_evidence: Dictionary = {}
var _teardown_evidence: Dictionary = {}
var _before_third_view: Dictionary = {}

func _ready() -> void:
	if _cache.set_workspace_budget_bytes(WORKSPACE_BUDGET_BYTES) != OK:
		_fail("workspace_budget_rejected", {})
		return
	_camera_by_view[VIEW_A_ID] = Transform3D.IDENTITY
	_camera_by_view[VIEW_B_ID] = Transform3D(
		Basis(Vector3.UP, deg_to_rad(25.0)),
		Vector3(1.5, 0.75, 0.0)
	)
	_camera_by_view[VIEW_C_ID] = Transform3D(
		Basis(Vector3.UP, deg_to_rad(-20.0)),
		Vector3(-1.2, 0.4, 0.0)
	)

	var near_resource := _make_resource(
		[Vector3(0.0, 0.0, -3.0)],
		Vector3(1.0, 0.2, 0.1)
	)
	var far_resource := _make_resource(
		[Vector3(0.0, 0.0, -5.0)],
		Vector3(0.1, 0.3, 1.0)
	)

	# Every view selects the same two pages through its own nodes, so page
	# residency is never the reason a view fails.
	_add_reference(
		"limit-a-near", near_resource, VIEW_A_ID, SELECTION_GENERATION_A
	)
	_add_reference(
		"limit-a-far", far_resource, VIEW_A_ID, SELECTION_GENERATION_A
	)
	_add_reference(
		"limit-b-near", near_resource, VIEW_B_ID, SELECTION_GENERATION_B
	)
	_add_reference(
		"limit-b-far", far_resource, VIEW_B_ID, SELECTION_GENERATION_B
	)
	_add_reference(
		"limit-c-near", near_resource, VIEW_C_ID, SELECTION_GENERATION_C
	)
	_add_reference(
		"limit-c-far", far_resource, VIEW_C_ID, SELECTION_GENERATION_C
	)

func _process(_delta: float) -> void:
	_frame_count += 1
	if _frame_count > FRAME_LIMIT:
		_fail("timeout", {
			"stage": _stage,
			"residency": _cache.get_residency_snapshot()
		})
		return
	if _render_step_pending:
		return
	_render_step_pending = true
	RenderingServer.call_on_render_thread(_render_step)

func _render_step() -> void:
	var outcome := _advance_on_render_thread()
	call_deferred(&"_consume_render_step", outcome)

func _advance_on_render_thread() -> Dictionary:
	match _stage:
		"warmup":
			return _advance_warmup()
		"limits":
			return _advance_limits()
		"two_view":
			return _advance_two_view()
		"third_view":
			return _advance_third_view()
		"recover":
			return _advance_recover()
		"teardown":
			return _advance_teardown()
		"await_terminal":
			return _advance_await_terminal()
	return {}

func _render_view(view_identity: String) -> Dictionary:
	var camera_transform: Transform3D = _camera_by_view[view_identity]
	return _renderer.render_for_compositor(
		_cache,
		_registry,
		TEXTURE_SIZE,
		camera_transform,
		_projection,
		camera_transform.origin,
		view_identity,
		VIEW_GENERATION,
		0.5
	)

func _advance_warmup() -> Dictionary:
	_render_view(VIEW_A_ID)
	if _cache.get_committed_view_state(VIEW_A_ID) == null:
		return {}
	_stage = "limits"
	return {}

# --- stage: the derived gates must equal the approved contract -------------

func _advance_limits() -> Dictionary:
	var limits: Dictionary = _cache.get_configured_view_limits()
	if not bool(limits.get("derived", false)):
		return _error("configured_view_limits_not_derived", limits)
	if (
		int(limits.get("maximum_active_views", -1))
			!= APPROVED_MAXIMUM_ACTIVE_VIEWS
		or int(limits.get("sort_workspace_bytes_per_view", -1))
			!= APPROVED_SORT_WORKSPACE_BYTES_PER_VIEW
		or int(limits.get("overlap_pairs_per_view", -1))
			!= APPROVED_OVERLAP_PAIRS_PER_VIEW
	):
		return _error("configured_view_limits_do_not_match_contract", {
			"derived": limits,
			"approved": {
				"maximum_active_views":
					APPROVED_MAXIMUM_ACTIVE_VIEWS,
				"sort_workspace_bytes_per_view":
					APPROVED_SORT_WORKSPACE_BYTES_PER_VIEW,
				"overlap_pairs_per_view":
					APPROVED_OVERLAP_PAIRS_PER_VIEW
			}
		})
	_limits_evidence = {
		"derived_from_native_budget": true,
		"maximum_active_views": int(limits["maximum_active_views"]),
		"sort_workspace_bytes_per_view": int(
			limits["sort_workspace_bytes_per_view"]
		),
		"overlap_pairs_per_view": int(limits["overlap_pairs_per_view"]),
		"matches_frozen_contract": true
	}
	_stage = "two_view"
	return {}

# --- stage: fill the approved limit exactly -------------------------------

func _advance_two_view() -> Dictionary:
	_render_view(VIEW_A_ID)
	_render_view(VIEW_B_ID)
	var committed_a = _cache.get_committed_view_state(VIEW_A_ID)
	var committed_b = _cache.get_committed_view_state(VIEW_B_ID)
	if committed_a == null or committed_b == null:
		return {}
	if bool(_cache.get_transition_snapshot().get("active", false)):
		return {}
	_stable_frames += 1
	if _stable_frames < REQUIRED_STABLE_FRAMES:
		return {}
	_two_view_evidence = {
		"view_a": _view_fingerprint(VIEW_A_ID),
		"view_b": _view_fingerprint(VIEW_B_ID),
		"active_view_count": 2
	}
	_before_third_view = _residency_fingerprint()
	_stable_frames = 0
	_stage = "third_view"
	return {}

# --- stage: the third view must fail predictably --------------------------

func _advance_third_view() -> Dictionary:
	var rendered := _render_view(VIEW_C_ID)
	var last_error: Dictionary = _cache.get_last_error()
	if String(last_error.get("error_id", "")) != "GDGS_ACTIVE_VIEW_LIMIT":
		return _error("third_view_not_rejected_with_view_limit", {
			"last_error": last_error,
			"rendered": rendered,
			"residency": _cache.get_residency_snapshot()
		})
	if _cache.get_committed_view_state(VIEW_C_ID) != null:
		return _error("third_view_was_committed", {
			"residency": _cache.get_residency_snapshot()
		})
	var detail: Dictionary = last_error.get("detail", {})
	if (
		int(detail.get("approved_maximum_active_views", -1))
			!= APPROVED_MAXIMUM_ACTIVE_VIEWS
		or int(detail.get("active_view_count", -1))
			!= APPROVED_MAXIMUM_ACTIVE_VIEWS
		or String(detail.get("view_identity", "")) != VIEW_C_ID
	):
		return _error("third_view_rejection_detail_unexpected", last_error)

	# Byte-identical residency, and both existing views untouched, on every
	# rejection frame - a single observation could miss per-frame churn.
	var after := _residency_fingerprint()
	if JSON.stringify(after) != JSON.stringify(_before_third_view):
		return _error("third_view_changed_residency", {
			"before": _before_third_view,
			"after": after
		})
	for view_key: String in ["view_a", "view_b"]:
		var view_id := (
			VIEW_A_ID if view_key == "view_a" else VIEW_B_ID
		)
		var now := _view_fingerprint(view_id)
		if JSON.stringify(now) != JSON.stringify(
			_two_view_evidence[view_key]
		):
			return _error("existing_view_disturbed_by_rejection", {
				"view": view_id,
				"before": _two_view_evidence[view_key],
				"after": now
			})

	_rejection_frames += 1
	if _rejection_frames < REQUIRED_REJECTION_FRAMES:
		return {}
	_rejection_evidence = {
		"rejection_frames": _rejection_frames,
		"error_id": "GDGS_ACTIVE_VIEW_LIMIT",
		"rejected_view_identity": VIEW_C_ID,
		"active_view_count_at_rejection": int(
			detail.get("active_view_count", -1)
		),
		"approved_maximum_active_views": int(
			detail.get("approved_maximum_active_views", -1)
		),
		"third_view_committed": false,
		"residency_byte_identical": true,
		"existing_views_untouched": true,
		"residency_at_rejection": _before_third_view
	}
	_stage = "recover"
	return {}

# --- stage: the original two views keep working ---------------------------

func _advance_recover() -> Dictionary:
	# Remove the third view's references entirely, then prove the surviving
	# two views still render whole streams.
	if not _references[4].selected_views.is_empty():
		_references[4].selected_views.clear()
		_references[5].selected_views.clear()
		var dirty: Dictionary = _registry.mark_selection_dirty(
			_references[4]
		)
		if not bool(dirty.get("changed", false)):
			return _error("recover_selection_dirty_rejected", dirty)
		return {}
	_render_view(VIEW_A_ID)
	_render_view(VIEW_B_ID)
	if bool(_cache.get_transition_snapshot().get("active", false)):
		return {}
	var fingerprint_a := _view_fingerprint(VIEW_A_ID)
	var fingerprint_b := _view_fingerprint(VIEW_B_ID)
	for fingerprint: Dictionary in [fingerprint_a, fingerprint_b]:
		var stream: Dictionary = fingerprint["stream"]
		if (
			int(stream.get("requested_pairs", 0)) <= 0
			or int(stream.get("admitted_pairs", -1))
				!= int(stream.get("requested_pairs", -2))
			or int(stream.get("emitted_pairs", -1))
				!= int(stream.get("admitted_pairs", -2))
			or int(stream.get("dropped_pairs", -1)) != 0
			or int(stream.get("flags", -1)) != 0
		):
			return _error("recovered_view_stream_not_whole", fingerprint)
	if _cache.get_committed_view_state(VIEW_C_ID) != null:
		return _error("third_view_appeared_after_recovery", {})
	_recovery_evidence = {
		"view_a": fingerprint_a,
		"view_b": fingerprint_b,
		"third_view_still_absent": true
	}
	_stage = "teardown"
	return {}

# --- teardown -------------------------------------------------------------

func _advance_teardown() -> Dictionary:
	for reference: ReferenceNode in _references:
		_registry.unregister_reference(reference)
	_references.clear()
	_render_view(VIEW_A_ID)
	_render_view(VIEW_B_ID)
	_cache.shutdown()
	_stage = "await_terminal"
	return {}

func _advance_await_terminal() -> Dictionary:
	_cache.poll_native_runtime()
	var residency: Dictionary = _cache.get_residency_snapshot()
	var native: Dictionary = residency.get("native_snapshot", {})
	if String(native.get("phase", "")) != "destroyed":
		return {}
	_teardown_evidence = {
		"phase": String(native.get("phase", "")),
		"page_count": int(residency.get("page_count", -1)),
		"physical_resident_page_count": int(
			native.get("physical_resident_page_count", -1)
		),
		"physical_retiring_page_count": int(
			native.get("physical_retiring_page_count", -1)
		),
		"pending_completion_proofs": int(
			native.get("pending_completion_proofs", -1)
		),
		"committed_views": [
			_cache.get_committed_view_state(VIEW_A_ID) != null,
			_cache.get_committed_view_state(VIEW_B_ID) != null,
			_cache.get_committed_view_state(VIEW_C_ID) != null
		],
		"terminal_zero": bool(native.get("terminal_zero", false))
	}
	if (
		_teardown_evidence["page_count"] != 0
		or _teardown_evidence["physical_resident_page_count"] != 0
		or _teardown_evidence["physical_retiring_page_count"] != 0
		or _teardown_evidence["pending_completion_proofs"] != 0
		or not bool(_teardown_evidence["terminal_zero"])
		or (_teardown_evidence["committed_views"] as Array).has(true)
	):
		return _error("teardown_not_terminal_zero", _teardown_evidence)
	return {"result": _teardown_evidence}

# --- helpers --------------------------------------------------------------

func _residency_fingerprint() -> Dictionary:
	var residency: Dictionary = _cache.get_residency_snapshot()
	var native: Dictionary = residency.get("native_snapshot", {})
	var pages: Array = []
	for entry_value: Variant in (native.get("page_table", []) as Array):
		var entry: Dictionary = entry_value
		pages.push_back({
			"content_identity": String(
				entry.get("content_identity", "")
			),
			"generation": int(entry.get("generation", -1)),
			"class_bytes": int(entry.get("class_bytes", -1)),
			"physical_bytes": int(entry.get("physical_bytes", -1)),
			"virtual_offset_bytes": int(
				entry.get("virtual_offset_bytes", -1)
			)
		})
	pages.sort_custom(_page_identity_less)
	return {
		"page_count": int(residency.get("page_count", -1)),
		"physical_resident_page_count": int(
			native.get("physical_resident_page_count", -1)
		),
		"physical_resident_bytes": int(
			native.get("physical_resident_bytes", -1)
		),
		"allocation_count": int(native.get("allocation_count", -1)),
		"page_table": pages
	}

func _page_identity_less(
	left: Dictionary,
	right: Dictionary
) -> bool:
	return (
		String(left["content_identity"])
		< String(right["content_identity"])
	)

func _view_fingerprint(view_identity: String) -> Dictionary:
	var state = _cache.get_committed_view_state(view_identity)
	if state == null:
		return {"view_identity": view_identity, "committed": false}
	var stream: Dictionary = _cache.collect_stream(state)
	return {
		"view_identity": view_identity,
		"committed": true,
		"selection_generation": int(state.selection_generation),
		"view_generation": int(state.view_generation),
		"accounted_workspace_bytes": int(
			state.accounted_workspace_bytes
		),
		"stream": {
			"requested_pairs": int(stream.get("requested_pairs", -1)),
			"admitted_pairs": int(stream.get("admitted_pairs", -1)),
			"emitted_pairs": int(stream.get("emitted_pairs", -1)),
			"dropped_pairs": int(stream.get("dropped_pairs", -1)),
			"flags": int(stream.get("flags", -1)),
			"entry_count": (stream.get("entries", []) as Array).size()
		}
	}

func _add_reference(
	owner_identity: String,
	resource: Resource,
	view_identity: String,
	selection_generation: int
) -> void:
	var node := ReferenceNode.new()
	node.owner_identity = owner_identity
	node.gaussian = resource
	node.selected_views = {view_identity: true}
	node.selection_generations = {
		view_identity: selection_generation
	}
	add_child(node)
	_references.push_back(node)
	_registry.register_reference(node)

func _make_resource(
	positions: Array[Vector3],
	color: Vector3
) -> Resource:
	assert(not positions.is_empty())
	var values := PackedFloat32Array()
	values.resize(positions.size() * 60)
	for point_index in positions.size():
		var position := positions[point_index]
		var base := point_index * 60
		values[base] = position.x
		values[base + 1] = position.y
		values[base + 2] = position.z
		values[base + 3] = -100.0
		values[base + 4] = 0.004
		values[base + 7] = 0.004
		values[base + 9] = 0.004
		values[base + 10] = 0.95
		values[base + 12] = color.x
		values[base + 13] = color.y
		values[base + 14] = color.z
	var resource = GaussianResourceScript.new()
	resource.point_count = positions.size()
	resource.point_data_byte = values.to_byte_array()
	resource.aabb = AABB(positions[0], Vector3(0.01, 0.01, 0.01))
	return resource

func _consume_render_step(outcome: Dictionary) -> void:
	_render_step_pending = false
	if outcome.has("reason"):
		_fail(String(outcome["reason"]), outcome.get("detail", {}))
		return
	if outcome.has("result"):
		print(
			MARKER,
			JSON.stringify({
				"configured_limits": _limits_evidence,
				"two_view": _two_view_evidence,
				"third_view_rejection": _rejection_evidence,
				"recovery": _recovery_evidence,
				"terminal": outcome["result"]
			})
		)
		get_tree().quit(0)

func _error(reason: String, detail: Variant = {}) -> Dictionary:
	return {
		"reason": reason,
		"detail": detail
	}

func _fail(reason: String, detail: Variant) -> void:
	push_error(
		"[gdspatial-gaussian-view-limit] FAIL %s %s" % [
			reason,
			JSON.stringify(detail)
		]
	)
	get_tree().quit(1)
