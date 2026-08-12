extends Node3D

const GaussianResourceScript := preload(
	"res://addons/gdgs/runtime/resources/gaussian_resource.gd"
)
const WorldRegistryScript := preload(
	"res://addons/gdgs/runtime/render/gaussian_world_registry.gd"
)
const PagedCacheScript := preload(
	"res://addons/gdgs/runtime/render/gaussian_paged_gpu_state_cache.gd"
)
const PagedRendererScript := preload(
	"res://addons/gdgs/runtime/render/gaussian_paged_renderer.gd"
)

const VIEW_ID := "dg5b-deferred-cleanup-view"
const VIEW_GENERATION := 1
const TEXTURE_SIZE := Vector2i(64, 64)
const WORKSPACE_BUDGET_BYTES := 18_320
const FRAME_LIMIT := 900
const MARKER := "[gdspatial-gaussian-deferred-cleanup] PASS "

class ReferenceNode:
	extends Node3D

	var gaussian: Resource

	func get_active_gaussian() -> Resource:
		return gaussian

	func get_gaussian_reference_source() -> String:
		return "tileset"

	func get_gaussian_owner_identity() -> String:
		return "deferred-cleanup-owner"

	func is_gaussian_selected_for_view(
		_view_identity: String
	) -> bool:
		return true

	func get_gaussian_selection_generation(
		_view_identity: String
	) -> int:
		return 1

var _registry = WorldRegistryScript.new()
var _cache = PagedCacheScript.new()
var _renderer = PagedRendererScript.new()
var _reference := ReferenceNode.new()
var _projection := Projection.create_perspective(
	60.0,
	1.0,
	0.1,
	100.0
)
var _camera_transform := Transform3D.IDENTITY
var _camera_world_position := Vector3.ZERO
var _stage := "baseline"
var _render_step_pending := false
var _frame_count := 0
var _evidence: Dictionary = {}

func _ready() -> void:
	if (
		_cache.set_workspace_budget_bytes(
			WORKSPACE_BUDGET_BYTES
		) != OK
	):
		_fail("workspace_budget_rejected", {})
		return
	_reference.gaussian = _make_resource()
	add_child(_reference)
	_registry.register_reference(_reference)

