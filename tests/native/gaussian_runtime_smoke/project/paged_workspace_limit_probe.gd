extends Node3D

# Task 5.5, workspace half: the approved per-view workspace ceiling is enforced
# on the workspace a view *actually* accounts for, at a one-byte boundary.
#
# The production ceiling is 512 MiB, which no acceptance-sized view can reach,
# so the ceiling is driven from a test-only hook that overrides exactly one
# frozen field (`sort_workspace_bytes_per_view`) and leaves every other
# reference-high value intact. The standard budget validator still runs.
#
# Two scenarios, one per scene process so each gets a fresh native runtime:
#   accept - ceiling equals the view's accounted workspace exactly
#   reject - ceiling is one byte lower
#
# This is deliberately separate from the active-view limit fixture: the handoff
# requires the workspace boundary evidence to be distinguishable from the
# active-view rejection.

const WorldRegistryScript := preload("res://addons/gdgs/runtime/render/gaussian_world_registry.gd")
const PagedCacheScript := preload("res://addons/gdgs/runtime/render/gaussian_paged_gpu_state_cache.gd")
const PagedRendererScript := preload("res://addons/gdgs/runtime/render/gaussian_paged_renderer.gd")
const GaussianResourceScript := preload("res://addons/gdgs/runtime/resources/gaussian_resource.gd")

const MARKER := "[gdspatial-gaussian-workspace-limit] PASS "
const RUNTIME_SINGLETON := &"GDSpatialGaussianRuntimeInternal"
const DEVICE_IDENTITY := "GodotRenderingServer.main"

const VIEW_ID := "dg5b-workspace-limit-view"
const VIEW_GENERATION := 1
const SELECTION_GENERATION := 1
const TEXTURE_SIZE := Vector2i(64, 64)
const WORKSPACE_BUDGET_BYTES := 17_904

# Deterministic minimum usable view: one reference, one point covering four
# screen bins, a four-pair layout that consumes exactly 17,904 bytes, and a 64x64
# RGBA16F+R32F target. The exact ceiling admits all four required pairs; one
# byte less lowers capacity to three and atomically rejects the whole view
# before publication.
const EXPECTED_VIEW_WORKSPACE_BYTES := 67_392
const REQUIRED_REJECTION_FRAMES := 3
const FRAME_LIMIT := 1200

@export_enum("accept", "reject") var scenario := "accept"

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

var _stage := "configure"
var _render_step_pending := false
var _frame_count := 0
var _rejection_frames := 0

var _configured_ceiling := 0
var _configure_evidence: Dictionary = {}
var _outcome_evidence: Dictionary = {}
var _teardown_evidence: Dictionary = {}

func _ready() -> void:
	if _cache.set_workspace_budget_bytes(WORKSPACE_BUDGET_BYTES) != OK:
		_fail("workspace_budget_rejected", {})
		return
	var near_resource := _make_resource(
		[Vector3(0.0, 0.0, -3.0)],
		Vector3(0.000001, 0.000001, 0.000001)
	)
	_add_reference("workspace-near", near_resource)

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
		"configure":
			return _advance_configure()
		"render":
			return _advance_render()
		"teardown":
			return _advance_teardown()
		"await_terminal":
			return _advance_await_terminal()
	return {}

func _native_runtime() -> Object:
	if not Engine.has_singleton(RUNTIME_SINGLETON):
		return null
	return Engine.get_singleton(RUNTIME_SINGLETON)

