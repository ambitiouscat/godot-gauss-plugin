extends Node3D

# Task 5.8: overlapping transitions from two worlds, two views and two tilesets
# on one RenderingDevice.
#
# The per-transition ledger documents itself as covering "one atomic
# selected-set replacement", with multi-transition device aggregation layered
# above. This exercises that layer: two transitions are reserved concurrently
# against one device, a shared immutable page is counted once while each view's
# workspace is counted separately, and a third request that would overcommit is
# refused against the same atomic aggregate rather than a stale one.
#
# The reservations are driven at the native boundary because the GDScript cache
# owns a single in-flight transition by design; the device aggregate is what
# this task is about, and it lives in the runtime.

const WorldRegistryScript := preload("res://addons/gdgs/runtime/render/gaussian_world_registry.gd")
const PagedCacheScript := preload("res://addons/gdgs/runtime/render/gaussian_paged_gpu_state_cache.gd")
const PagedRendererScript := preload("res://addons/gdgs/runtime/render/gaussian_paged_renderer.gd")
const GaussianResourceScript := preload("res://addons/gdgs/runtime/resources/gaussian_resource.gd")

const MARKER := "[gdspatial-gaussian-concurrent-transition] PASS "
const RUNTIME_SINGLETON := &"GDSpatialGaussianRuntimeInternal"
const DEVICE_IDENTITY := "GodotRenderingServer.main"

const VIEW_ID := "dg5b-concurrent-bootstrap-view"
const VIEW_GENERATION := 1
const SELECTION_GENERATION := 1
const TEXTURE_SIZE := Vector2i(32, 32)
const WORKSPACE_BUDGET_BYTES := 131_072
const FRAME_LIMIT := 900

# Known limits so the overcommit case can be sized exactly rather than guessed.
const TOTAL_DEVICE_BUDGET := 4_194_304
const TRANSITION_RESERVE_LIMIT := 2_097_152
const POOL_RESIDENT := 1_048_576
const POOL_STAGING := 262_144
const POOL_QUARANTINE := 262_144
const POOL_WORKSPACE := 262_144
const POOL_MAX_VIEWS := 2

# One immutable page referenced by both transitions. Identical identity is what
# makes the aggregate able to count it once.
const SHARED_PAGE_IDENTITY := "dg5b-shared-immutable-page"
const SHARED_PAGE_BYTES := 262_144

const WORLD_A := "dg5b-world-a"
const WORLD_B := "dg5b-world-b"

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

var _configure_evidence: Dictionary = {}
var _reservations: Array[Dictionary] = []
var _overcommit: Dictionary = {}
var _concurrency_evidence: Dictionary = {}
var _release_evidence: Dictionary = {}
var _teardown_evidence: Dictionary = {}

