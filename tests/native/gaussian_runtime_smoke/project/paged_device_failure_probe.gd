extends Node3D

# Task 5.6: supported render-target rebuild, and the unsupported fatal
# device-failure path. Neither may leave a publishable stale generation.
#
# No contract declares an approved device-loss recovery path for any platform,
# and the spec forbids claiming transparent recovery without platform evidence.
# So the product semantic here is *unsupported* -> stable failure, which the
# Required matrix anticipates by naming its fixture class
# `device_loss_or_stable_unsupported`.
#
# The fatal state is production code: RENDERING_DEVICE_UNAVAILABLE,
# BUFFER_UPDATE_FAILED and COMPLETION_REQUEST_FAILED all latch it. The test hook
# only latches that same state, and refuses any reason string the runtime cannot
# itself produce, so the fixture cannot invent a failure mode.
#
# Two scenarios, one scene process each:
#   rebuild - a render-target size change rebuilds the view without churning
#             pages or publishing a stale generation
#   fatal   - the latched failure stops admissions, stays stable, cleans up,
#             and permits an explicit reload

const WorldRegistryScript := preload("res://addons/gdgs/runtime/render/gaussian_world_registry.gd")
const PagedCacheScript := preload("res://addons/gdgs/runtime/render/gaussian_paged_gpu_state_cache.gd")
const PagedRendererScript := preload("res://addons/gdgs/runtime/render/gaussian_paged_renderer.gd")
const GaussianResourceScript := preload("res://addons/gdgs/runtime/resources/gaussian_resource.gd")

const MARKER := "[gdspatial-gaussian-device-failure] PASS "
const RUNTIME_SINGLETON := &"GDSpatialGaussianRuntimeInternal"

const VIEW_ID := "dg5b-device-failure-view"
const VIEW_GENERATION := 1
const SELECTION_GENERATION := 1
const TEXTURE_SIZE := Vector2i(64, 64)
const REBUILT_TEXTURE_SIZE := Vector2i(96, 80)
const WORKSPACE_BUDGET_BYTES := 262_144
const REQUIRED_STABLE_FRAMES := 3
const FRAME_LIMIT := 1600

@export_enum("rebuild", "fatal") var scenario := "rebuild"

class ReferenceNode:
	extends Node3D

	var gaussian: Resource
	var source_kind := "tileset"
	var owner_identity := ""

	func get_active_gaussian() -> Resource:
		return gaussian

	func get_gaussian_reference_source() -> String:
		return source_kind

	func get_gaussian_owner_identity() -> String:
		return owner_identity

	func is_gaussian_selected_for_view(_view_identity: String) -> bool:
		return true

	func get_gaussian_selection_generation(
		_view_identity: String
	) -> int:
		return SELECTION_GENERATION

var _registry = WorldRegistryScript.new()
var _cache = PagedCacheScript.new()
var _renderer = PagedRendererScript.new()
var _references: Array[ReferenceNode] = []
var _projection := Projection.create_perspective(60.0, 1.0, 0.1, 100.0)

var _stage := "baseline"
var _render_step_pending := false
var _frame_count := 0
var _stable_frames := 0
var _active_texture_size := TEXTURE_SIZE

var _baseline_evidence: Dictionary = {}
var _rebuild_evidence: Dictionary = {}
var _fatal_evidence: Dictionary = {}
var _reload_evidence: Dictionary = {}
var _teardown_evidence: Dictionary = {}
var _fatal_attempts: Array[Dictionary] = []
var _admission_refusal: Dictionary = {}

func _ready() -> void:
	if _cache.set_workspace_budget_bytes(WORKSPACE_BUDGET_BYTES) != OK:
		_fail("workspace_budget_rejected", {})
		return
	_add_reference(
		"device-failure-near",
		_make_resource(
			[Vector3(0.0, 0.0, -3.0)],
			Vector3(1.0, 0.2, 0.1)
		)
	)
	_add_reference(
		"device-failure-far",
		_make_resource(
			[Vector3(0.0, 0.0, -5.0)],
			Vector3(0.1, 0.3, 1.0)
		)
	)