# The hook must run before the cache lazily calls configure_reference_high, so
# it happens in the very first render-thread step and before any render.
func _advance_configure() -> Dictionary:
	var native: Object = _native_runtime()
	if native == null:
		return _error("native_runtime_missing", {})
	_configured_ceiling = (
		EXPECTED_VIEW_WORKSPACE_BYTES
		if scenario == "accept"
		else EXPECTED_VIEW_WORKSPACE_BYTES - 1
	)
	var configured: Dictionary = native.call(
		&"configure_view_workspace_limit_for_test",
		DEVICE_IDENTITY,
		_configured_ceiling
	)
	if not bool(configured.get("accepted", false)):
		return _error("workspace_limit_configuration_failed", configured)
	if (
		int(configured.get("sort_workspace_bytes_per_view", -1))
		!= _configured_ceiling
	):
		return _error("workspace_limit_not_applied", configured)
	_configure_evidence = {
		"scenario": scenario,
		"configured_sort_workspace_bytes_per_view": _configured_ceiling,
		"expected_view_workspace_bytes":
			EXPECTED_VIEW_WORKSPACE_BYTES,
		"offset_from_expected": (
			_configured_ceiling - EXPECTED_VIEW_WORKSPACE_BYTES
		)
	}
	_stage = "render"
	return {}

func _advance_render() -> Dictionary:
	var rendered := _renderer.render_for_compositor(
		_cache,
		_registry,
		TEXTURE_SIZE,
		Transform3D.IDENTITY,
		_projection,
		Vector3.ZERO,
		VIEW_ID,
		VIEW_GENERATION,
		0.5
	)
	# The cache derives its gates from whatever the runtime published, so this
	# also proves the override actually reached the GDScript side.
	var limits: Dictionary = _cache.get_configured_view_limits()
	if (
		not bool(limits.get("derived", false))
		or int(limits.get("sort_workspace_bytes_per_view", -1))
			!= _configured_ceiling
	):
		return {}
	if scenario == "accept":
		return _advance_accept(rendered, limits)
	return _advance_reject(limits)

func _advance_accept(
	rendered: Dictionary,
	limits: Dictionary
) -> Dictionary:
	var state = _cache.get_committed_view_state(VIEW_ID)
	if state == null:
		return {}
	var accounted := int(state.accounted_workspace_bytes)
	if accounted != EXPECTED_VIEW_WORKSPACE_BYTES:
		return _error("accounted_workspace_bytes_unexpected", {
			"accounted_workspace_bytes": accounted,
			"expected": EXPECTED_VIEW_WORKSPACE_BYTES,
			"configured_ceiling": _configured_ceiling
		})
	var color_rid: RID = rendered.get("color_alpha_texture", RID())
	if not color_rid.is_valid():
		return {}
	var stream: Dictionary = _cache.collect_stream(state)
	if (
		int(stream.get("requested_pairs", 0)) != 4
		or int(stream.get("admitted_pairs", -1))
			!= int(stream.get("requested_pairs", -2))
		or int(stream.get("emitted_pairs", -1))
			!= int(stream.get("admitted_pairs", -2))
		or int(stream.get("dropped_pairs", -1)) != 0
		or int(stream.get("flags", -1)) != 0
	):
		return _error("accepted_view_stream_not_whole", stream)
	_outcome_evidence = {
		"decision": "admitted_at_exact_ceiling",
		"accounted_workspace_bytes": accounted,
		"configured_ceiling": _configured_ceiling,
		"headroom_bytes": _configured_ceiling - accounted,
		"derived_sort_workspace_bytes_per_view": int(
			limits["sort_workspace_bytes_per_view"]
		),
		"selection_generation": int(state.selection_generation),
		"workspace_accounting": {
			"requested_layout_budget_bytes": int(
				state.workspace_accounting.get(
					"requested_layout_budget_bytes",
					-1
				)
			),
			"effective_layout_budget_bytes": int(
				state.workspace_accounting.get(
					"effective_layout_budget_bytes",
					-1
				)
			),
			"render_target_format": String(
				state.workspace_accounting.get(
					"render_target_format",
					""
				)
			)
		},
		"stream": {
			"requested_pairs": int(stream.get("requested_pairs", -1)),
			"admitted_pairs": int(stream.get("admitted_pairs", -1)),
			"emitted_pairs": int(stream.get("emitted_pairs", -1)),
			"dropped_pairs": int(stream.get("dropped_pairs", -1)),
			"flags": int(stream.get("flags", -1))
		}
	}
	_stage = "teardown"
	return {}