func _ready() -> void:
	if _cache.set_workspace_budget_bytes(WORKSPACE_BUDGET_BYTES) != OK:
		_fail("workspace_budget_rejected", {})
		return
	_add_reference(
		"concurrent-bootstrap",
		[Vector3(0.0, 0.0, -3.0)],
		Vector3(0.5, 0.6, 0.9)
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
		"configure":
			return _advance_configure()
		"concurrent":
			return _advance_concurrent()
		"release":
			return _advance_release()
		"teardown":
			return _advance_teardown()
		"await_terminal":
			return _advance_await_terminal()
	return {}

func _native() -> Object:
	if not Engine.has_singleton(RUNTIME_SINGLETON):
		return null
	return Engine.get_singleton(RUNTIME_SINGLETON)

func _advance_configure() -> Dictionary:
	var native: Object = _native()
	if native == null:
		return _error("native_runtime_missing", {})
	var configured: Dictionary = native.call(
		&"configure_budget_boundary_for_test",
		DEVICE_IDENTITY,
		TOTAL_DEVICE_BUDGET,
		TRANSITION_RESERVE_LIMIT,
		POOL_RESIDENT,
		POOL_STAGING,
		POOL_QUARANTINE,
		POOL_WORKSPACE,
		POOL_MAX_VIEWS
	)
	if not bool(configured.get("accepted", false)):
		return _error("configuration_failed", configured)
	_configure_evidence = {
		"total_device_budget_bytes": TOTAL_DEVICE_BUDGET,
		"transition_reserve_limit_bytes": TRANSITION_RESERVE_LIMIT,
		"maximum_active_views": POOL_MAX_VIEWS
	}
	_stage = "concurrent"
	return {}

# Builds a measurement for one world/view/tileset. `shared` decides whether the
# transition references the common immutable page, which is how the aggregate's
# dedup is exercised.
func _measurement(
	transition_identity: String,
	world: String,
	view_workspace_bytes: int,
	incoming_bytes: int,
	include_shared_page: bool
) -> Dictionary:
	var other_resident: Array = []
	if include_shared_page:
		other_resident.push_back({
			"identity": SHARED_PAGE_IDENTITY,
			"bytes": SHARED_PAGE_BYTES
		})
	return {
		"retained_active_page": {
			"identity": "%s.outgoing-pages" % transition_identity,
			"bytes": 65_536
		},
		"other_non_transition_resident_pages": other_resident,
		"outgoing_per_view_workspace": {
			"identity": "%s.outgoing-view" % transition_identity,
			"bytes": view_workspace_bytes
		},
		"existing_per_view_workspaces": [],
		"replacement_per_view_workspaces": [{
			"identity": "%s.replacement-view" % transition_identity,
			"bytes": view_workspace_bytes
		}],
		"incoming_replacement_page": {
			"identity": "%s.incoming-pages" % transition_identity,
			"bytes": incoming_bytes
		},
		"incoming_replacement_aligned_bytes": incoming_bytes,
		"upload_staging": {
			"identity": "%s.upload-staging" % transition_identity,
			"bytes": 16_384
		},
		"incremental_per_view_transition_workspaces": [],
		"transition_metadata": {
			"identity": "%s.metadata" % transition_identity,
			"bytes": 1_024
		},
		"category_membership": {
			"world": world
		}
	}

func _advance_concurrent() -> Dictionary:
	var native: Object = _native()
	if native == null:
		return _error("native_runtime_missing", {})

	# Two overlapping transitions: different worlds, different views, different
	# tilesets, both referencing the same immutable page.
	var first := "dg5b-transition-world-a-view-a-tileset-a"
	var second := "dg5b-transition-world-b-view-b-tileset-b"

	var reserved_a: Dictionary = native.call(
		&"reserve_transition_budget",
		first,
		_measurement(first, WORLD_A, 131_072, 262_144, true)
	)
	if not bool(reserved_a.get("accepted", false)):
		return _error("first_transition_rejected", reserved_a)

	var reserved_b: Dictionary = native.call(
		&"reserve_transition_budget",
		second,
		_measurement(second, WORLD_B, 98_304, 262_144, true)
	)
	if not bool(reserved_b.get("accepted", false)):
		return _error("second_transition_rejected", reserved_b)

	var aggregate_a: Dictionary = reserved_a.get("device_aggregate", {})
	var aggregate_b: Dictionary = reserved_b.get("device_aggregate", {})

	# The second request must have seen the first already in the aggregate,
	# which is what rules out admission from a stale pre-insert snapshot.
	if (
		int(aggregate_b.get("active_transitions_before", -1)) != 1
		or int(aggregate_a.get("active_transitions_before", -1)) != 0
	):
		return _error("second_request_saw_stale_device", {
			"first": aggregate_a,
			"second": aggregate_b
		})
	if (
		int(aggregate_b.get("generation", -1))
		<= int(aggregate_a.get("generation", -1))
	):
		return _error("aggregate_generation_did_not_advance", {
			"first": aggregate_a,
			"second": aggregate_b
		})
	# The shared page appears in both measurements, so the second aggregate must
	# report it as counted once rather than twice.
	if int(aggregate_b.get("shared_entries_counted_once", 0)) < 1:
		return _error("shared_page_not_deduplicated", aggregate_b)

	var snapshot: Dictionary = _native_snapshot()
	if int(snapshot.get("active_transition_count", -1)) != 2:
		return _error("two_transitions_not_active", snapshot)
	var live: Dictionary = snapshot.get(
		"device_transition_aggregate",
		{}
	)
	# Counting the shared page twice would add SHARED_PAGE_BYTES; proving the
	# aggregate is below the naive sum is what shows the dedup is real.
	var naive_sum := (
		int(aggregate_b.get("device_peak_bytes", 0))
		+ SHARED_PAGE_BYTES
	)
	if int(live.get("device_peak_bytes", 0)) >= naive_sum:
		return _error("aggregate_counted_shared_page_twice", {
			"live": live,
			"naive_sum": naive_sum
		})

	# A third request that cannot fit must be refused against this same
	# aggregate, not against an empty device.
	var third := "dg5b-transition-overcommit"
	var reserved_c: Dictionary = native.call(
		&"reserve_transition_budget",
		third,
		_measurement(third, WORLD_A, 262_144, 3_145_728, false)
	)
	if bool(reserved_c.get("accepted", false)):
		return _error("overcommit_was_admitted", reserved_c)
	if String(reserved_c.get("status", "")) != "BUDGET_EXCEEDED":
		return _error("overcommit_wrong_status", reserved_c)
	var aggregate_c: Dictionary = reserved_c.get("device_aggregate", {})
	if bool(aggregate_c.get("fits", true)):
		return _error("overcommit_aggregate_claimed_fit", aggregate_c)
	if int(aggregate_c.get("active_transitions_before", -1)) != 2:
		return _error("overcommit_saw_stale_device", aggregate_c)

	var after_reject: Dictionary = _native_snapshot()
	if int(after_reject.get("active_transition_count", -1)) != 2:
		return _error("rejection_changed_active_count", after_reject)

	_reservations = [
		{
			"transition_identity": first,
			"world": WORLD_A,
			"aggregate": aggregate_a
		},
		{
			"transition_identity": second,
			"world": WORLD_B,
			"aggregate": aggregate_b
		}
	]
	_overcommit = {
		"transition_identity": third,
		"status": String(reserved_c.get("status", "")),
		"aggregate": aggregate_c,
		"active_transition_count_unchanged": 2
	}
	_concurrency_evidence = {
		"active_transition_count": 2,
		"device_transition_aggregate": live,
		"shared_page_identity": SHARED_PAGE_IDENTITY,
		"shared_page_bytes": SHARED_PAGE_BYTES,
		"shared_entries_counted_once": int(
			aggregate_b.get("shared_entries_counted_once", 0)
		),
		"naive_double_count_sum": naive_sum,
		"aggregate_generation_after_two": int(
			after_reject.get("transition_aggregate_generation", -1)
		)
	}
	_stage = "release"
	return {}

func _advance_release() -> Dictionary:
	var native: Object = _native()
	if native == null:
		return _error("native_runtime_missing", {})
	var generations: Array = []
	for reservation: Dictionary in _reservations:
		var cancelled: Dictionary = native.call(
			&"cancel_transition_budget",
			String(reservation["transition_identity"])
		)
		if not bool(cancelled.get("accepted", false)):
			return _error("cancel_rejected", cancelled)
		generations.push_back(
			int(
				_native_snapshot().get(
					"transition_aggregate_generation",
					-1
				)
			)
		)
	var snapshot: Dictionary = _native_snapshot()
	if int(snapshot.get("active_transition_count", -1)) != 0:
		return _error("transitions_not_released", snapshot)
	var live: Dictionary = snapshot.get(
		"device_transition_aggregate",
		{}
	)
	if int(live.get("device_peak_bytes", -1)) != 0:
		return _error("aggregate_not_drained", live)
	_release_evidence = {
		"generations_after_each_cancel": generations,
		"active_transition_count": 0,
		"device_peak_bytes": int(live.get("device_peak_bytes", -1))
	}
	_stage = "teardown"
	return {}

func _advance_teardown() -> Dictionary:
	if not _references.is_empty():
		for reference: ReferenceNode in _references:
			_registry.unregister_reference(reference)
		_references.clear()
	# The runtime was configured directly by the boundary hook, not by the
	# cache, so the cache never bound it and `_cache.shutdown()` would leave the
	# native lifecycle running forever. Drive the native shutdown sequence.
	var native: Object = _native()
	if native == null:
		return _error("native_runtime_missing", {})
	var begun: Dictionary = native.call(&"begin_shutdown")
	if not bool(begun.get("accepted", false)):
		return _error("begin_shutdown_rejected", begun)
	_stage = "await_terminal"
	return {}

func _advance_await_terminal() -> Dictionary:
	var native: Object = _native()
	if native == null:
		return _error("native_runtime_missing", {})
	var native_snapshot := _native_snapshot()
	var phase := String(native_snapshot.get("phase", ""))
	if phase == "draining":
		static_cast_ignore(native.call(&"drain"))
		return {}
	if phase == "retired":
		static_cast_ignore(native.call(&"finish_shutdown"))
		return {}
	if phase != "destroyed":
		return {}
	_teardown_evidence = {
		"phase": String(native_snapshot.get("phase", "")),
		"active_transition_count": int(
			native_snapshot.get("active_transition_count", -1)
		),
		"page_count": int(native_snapshot.get("page_count", -1)),
		"pending_completion_proofs": int(
			native_snapshot.get("pending_completion_proofs", -1)
		),
		"terminal_zero": bool(
			native_snapshot.get("terminal_zero", false)
		)
	}
	if (
		_teardown_evidence["active_transition_count"] != 0
		or _teardown_evidence["page_count"] != 0
		or _teardown_evidence["pending_completion_proofs"] != 0
		or not bool(_teardown_evidence["terminal_zero"])
	):
		return _error("teardown_not_terminal_zero", _teardown_evidence)
	return {"result": _teardown_evidence}

func static_cast_ignore(_value: Variant) -> void:
	pass

func _native_snapshot() -> Dictionary:
	var native: Object = _native()
	if native == null:
		return {}
	return native.call(&"snapshot")

func _add_reference(
	owner_identity: String,
	positions: Array[Vector3],
	color: Vector3
) -> void:
	var node := ReferenceNode.new()
	node.owner_identity = owner_identity
	node.gaussian = _make_resource(positions, color)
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
				"reservations": _reservations,
				"concurrency": _concurrency_evidence,
				"overcommit": _overcommit,
				"release": _release_evidence,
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
		"[gdspatial-gaussian-concurrent-transition] FAIL %s %s" % [
			reason,
			JSON.stringify(detail)
		]
	)
	get_tree().quit(1)