func _process(_delta: float) -> void:
	_frame_count += 1
	if _frame_count > FRAME_LIMIT:
		_fail("timeout", {
			"stage": _stage,
			"scenario": scenario,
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
		"baseline":
			return _advance_baseline()
		"rebuild":
			return _advance_rebuild()
		"fatal":
			return _advance_fatal()
		"fatal_cleanup":
			return _advance_fatal_cleanup()
		"reload":
			return _advance_reload()
		"teardown":
			return _advance_teardown()
		"await_terminal":
			return _advance_await_terminal()
	return {}

func _native_runtime() -> Object:
	if not Engine.has_singleton(RUNTIME_SINGLETON):
		return null
	return Engine.get_singleton(RUNTIME_SINGLETON)

func _render(texture_size: Vector2i) -> Dictionary:
	return _renderer.render_for_compositor(
		_cache,
		_registry,
		texture_size,
		Transform3D.IDENTITY,
		_projection,
		Vector3.ZERO,
		VIEW_ID,
		VIEW_GENERATION,
		0.5
	)

func _advance_baseline() -> Dictionary:
	_render(TEXTURE_SIZE)
	var state = _cache.get_committed_view_state(VIEW_ID)
	if state == null:
		return {}
	if bool(_cache.get_transition_snapshot().get("active", false)):
		return {}
	_stable_frames += 1
	if _stable_frames < REQUIRED_STABLE_FRAMES:
		return {}
	_baseline_evidence = _fingerprint("baseline")
	_stable_frames = 0
	_stage = "rebuild" if scenario == "rebuild" else "fatal"
	return {}

# --- supported: render-target rebuild -------------------------------------

func _advance_rebuild() -> Dictionary:
	_active_texture_size = REBUILT_TEXTURE_SIZE
	_render(REBUILT_TEXTURE_SIZE)
	var state = _cache.get_committed_view_state(VIEW_ID)
	if state == null or state.texture_size != REBUILT_TEXTURE_SIZE:
		return {}
	if bool(_cache.get_transition_snapshot().get("active", false)):
		return {}
	_stable_frames += 1
	if _stable_frames < REQUIRED_STABLE_FRAMES:
		return {}
	var after := _fingerprint("rebuilt")
	var before: Dictionary = _baseline_evidence

	# A render-target rebuild is a view-scoped operation. It must not churn
	# pages: the same physical pages stay resident at the same bytes.
	if (
		int(after["physical_resident_page_count"])
		!= int(before["physical_resident_page_count"])
		or int(after["physical_resident_bytes"])
		!= int(before["physical_resident_bytes"])
		or JSON.stringify(after["page_table"])
			!= JSON.stringify(before["page_table"])
	):
		return _error("rebuild_churned_pages", {
			"before": before,
			"after": after
		})
	# The old view state must be gone, not lingering alongside the new one.
	if int(after["committed_texture_size"][0]) != REBUILT_TEXTURE_SIZE.x:
		return _error("rebuild_texture_size_not_applied", after)
	if (
		int(after["selection_generation"])
		!= int(before["selection_generation"])
	):
		return _error("rebuild_changed_selection_generation", {
			"before": before,
			"after": after
		})
	var stream: Dictionary = after["stream"]
	if (
		int(stream.get("requested_pairs", 0)) <= 0
		or int(stream.get("admitted_pairs", -1))
			!= int(stream.get("requested_pairs", -2))
		or int(stream.get("emitted_pairs", -1))
			!= int(stream.get("admitted_pairs", -2))
		or int(stream.get("dropped_pairs", -1)) != 0
		or int(stream.get("flags", -1)) != 0
	):
		return _error("rebuilt_view_stream_not_whole", after)
	if bool(after["device_fatal"]):
		return _error("rebuild_latched_device_fatal", after)
	_rebuild_evidence = {
		"before_texture_size": [TEXTURE_SIZE.x, TEXTURE_SIZE.y],
		"after_texture_size": [
			REBUILT_TEXTURE_SIZE.x,
			REBUILT_TEXTURE_SIZE.y
		],
		"pages_unchanged": true,
		"selection_generation_unchanged": true,
		"stream_whole_after_rebuild": true,
		"device_fatal": false,
		"before": before,
		"after": after
	}
	_stable_frames = 0
	_stage = "teardown"
	return {}

# --- unsupported: fatal device failure ------------------------------------

func _advance_fatal() -> Dictionary:
	var native: Object = _native_runtime()
	if native == null:
		return _error("native_runtime_missing", {})
	if _fatal_attempts.is_empty():
		var injected: Dictionary = native.call(
			&"inject_fatal_device_failure_for_test",
			"RENDERING_DEVICE_UNAVAILABLE"
		)
		if not bool(injected.get("accepted", false)):
			return _error("fatal_injection_failed", injected)
		# A reason the runtime cannot itself produce must be refused, so the
		# hook cannot widen the product's failure vocabulary.
		var refused: Dictionary = native.call(
			&"inject_fatal_device_failure_for_test",
			"INVENTED_FAILURE"
		)
		if bool(refused.get("accepted", false)):
			return _error("hook_accepted_invented_reason", refused)
		# "New admissions stop" is an active guarantee. Unchanged counters only
		# show nothing new arrived; this drives a genuinely new page at the
		# native admission gate so the refusal itself is observed.
		var direct: Dictionary = native.call(
			&"admit_page",
			"device-fatal-admission-probe",
			"0000000000000000000000000000000000000000000000000000000000000000",
			1,
			1,
			1,
			1,
			Vector3(-0.01, -0.01, -0.01),
			Vector3(0.01, 0.01, 0.01),
			"local",
			PackedByteArray()
		)
		if bool(direct.get("accepted", false)):
			return _error("admission_accepted_while_device_fatal", direct)
		if String(direct.get("status", "")) != "DEVICE_FATAL":
			return _error("admission_refused_with_wrong_status", direct)
		if (
			String(direct.get("device_fatal_status", ""))
			!= "RENDERING_DEVICE_UNAVAILABLE"
		):
			return _error("refusal_lost_original_cause", direct)
		_admission_refusal = {
			"status": String(direct.get("status", "")),
			"device_fatal_status": String(
				direct.get("device_fatal_status", "")
			),
			"device_fatal_rejection_count": int(
				direct.get("device_fatal_rejection_count", -1)
			)
		}

	# Every further frame must be refused identically: same status, no new
	# page, no new RID, no publication.
	_render(TEXTURE_SIZE)
	var snapshot: Dictionary = _cache.get_residency_snapshot()
	var native_snapshot: Dictionary = snapshot.get("native_snapshot", {})
	if not bool(native_snapshot.get("device_fatal", false)):
		return _error("device_fatal_not_latched", native_snapshot)
	_fatal_attempts.push_back({
		"frame": _frame_count,
		"device_fatal_status": String(
			native_snapshot.get("device_fatal_status", "")
		),
		"page_count": int(snapshot.get("page_count", -1)),
		"physical_resident_page_count": int(
			native_snapshot.get("physical_resident_page_count", -1)
		),
		"physical_resident_bytes": int(
			native_snapshot.get("physical_resident_bytes", -1)
		),
		"allocation_count": int(
			native_snapshot.get("allocation_count", -1)
		),
		"queued_publications": int(
			native_snapshot.get("queued_publications", -1)
		)
	})
	if _fatal_attempts.size() < REQUIRED_STABLE_FRAMES:
		return {}

	var first: Dictionary = _fatal_attempts[0]
	for attempt: Dictionary in _fatal_attempts:
		if (
			String(attempt["device_fatal_status"])
			!= "RENDERING_DEVICE_UNAVAILABLE"
		):
			return _error("device_fatal_status_unstable", _fatal_attempts)
		for key: String in [
			"page_count",
			"physical_resident_page_count",
			"physical_resident_bytes",
			"allocation_count"
		]:
			if int(attempt[key]) != int(first[key]):
				return _error("fatal_state_churned", {
					"key": key,
					"attempts": _fatal_attempts
				})
		if int(attempt["queued_publications"]) != 0:
			return _error("stale_generation_publishable", attempt)

	if _admission_refusal.is_empty():
		return _error("admission_refusal_not_observed", {})
	if int(_admission_refusal["device_fatal_rejection_count"]) <= 0:
		return _error(
			"admission_refusal_not_counted",
			_admission_refusal
		)
	_fatal_evidence = {
		"injected_reason": "RENDERING_DEVICE_UNAVAILABLE",
		"invented_reason_refused": true,
		"new_admission_actively_refused": _admission_refusal,
		"stable_frames": _fatal_attempts.size(),
		"device_fatal_status": String(first["device_fatal_status"]),
		"page_count": int(first["page_count"]),
		"physical_resident_page_count": int(
			first["physical_resident_page_count"]
		),
		"physical_resident_bytes": int(
			first["physical_resident_bytes"]
		),
		"allocation_count": int(first["allocation_count"]),
		"queued_publications": 0,
		"device_fatal_rejection_count": int(
			(
				_cache.get_residency_snapshot().get(
					"native_snapshot",
					{}
				) as Dictionary
			).get("device_fatal_rejection_count", -1)
		),
		"attempts": _fatal_attempts.duplicate(true)
	}
	_stage = "fatal_cleanup"
	return {}

func _advance_fatal_cleanup() -> Dictionary:
	# Cleanup must still work under the latch, otherwise the teardown
	# guarantees the spec requires could not be honoured.
	for reference: ReferenceNode in _references:
		_registry.unregister_reference(reference)
	_references.clear()
	_render(TEXTURE_SIZE)
	_cache.shutdown()
	_stage = "reload"
	return {}

func _advance_reload() -> Dictionary:
	_cache.poll_native_runtime()
	var snapshot: Dictionary = _cache.get_residency_snapshot()
	var native_snapshot: Dictionary = snapshot.get("native_snapshot", {})
	if String(native_snapshot.get("phase", "")) != "destroyed":
		return {}
	if not bool(native_snapshot.get("terminal_zero", false)):
		return _error("fatal_cleanup_not_terminal_zero", native_snapshot)
	var cleanup := {
		"phase": String(native_snapshot.get("phase", "")),
		"terminal_zero": true,
		"page_count": int(native_snapshot.get("page_count", -1)),
		"pending_completion_proofs": int(
			native_snapshot.get("pending_completion_proofs", -1)
		),
		"device_fatal_before_reload": bool(
			native_snapshot.get("device_fatal", false)
		)
	}
	if not bool(cleanup["device_fatal_before_reload"]):
		return _error("latch_cleared_without_reload", native_snapshot)

	# The explicit reload: a brand new cache reconfigures the runtime, which is
	# the only way the latch clears.
	_cache = PagedCacheScript.new()
	if _cache.set_workspace_budget_bytes(WORKSPACE_BUDGET_BYTES) != OK:
		return _error("reload_workspace_budget_rejected", {})
	_registry = WorldRegistryScript.new()
	_add_reference(
		"device-failure-reloaded",
		_make_resource(
			[Vector3(0.0, 0.0, -3.0)],
			Vector3(0.4, 0.9, 0.3)
		)
	)
	_render(TEXTURE_SIZE)
	var reloaded: Dictionary = (
		_cache.get_residency_snapshot().get("native_snapshot", {})
	)
	if bool(reloaded.get("device_fatal", true)):
		return _error("reload_did_not_clear_latch", reloaded)
	_reload_evidence = {
		"cleanup": cleanup,
		"latch_cleared_by_explicit_reload": true,
		"device_fatal_after_reload": false,
		"reloaded_phase": String(reloaded.get("phase", ""))
	}
	_stable_frames = 0
	_stage = "teardown"
	return {}

# --- teardown -------------------------------------------------------------

func _advance_teardown() -> Dictionary:
	for reference: ReferenceNode in _references:
		_registry.unregister_reference(reference)
	_references.clear()
	_render(_active_texture_size)
	_cache.shutdown()
	_stage = "await_terminal"
	return {}

func _advance_await_terminal() -> Dictionary:
	_cache.poll_native_runtime()
	var snapshot: Dictionary = _cache.get_residency_snapshot()
	var native_snapshot: Dictionary = snapshot.get("native_snapshot", {})
	if String(native_snapshot.get("phase", "")) != "destroyed":
		return {}
	_teardown_evidence = {
		"phase": String(native_snapshot.get("phase", "")),
		"page_count": int(snapshot.get("page_count", -1)),
		"physical_resident_page_count": int(
			native_snapshot.get("physical_resident_page_count", -1)
		),
		"physical_retiring_page_count": int(
			native_snapshot.get("physical_retiring_page_count", -1)
		),
		"pending_completion_proofs": int(
			native_snapshot.get("pending_completion_proofs", -1)
		),
		"queued_publications": int(
			native_snapshot.get("queued_publications", -1)
		),
		"view_committed": (
			_cache.get_committed_view_state(VIEW_ID) != null
		),
		"terminal_zero": bool(
			native_snapshot.get("terminal_zero", false)
		)
	}
	if (
		_teardown_evidence["page_count"] != 0
		or _teardown_evidence["physical_resident_page_count"] != 0
		or _teardown_evidence["physical_retiring_page_count"] != 0
		or _teardown_evidence["pending_completion_proofs"] != 0
		or _teardown_evidence["queued_publications"] != 0
		or bool(_teardown_evidence["view_committed"])
		or not bool(_teardown_evidence["terminal_zero"])
	):
		return _error("teardown_not_terminal_zero", _teardown_evidence)
	return {"result": _teardown_evidence}

# --- helpers --------------------------------------------------------------

func _fingerprint(label: String) -> Dictionary:
	var snapshot: Dictionary = _cache.get_residency_snapshot()
	var native_snapshot: Dictionary = snapshot.get("native_snapshot", {})
	var state = _cache.get_committed_view_state(VIEW_ID)
	var stream: Dictionary = {}
	var committed_size := Vector2i.ZERO
	var selection_generation := -1
	var workspace_bytes := -1
	if state != null:
		stream = _cache.collect_stream(state)
		committed_size = state.texture_size
		selection_generation = int(state.selection_generation)
		workspace_bytes = int(state.accounted_workspace_bytes)
	var pages: Array = []
	for entry_value: Variant in (
		native_snapshot.get("page_table", []) as Array
	):
		var entry: Dictionary = entry_value
		pages.push_back({
			"content_identity": String(
				entry.get("content_identity", "")
			),
			"generation": int(entry.get("generation", -1)),
			"class_bytes": int(entry.get("class_bytes", -1)),
			"virtual_offset_bytes": int(
				entry.get("virtual_offset_bytes", -1)
			)
		})
	pages.sort_custom(_page_identity_less)
	return {
		"label": label,
		"committed_texture_size": [committed_size.x, committed_size.y],
		"selection_generation": selection_generation,
		"accounted_workspace_bytes": workspace_bytes,
		"page_count": int(snapshot.get("page_count", -1)),
		"physical_resident_page_count": int(
			native_snapshot.get("physical_resident_page_count", -1)
		),
		"physical_resident_bytes": int(
			native_snapshot.get("physical_resident_bytes", -1)
		),
		"page_table": pages,
		"device_fatal": bool(native_snapshot.get("device_fatal", false)),
		"stream": {
			"requested_pairs": int(stream.get("requested_pairs", -1)),
			"admitted_pairs": int(stream.get("admitted_pairs", -1)),
			"emitted_pairs": int(stream.get("emitted_pairs", -1)),
			"dropped_pairs": int(stream.get("dropped_pairs", -1)),
			"flags": int(stream.get("flags", -1))
		}
	}

func _page_identity_less(
	left: Dictionary,
	right: Dictionary
) -> bool:
	return (
		String(left["content_identity"])
		< String(right["content_identity"])
	)

func _add_reference(
	owner_identity: String,
	resource: Resource
) -> void:
	var node := ReferenceNode.new()
	node.owner_identity = owner_identity
	node.gaussian = resource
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
				"scenario": scenario,
				"baseline": _baseline_evidence,
				"rebuild": _rebuild_evidence,
				"fatal": _fatal_evidence,
				"reload": _reload_evidence,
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
		"[gdspatial-gaussian-device-failure] FAIL %s %s" % [
			reason,
			JSON.stringify(detail)
		]
	)
	get_tree().quit(1)
