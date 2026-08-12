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

const RUNTIME_SINGLETON := &"GDSpatialGaussianRuntimeInternal"
const DEVICE_IDENTITY := "GodotRenderingServer.main"
const VIEW_ID := "dg5b-budget-limits-view"
const VIEW_GENERATION := 1
const TEXTURE_SIZE := Vector2i(64, 64)
const RESIDENT_LIMIT_BYTES := 32_768
const STAGING_LIMIT_BYTES := 8_192
const TRANSITION_LIMIT_BYTES := 8_192
const WORKSPACE_EXACT_BYTES := 17_904
const WORKSPACE_FIXED_BYTES := 332
const WORKSPACE_FIXED_ONE_BYTE_UNDER := WORKSPACE_FIXED_BYTES - 1

class ReferenceNode:
	extends Node3D

	var gaussian: Resource
	var owner_identity := ""

	func get_active_gaussian() -> Resource:
		return gaussian

	func get_gaussian_reference_source() -> String:
		return "tileset"

	func get_gaussian_owner_identity() -> String:
		return owner_identity

var _runtime: Object
var _registry = WorldRegistryScript.new()
var _cache = PagedCacheScript.new()
var _renderer = PagedRendererScript.new()
var _reference: ReferenceNode
var _stage := "configure"
var _render_step_pending := false
var _frame_count := 0
var _evidence: Dictionary = {}
var _paced_staging_candidates: Array[Dictionary] = []
var _paced_staging_peak_bytes := 0
var _paced_staging_frame_count := 0
var _projection := Projection.create_perspective(
	60.0,
	1.0,
	0.1,
	100.0
)