func _process(_delta: float) -> void:
	_frame_count += 1
	if _frame_count > FRAME_LIMIT:
		_fail(
			"timeout",
			{
				"stage": _stage,
				"residency": _cache.get_residency_snapshot()
			}
		)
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
			var rendered := _render_current_camera()
			var committed = _cache.get_committed_view_state(VIEW_ID)
			if (
				rendered.is_empty()
				or committed == null
				or not committed.last_complete_camera_valid
				or _cache.is_group_admission_pending(committed)
			):
				return {}
			_evidence["baseline"] = {
				"view_generation": committed.view_generation,
				"workspace_bytes":
					committed.accounted_workspace_bytes
			}
			_stage = "arm_pending_cleanup"
			return {}

		"arm_pending_cleanup":
			_camera_transform = Transform3D(
				Basis.IDENTITY,
				Vector3(0.25, 0.0, 0.0)
			)
			_camera_world_position = Vector3(0.25, 0.0, 0.0)
			var refreshed := _render_current_camera()
			var committed = _cache.get_committed_view_state(VIEW_ID)
			if (
				refreshed.is_empty()
				or committed == null
				or not _cache.is_group_admission_pending(committed)
			):
				return _error(
					"committed_refresh_did_not_arm_readback",
					{
						"rendered": refreshed,
						"residency":
							_cache.get_residency_snapshot()
					}
				)
			_cache.commit_empty_view(VIEW_ID)
			var deferred_before: Dictionary = (
				_cache.get_residency_snapshot()
			)
			var immediate_reload := _render_current_camera()
			var deferred_after: Dictionary = (
				_cache.get_residency_snapshot()
			)
			var last_error: Dictionary = (
				_cache.get_last_error()
			)
			_evidence["immediate_reload"] = {
				"before": _cleanup_summary(deferred_before),
				"after": _cleanup_summary(deferred_after),
				"rendered_empty": immediate_reload.is_empty(),
				"error_id": String(
					last_error.get("error_id", "")
				)
			}
			if (
				int(
					deferred_before.get(
						"deferred_view_cleanup_count",
						0
					)
				) != 1
			):
				return _error(
					"deferred_cleanup_not_observed",
					_evidence["immediate_reload"]
				)
			if (
				int(
					deferred_after.get(
						"candidate_view_count",
						0
					)
				) != 0
			):
				return _error(
					"new_workspace_allocated_while_cleanup_pending",
					_evidence["immediate_reload"]
				)
			if (
				String(last_error.get("error_id", ""))
				!= "GDGS_DEFERRED_VIEW_CLEANUP_PENDING"
			):
				return _error(
					"deferred_cleanup_did_not_fail_closed",
					_evidence["immediate_reload"]
				)
			_stage = "await_cleanup"
			return {}

		"await_cleanup":
			_cache.poll_native_runtime()
			var snapshot: Dictionary = (
				_cache.get_residency_snapshot()
			)
			if (
				int(
					snapshot.get(
						"deferred_view_cleanup_count",
						0
					)
				) > 0
			):
				return {}
			var rendered := _render_current_camera()
			var committed = _cache.get_committed_view_state(VIEW_ID)
			if (
				rendered.is_empty()
				or committed == null
				or not committed.last_complete_camera_valid
				or _cache.is_group_admission_pending(committed)
			):
				return {}
			_evidence["recovered"] = {
				"cleanup": _cleanup_summary(
					_cache.get_residency_snapshot()
				),
				"camera_world_position":
					committed.last_complete_camera_world_position
			}
			_stage = "teardown"
			return {}

		"teardown":
			_registry.unregister_reference(_reference)
			_renderer.render_for_compositor(
				_cache,
				_registry,
				TEXTURE_SIZE,
				_camera_transform,
				_projection,
				_camera_world_position,
				VIEW_ID,
				VIEW_GENERATION,
				0.5
			)
			_cache.shutdown()
			_stage = "terminal"
			return {}

		"terminal":
			_cache.poll_native_runtime()
			var snapshot: Dictionary = (
				_cache.get_residency_snapshot()
			)
			var native: Dictionary = snapshot.get(
				"native_snapshot",
				{}
			)
			if String(native.get("phase", "")) != "destroyed":
				return {}
			if (
				not bool(native.get("terminal_zero", false))
				or int(
					snapshot.get(
						"deferred_view_cleanup_count",
						-1
					)
				) != 0
				or int(snapshot.get("page_count", -1)) != 0
			):
				return _error("terminal_not_zero", snapshot)
			_evidence["terminal"] = {
				"phase": native.get("phase", ""),
				"terminal_zero":
					native.get("terminal_zero", false),
				"deferred_view_cleanup_count":
					snapshot.get(
						"deferred_view_cleanup_count",
						-1
					)
			}
			return {"result": _evidence}
	return {}

func _render_current_camera() -> Dictionary:
	return _renderer.render_for_compositor(
		_cache,
		_registry,
		TEXTURE_SIZE,
		_camera_transform,
		_projection,
		_camera_world_position,
		VIEW_ID,
		VIEW_GENERATION,
		0.5
	)

func _cleanup_summary(snapshot: Dictionary) -> Dictionary:
	return {
		"view_count": int(snapshot.get("view_count", -1)),
		"candidate_view_count": int(
			snapshot.get("candidate_view_count", -1)
		),
		"deferred_view_cleanup_count": int(
			snapshot.get("deferred_view_cleanup_count", -1)
		),
		"deferred_view_workspace_bytes": int(
			snapshot.get("deferred_view_workspace_bytes", -1)
		)
	}

func _make_resource() -> Resource:
	var values := PackedFloat32Array()
	values.resize(60)
	values[2] = -3.0
	values[3] = -100.0
	values[4] = 0.004
	values[7] = 0.004
	values[9] = 0.004
	values[10] = 0.95
	values[12] = 0.8
	values[13] = 0.4
	values[14] = 0.2
	var resource = GaussianResourceScript.new()
	resource.point_count = 1
	resource.point_data_byte = values.to_byte_array()
	resource.aabb = AABB(
		Vector3(0.0, 0.0, -3.0),
		Vector3(0.01, 0.01, 0.01)
	)
	return resource

func _consume_render_step(outcome: Dictionary) -> void:
	_render_step_pending = false
	if outcome.has("reason"):
		_fail(
			String(outcome["reason"]),
			outcome.get("detail", {})
		)
		return
	if outcome.has("result"):
		print(MARKER, JSON.stringify(outcome["result"]))
		get_tree().quit(0)

func _error(
	reason: String,
	detail: Variant = {}
) -> Dictionary:
	return {
		"reason": reason,
		"detail": detail
	}

func _fail(reason: String, detail: Variant) -> void:
	push_error(
		"[gdspatial-gaussian-deferred-cleanup] FAIL %s %s" % [
			reason,
			JSON.stringify(detail)
		]
	)
	get_tree().quit(1)