func _advance_reject(limits: Dictionary) -> Dictionary:
	if _cache.get_committed_view_state(VIEW_ID) != null:
		return _error("view_committed_above_approved_ceiling", {
			"configured_ceiling": _configured_ceiling
		})
	var telemetry: Dictionary = _cache.get_latest_telemetry()
	var error_id := String(telemetry.get("error_id", ""))
	if (
		error_id == "GDGS_GROUP_ADMISSION_PENDING"
		and bool(telemetry.get("pending", false))
	):
		return {}
	if error_id != "GDGS_PAIR_CAPACITY_EXCEEDED":
		if error_id.is_empty():
			return {}
		return _error("unexpected_rejection_error_id", telemetry)
	if (
		int(telemetry.get("pair_capacity", -1)) != 3
		or int(telemetry.get("requested_pairs", -1)) != 4
		or int(telemetry.get("admitted_pairs", -1)) != 0
		or int(telemetry.get("emitted_pairs", -1)) != 0
		or int(telemetry.get("rejected_pairs", -1)) != 4
		or int(telemetry.get("flags", 0)) == 0
	):
		return _error("rejection_detail_unexpected", telemetry)
	_rejection_frames += 1
	if _rejection_frames < REQUIRED_REJECTION_FRAMES:
		return {}
	var residency: Dictionary = _cache.get_residency_snapshot()
	_outcome_evidence = {
		"decision": "atomically_rejected_one_byte_below_required_capacity",
		"error_id": error_id,
		"minimum_usable_workspace_bytes":
			EXPECTED_VIEW_WORKSPACE_BYTES,
		"effective_layout_budget_bytes":
			WORKSPACE_BUDGET_BYTES - 1,
		"pair_capacity": int(telemetry["pair_capacity"]),
		"requested_pairs": int(telemetry["requested_pairs"]),
		"admitted_pairs": int(telemetry["admitted_pairs"]),
		"emitted_pairs": int(telemetry["emitted_pairs"]),
		"rejected_pairs": int(telemetry["rejected_pairs"]),
		"flags": int(telemetry["flags"]),
		"configured_ceiling": _configured_ceiling,
		"shortfall_bytes":
			EXPECTED_VIEW_WORKSPACE_BYTES - _configured_ceiling,
		"derived_sort_workspace_bytes_per_view": int(
			limits["sort_workspace_bytes_per_view"]
		),
		"rejection_frames": _rejection_frames,
		"view_committed": false,
		"committed_view_count": int(
			residency.get("committed_view_count", 0)
		)
	}
	_stage = "teardown"
	return {}

func _advance_teardown() -> Dictionary:
	for reference: ReferenceNode in _references:
		_registry.unregister_reference(reference)
	_references.clear()
	_renderer.render_for_compositor(
		_cache,
		_registry,
		TEXTURE_SIZE,
		Transform3D.IDENTITY,
		_projection,
		Vector3.ZERO,
		VIEW_ID,
		VIEW_GENERATION,
		0.5
	)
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
		"view_committed": (
			_cache.get_committed_view_state(VIEW_ID) != null
		),
		"terminal_zero": bool(native.get("terminal_zero", false))
	}
	if (
		_teardown_evidence["page_count"] != 0
		or _teardown_evidence["physical_resident_page_count"] != 0
		or _teardown_evidence["physical_retiring_page_count"] != 0
		or _teardown_evidence["pending_completion_proofs"] != 0
		or bool(_teardown_evidence["view_committed"])
		or not bool(_teardown_evidence["terminal_zero"])
	):
		return _error("teardown_not_terminal_zero", _teardown_evidence)
	return {"result": _teardown_evidence}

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
				"configuration": _configure_evidence,
				"outcome": _outcome_evidence,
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
		"[gdspatial-gaussian-workspace-limit] FAIL %s %s" % [
			reason,
			JSON.stringify(detail)
		]
	)
	get_tree().quit(1)