func _process(_delta: float) -> void:
	_frame_count += 1
	if _frame_count > 900:
		_fail("timeout", {
			"stage": _stage,
			"cache": _cache.get_residency_snapshot()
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
			return _configure_and_run_native_limits()

		"staging_paced_group":
			var residency_error := _cache.ensure_resident_pages(
				_paced_staging_candidates
			)
			var snapshot := _cache.get_residency_snapshot()
			var native: Dictionary = snapshot.get(
				"native_snapshot",
				{}
			)
			_paced_staging_frame_count += 1
			_paced_staging_peak_bytes = maxi(
				_paced_staging_peak_bytes,
				int(
					native.get(
						"staging_committed_bytes",
						0
					)
				)
			)
			if (
				residency_error != OK
				and residency_error != ERR_BUSY
			):
				return _error(
					"paced_staging_admission_failed",
					{
						"error": _cache.get_last_error(),
						"snapshot": snapshot
					}
				)
			if (
				int(
					native.get(
						"staging_committed_bytes",
						-1
					)
				) > STAGING_LIMIT_BYTES
				or int(
					snapshot.get(
						"uploading_page_count",
						-1
					)
				) > 1
			):
				return _error(
					"paced_staging_limit_exceeded",
					snapshot
				)
			if not _cache.resident_pages_ready(
				_paced_staging_candidates
			):
				return {}
			if (
				int(snapshot.get("ready_page_count", -1)) != 4
				or int(
					native.get(
						"staging_committed_bytes",
						-1
					)
				) != 0
			):
				return _error(
					"paced_staging_group_not_complete",
					snapshot
				)
			var retirement_error := _cache.commit_resident_pages([])
			if retirement_error != OK:
				return _error(
					"paced_staging_retirement_failed",
					_cache.get_last_error()
				)
			_evidence["paced_staging"] = {
				"frame_count": _paced_staging_frame_count,
				"peak_staging_bytes":
					_paced_staging_peak_bytes,
				"ready_page_count":
					snapshot.get("ready_page_count", -1),
				"maximum_uploading_page_count": 1
			}
			_stage = "staging_paced_cleanup"
			return {}

		"staging_paced_cleanup":
			_cache.poll_native_runtime()
			var snapshot := _cache.get_residency_snapshot()
			var native: Dictionary = snapshot.get(
				"native_snapshot",
				{}
			)
			if (
				int(snapshot.get("page_count", -1)) != 0
				or int(
					snapshot.get(
						"retiring_page_count",
						-1
					)
				) != 0
				or int(
					native.get(
						"physical_resident_page_count",
						-1
					)
				) != 0
				or int(
					native.get(
						"physical_retiring_page_count",
						-1
					)
				) != 0
			):
				return {}
			return {
				"staging_paced_pass":
					_evidence["paced_staging"]
			}

		"workspace_exact":
			var rendered := _render()
			if rendered.is_empty():
				return {}
			var admission: Dictionary = rendered.get("admission", {})
			if not bool(admission.get("accepted", false)):
				return _error("workspace_exact_render_rejected", rendered)
			var state = _cache.get_committed_view_state(VIEW_ID)
			if (
				state == null
				or int(state.workspace_layout.get("total_bytes", -1))
					!= WORKSPACE_EXACT_BYTES
				or int(state.workspace_layout.get("pair_capacity", -1))
					!= 4
			):
				return _error(
					"workspace_exact_boundary_mismatch",
					{
						"rendered": rendered,
						"layout": (
							{}
							if state == null
							else state.workspace_layout
						)
					}
				)
			var snapshot := _cache.get_residency_snapshot()
			if (
				int(snapshot.get("ready_page_count", -1)) != 1
				or int(snapshot.get("uploading_page_count", -1)) != 0
				or int(snapshot.get("candidate_view_count", -1)) != 0
			):
				return _error(
					"workspace_exact_state_invalid",
					snapshot
				)
			return {
				"workspace_exact_pass": {
					"layout": state.workspace_layout.duplicate(true),
					"snapshot": snapshot
				}
			}

		"workspace_one_under":
			var rendered := _render()
			if not rendered.is_empty():
				return _error(
					"workspace_one_under_rendered",
					rendered
				)
			var last_error := _cache.get_last_error()
			if (
				String(last_error.get("error_id", ""))
					!= "GDGS_WORKSPACE_BUDGET_EXHAUSTED"
			):
				return {}
			var snapshot := _cache.get_residency_snapshot()
			if (
				int(snapshot.get("ready_page_count", -1)) != 1
				or int(snapshot.get("uploading_page_count", -1)) != 0
				or int(snapshot.get("candidate_view_count", -1)) != 0
				or int(snapshot.get("view_count", -1)) != 0
			):
				return _error(
					"workspace_rejection_left_partial_state",
					snapshot
				)
			return {
				"workspace_rejection_pass": {
					"error": last_error,
					"snapshot": snapshot
				}
			}

		"shutdown":
			_cache.poll_native_runtime()
			var native: Dictionary = _runtime.call(&"snapshot")
			if String(native.get("phase", "")) != "destroyed":
				return {}
			if (
				not bool(native.get("terminal_zero", false))
				or bool(native.get("transition_active", true))
				or int(native.get("page_count", -1)) != 0
				or int(native.get("staging_committed_bytes", -1)) != 0
				or int(native.get("pending_upload_slice_count", -1)) != 0
				or int(native.get("pending_readiness", -1)) != 0
			):
				return _error("terminal_not_zero", native)
			return {"shutdown_complete": native}
	return {}

func _configure_and_run_native_limits() -> Dictionary:
	if not Engine.has_singleton(RUNTIME_SINGLETON):
		return _error("native_runtime_missing")
	_runtime = Engine.get_singleton(RUNTIME_SINGLETON)
	var configured: Dictionary = _runtime.call(
		&"configure_fragmentation_profile_for_test",
		DEVICE_IDENTITY
	)
	if not bool(configured.get("accepted", false)):
		return _error("test_profile_rejected", configured)

	var transition_exact: Dictionary = _runtime.call(
		&"reserve_transition_budget",
		"dg5b-transition-exact",
		_transition_measurement(4_095)
	)
	if (
		not bool(transition_exact.get("accepted", false))
		or String(transition_exact.get("status", "")) != "ACCEPTED"
		or int(
			transition_exact.get(
				"required_transition_reserve",
				-1
			)
		) != TRANSITION_LIMIT_BYTES
	):
		return _error(
			"transition_exact_boundary_rejected",
			transition_exact
		)
	var transition_exact_snapshot: Dictionary = _runtime.call(&"snapshot")
	if (
		not bool(
			transition_exact_snapshot.get(
				"transition_active",
				false
			)
		)
		or int(
			(transition_exact_snapshot.get(
				"transition_ledger",
				{}
			) as Dictionary).get(
				"current_transition_delta",
				-1
			)
		) != TRANSITION_LIMIT_BYTES
	):
		return _error(
			"transition_exact_ledger_mismatch",
			transition_exact_snapshot
		)
	var transition_cancelled: Dictionary = _runtime.call(
		&"cancel_transition_budget",
		"dg5b-transition-exact"
	)
	if not bool(transition_cancelled.get("accepted", false)):
		return _error(
			"transition_exact_cancel_failed",
			transition_cancelled
		)
	var transition_over: Dictionary = _runtime.call(
		&"reserve_transition_budget",
		"dg5b-transition-over",
		_transition_measurement(4_096)
	)
	var transition_after: Dictionary = _runtime.call(&"snapshot")
	if (
		bool(transition_over.get("accepted", true))
		or String(transition_over.get("status", ""))
			!= "BUDGET_EXCEEDED"
		or int(
			transition_over.get(
				"required_transition_reserve",
				-1
			)
		) != TRANSITION_LIMIT_BYTES + 1
		or bool(transition_after.get("transition_active", true))
		or int(transition_after.get("page_count", -1)) != 0
	):
		return _error(
			"transition_limit_contract",
			{
				"exact": transition_exact,
				"cancelled": transition_cancelled,
				"over": transition_over,
				"after": transition_after
			}
		)

	var resident_exact_definitions := _page_definitions(4, 4_800)
	var resident_exact: Dictionary = _runtime.call(
		&"preflight_page_group",
		resident_exact_definitions
	)
	var resident_over: Dictionary = _runtime.call(
		&"preflight_page_group",
		_page_definitions(5, 4_800)
	)
	var resident_after: Dictionary = _runtime.call(&"snapshot")
	if (
		not bool(resident_exact.get("accepted", false))
		or int(resident_exact.get("incoming_class_bytes", -1))
			!= RESIDENT_LIMIT_BYTES
		or bool(resident_over.get("accepted", true))
		or String(resident_over.get("status", ""))
			!= "BUDGET_EXCEEDED"
		or int(resident_over.get("requested_page_count", -1)) != 5
		or int(resident_over.get("incoming_page_count", -1)) != 4
		or int(resident_over.get("incoming_class_bytes", -1))
			!= RESIDENT_LIMIT_BYTES
		or int(resident_after.get("page_count", -1)) != 0
		or int(resident_after.get("active_pages", -1)) != 0
		or int(resident_after.get("physical_resident_page_count", -1))
			!= 0
		or int(resident_after.get("budget_rejection_count", 0)) < 1
	):
		return _error(
			"resident_limit_contract",
			{
				"exact": resident_exact,
				"over": resident_over,
				"after": resident_after
			}
		)

	var staging_pages: Array[Dictionary] = []
	for definition: Dictionary in [
		{"identity": "dg5b-staging-large", "points": 32},
		{"identity": "dg5b-staging-small-a", "points": 1},
		{"identity": "dg5b-staging-small-b", "points": 1}
	]:
		var staged := _admit_and_enqueue(
			String(definition["identity"]),
			int(definition["points"])
		)
		if not bool(staged.get("accepted", false)):
			return _error("staging_exact_enqueue_failed", staged)
		staging_pages.push_back(staged)
	var staging_exact: Dictionary = _runtime.call(&"snapshot")
	if (
		int(staging_exact.get("staging_committed_bytes", -1))
			!= STAGING_LIMIT_BYTES
		or int(staging_exact.get("active_pages", -1)) != 3
		or int(staging_exact.get("pending_readiness", -1)) != 0
	):
		return _error(
			"staging_exact_boundary_mismatch",
			staging_exact
		)

	var staging_over := _admit_and_enqueue(
		"dg5b-staging-over",
		1
	)
	var staging_over_snapshot: Dictionary = _runtime.call(&"snapshot")
	if (
		bool(staging_over.get("accepted", true))
		or String(
			(staging_over.get("enqueue", {}) as Dictionary).get(
				"status",
				""
			)
		) != "STAGING_EXCEEDED"
		or int(
			staging_over_snapshot.get(
				"staging_committed_bytes",
				-1
			)
		) != STAGING_LIMIT_BYTES
		or int(staging_over_snapshot.get("active_pages", -1)) != 4
	):
		return _error(
			"staging_limit_contract",
			{
				"over": staging_over,
				"snapshot": staging_over_snapshot
			}
		)
	staging_pages.push_back(staging_over)
	for index in range(staging_pages.size() - 1, -1, -1):
		var page: Dictionary = staging_pages[index]
		var abandoned: Dictionary = _runtime.call(
			&"abandon_unsubmitted_page",
			page["identity"],
			page["generation"]
		)
		if not bool(abandoned.get("accepted", false)):
			return _error(
				"staging_cleanup_failed",
				{"page": page, "result": abandoned}
			)
	var staging_after: Dictionary = _runtime.call(&"snapshot")
	if (
		int(staging_after.get("page_count", -1)) != 0
		or int(staging_after.get("active_pages", -1)) != 0
		or int(staging_after.get("staging_committed_bytes", -1))
			!= 0
		or int(staging_after.get("upload_binding_count", -1)) != 0
		or int(staging_after.get("pending_upload_slice_count", -1))
			!= 0
	):
		return _error(
			"staging_cleanup_not_reconciled",
			staging_after
		)

	_evidence["transition"] = {
		"exact": transition_exact,
		"cancelled": transition_cancelled,
		"over": transition_over,
		"after": transition_after
	}
	_evidence["resident"] = {
		"exact": resident_exact,
		"over": resident_over,
		"after": resident_after
	}
	_evidence["staging"] = {
		"exact": staging_exact,
		"over": staging_over,
		"over_snapshot": staging_over_snapshot,
		"after": staging_after
	}
	return {"native_limits_pass": true}

func _transition_measurement(
	staging_bytes: int
) -> Dictionary:
	return {
		"retained_active_page": {
			"identity": "retained-page",
			"bytes": 256
		},
		"other_non_transition_resident_pages": [],
		"outgoing_per_view_workspace": {
			"identity": "no-outgoing-view",
			"bytes": 0
		},
		"existing_per_view_workspaces": [],
		"replacement_per_view_workspaces": [],
		"incoming_replacement_page": {
			"identity": "incoming-page",
			"bytes": 3_840
		},
		"incoming_replacement_aligned_bytes": 4_096,
		"upload_staging": {
			"identity": "incoming-upload",
			"bytes": staging_bytes
		},
		"incremental_per_view_transition_workspaces": [],
		"transition_metadata": {
			"identity": "transition-metadata",
			"bytes": 1
		}
	}

func _page_definitions(
	count: int,
	unaligned_bytes: int
) -> Array[Dictionary]:
	var definitions: Array[Dictionary] = []
	for index in count:
		definitions.push_back({
			"content_identity": "resident-preflight-%d" % index,
			"content_hash": "resident-hash-%d" % index,
			"layout_version": 1,
			"shader_version": 1,
			"unaligned_bytes": unaligned_bytes
		})
	return definitions

func _admit_and_enqueue(
	identity: String,
	point_count: int
) -> Dictionary:
	var payload := _make_payload(point_count, -3.0)
	var admitted: Dictionary = _runtime.call(
		&"admit_page",
		identity,
		"%s-hash" % identity,
		1,
		1,
		1,
		point_count,
		Vector3(-0.1, -0.1, -3.1),
		Vector3(0.1, 0.1, -2.9),
		"model_local_meters",
		payload
	)
	if not bool(admitted.get("accepted", false)):
		return {
			"accepted": false,
			"identity": identity,
			"admission": admitted
		}
	var generation := int(admitted.get("generation", 0))
	var enqueued: Dictionary = _runtime.call(
		&"enqueue_upload",
		"%s-upload" % identity,
		identity,
		generation,
		payload.size()
	)
	return {
		"accepted": bool(enqueued.get("accepted", false)),
		"identity": identity,
		"generation": generation,
		"bytes": payload.size(),
		"admission": admitted,
		"enqueue": enqueued
	}

func _page_candidate(
	page_id: int,
	identity: String,
	point_count: int
) -> Dictionary:
	var payload := _make_payload(point_count, -3.0)
	return {
		"page_id": page_id,
		"content_identity": identity,
		"content_hash": "%s-hash" % identity,
		"schema_version": 1,
		"layout_version": 1,
		"shader_version": 1,
		"point_count": point_count,
		"aabb_min": Vector3(-0.1, -0.1, -3.1),
		"aabb_max": Vector3(0.1, 0.1, -2.9),
		"coordinate_space": "model_local_meters",
		"unaligned_bytes": payload.size(),
		"point_data_byte": payload
	}

func _make_reference() -> ReferenceNode:
	var node := ReferenceNode.new()
	node.owner_identity = "dg5b-workspace-page"
	node.gaussian = GaussianResourceScript.new()
	node.gaussian.point_count = 1
	node.gaussian.point_data_byte = _make_payload(1, -3.0)
	node.gaussian.aabb = AABB(
		Vector3(-0.1, -0.1, -3.1),
		Vector3(0.2, 0.2, 0.2)
	)
	return node

func _make_payload(
	point_count: int,
	depth: float
) -> PackedByteArray:
	var values := PackedFloat32Array()
	values.resize(point_count * 60)
	for point_index in point_count:
		var base := point_index * 60
		values[base] = float(point_index % 4) * 0.002
		values[base + 1] = float(point_index / 4) * 0.002
		values[base + 2] = depth
		values[base + 3] = -100.0
		values[base + 4] = 0.004
		values[base + 7] = 0.004
		values[base + 9] = 0.004
		values[base + 10] = 0.95
		values[base + 12] = 0.8
		values[base + 13] = 0.4
		values[base + 14] = 0.2
	return values.to_byte_array()

func _render() -> Dictionary:
	return _renderer.render_for_compositor(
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

func _consume_render_step(outcome: Dictionary) -> void:
	_render_step_pending = false
	if outcome.has("reason"):
		_fail(
			String(outcome["reason"]),
			outcome.get("detail", {})
		)
		return
	if bool(outcome.get("native_limits_pass", false)):
		_paced_staging_candidates = [
			_page_candidate(1, "dg5b-paced-staging-large", 32),
			_page_candidate(2, "dg5b-paced-staging-small-a", 1),
			_page_candidate(3, "dg5b-paced-staging-small-b", 1),
			_page_candidate(4, "dg5b-paced-staging-small-c", 1)
		]
		_stage = "staging_paced_group"
		return
	if outcome.has("staging_paced_pass"):
		_reference = _make_reference()
		add_child(_reference)
		_registry.register_reference(_reference)
		if (
			_cache.set_workspace_budget_bytes(
				WORKSPACE_EXACT_BYTES
			) != OK
		):
			_fail("workspace_exact_budget_rejected", {})
			return
		_stage = "workspace_exact"
		return
	if outcome.has("workspace_exact_pass"):
		_evidence["workspace_exact"] = (
			outcome["workspace_exact_pass"]
		)
		if (
			_cache.set_workspace_budget_bytes(
				WORKSPACE_FIXED_ONE_BYTE_UNDER
			) != OK
		):
			_fail("workspace_one_under_budget_rejected", {})
			return
		_stage = "workspace_one_under"
		return
	if outcome.has("workspace_rejection_pass"):
		_evidence["workspace_rejection"] = (
			outcome["workspace_rejection_pass"]
		)
		_registry.unregister_reference(_reference)
		_cache.shutdown()
		_stage = "shutdown"
		return
	if outcome.has("shutdown_complete"):
		print(
			"[gdspatial-gaussian-paged-budget-limits] PASS ",
			JSON.stringify({
				"evidence": _evidence,
				"final": outcome["shutdown_complete"]
			})
		)
		get_tree().quit(0)

func _error(
	reason: String,
	detail: Variant = {}
) -> Dictionary:
	return {"reason": reason, "detail": detail}

func _fail(reason: String, detail: Variant) -> void:
	push_error(
		"[gdspatial-gaussian-paged-budget-limits] FAIL %s %s" % [
			reason,
			JSON.stringify(detail)
		]
	)
	get_tree().quit(1)
