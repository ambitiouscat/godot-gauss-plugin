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
const VIEW_ID := "dg5b-fragmentation-view"
const VIEW_GENERATION := 1
const TEXTURE_SIZE := Vector2i(64, 64)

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

var _registry = WorldRegistryScript.new()
var _cache = PagedCacheScript.new()
var _renderer = PagedRendererScript.new()
var _runtime: Object
var _parent: ReferenceNode
var _candidate: ReferenceNode
var _fillers: Array[Dictionary] = []
var _stage := "configure"
var _render_step_pending := false
var _frame_count := 0
var _baseline: Dictionary = {}
var _projection := Projection.create_perspective(
	60.0,
	1.0,
	0.1,
	100.0
)

func _ready() -> void:
	_parent = _make_reference("retained-parent", 1, -3.0)
	add_child(_parent)
	_registry.register_reference(_parent)

func _process(_delta: float) -> void:
	_frame_count += 1
	if _frame_count > 900:
		_fail("timeout", _cache.get_residency_snapshot())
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
			if not Engine.has_singleton(RUNTIME_SINGLETON):
				return _error("native_runtime_missing")
			_runtime = Engine.get_singleton(RUNTIME_SINGLETON)
			var configured: Dictionary = _runtime.call(
				&"configure_fragmentation_profile_for_test",
				DEVICE_IDENTITY
			)
			if not bool(configured.get("accepted", false)):
				return _error(
					"test_profile_rejected",
					configured
				)
			for index in 7:
				var identity := "dg5b-fragment-filler-%d" % index
				var admitted: Dictionary = _runtime.call(
					&"admit_page",
					identity,
					"filler-hash-%d" % index,
					1,
					1,
					1,
					16,
					Vector3(-1.0, -1.0, -1.0),
					Vector3(1.0, 1.0, 1.0),
					"model_local_meters",
					_make_payload(16, -4.0)
				)
				if not bool(admitted.get("accepted", false)):
					return _error(
						"filler_admission_failed",
						{
							"index": index,
							"admission": admitted
						}
					)
				_fillers.push_back({
					"content_identity": identity,
					"generation": int(
						admitted.get("generation", 0)
					),
					"virtual_offset_bytes": int(
						admitted.get("byte_offset", -1)
					)
				})
			var filled: Dictionary = _runtime.call(&"snapshot")
			if (
				int(filled.get("active_pages", -1)) != 7
				or int(filled.get("active_bytes", -1)) != 28_672
				or int(filled.get("total_free_bytes", -1)) != 4_096
			):
				return _error("unexpected_filled_topology", filled)
			for index in [1, 3, 5]:
				var filler: Dictionary = _fillers[index]
				var retired: Dictionary = _runtime.call(
					&"request_page_retirement",
					filler["content_identity"],
					filler["generation"],
					0,
					4
				)
				if not bool(retired.get("accepted", false)):
					return _error(
						"filler_retirement_failed",
						{
							"index": index,
							"retirement": retired
						}
					)
			_stage = "wait_fragmentation"

		"wait_fragmentation":
			_runtime.call(&"poll_retirements")
			var snapshot: Dictionary = _runtime.call(&"snapshot")
			if (
				int(snapshot.get("pending_completion_proofs", -1))
					== 0
				and int(snapshot.get("active_pages", -1)) == 4
				and int(snapshot.get("total_free_bytes", -1))
					== 16_384
				and int(
					snapshot.get(
						"largest_free_block_bytes",
						-1
					)
				) == 4_096
				and int(snapshot.get("free_block_count", -1)) == 4
			):
				_stage = "render_parent"

		"render_parent":
			var rendered := _render()
			if rendered.is_empty():
				return {}
			var admission: Dictionary = rendered.get(
				"admission",
				{}
			)
			if not bool(admission.get("accepted", false)):
				return _error(
					"parent_render_rejected",
					rendered
				)
			var native: Dictionary = _runtime.call(&"snapshot")
			if (
				int(native.get("active_pages", -1)) != 5
				or int(native.get("active_bytes", -1)) != 16_640
				or int(native.get("total_free_bytes", -1))
					!= 16_128
				or int(
					native.get(
						"largest_free_block_bytes",
						-1
					)
				) != 4_096
			):
				return _error(
					"parent_topology_unexpected",
					native
				)
			_baseline = {
				"native": native,
				"cache": _cache.get_residency_snapshot(),
				"stream": _cache.collect_stream(
					_cache.get_committed_view_state(VIEW_ID)
				)
			}
			return {"add_candidate": true}

		"render_fragmented_candidate":
			var rendered := _render()
			if rendered.is_empty():
				return {}
			var admission: Dictionary = rendered.get(
				"admission",
				{}
			)
			var envelope_error_id := String(admission.get("error_id", ""))
			if (
				envelope_error_id == "GDGS_SELECTED_PAGES_PREPARING"
				or envelope_error_id.is_empty()
			):
				return {}
			var preparation_detail: Dictionary = admission.get("detail", {})
			var root_error_id := String(
				preparation_detail.get("error_id", "")
			)
			if (
				envelope_error_id != "GDGS_PAGE_PREPARATION_FAILED"
				or root_error_id != "ARENA_FRAGMENTED"
			):
				return _error(
					"unexpected_fragmentation_error_envelope",
					admission
				)
			if (
				not bool(
					rendered.get(
						"retained_previous_submission",
						false
					)
				)
				or not bool(
					admission.get(
						"retained_previous_submission",
						false
					)
				)
			):
				return _error(
					"fragmented_candidate_not_retained",
					rendered
				)
			var native: Dictionary = _runtime.call(&"snapshot")
			var before: Dictionary = _baseline["native"]
			if (
				int(native.get("active_pages", -1))
					!= int(before.get("active_pages", -2))
				or int(native.get("active_bytes", -1))
					!= int(before.get("active_bytes", -2))
				or int(native.get("total_free_bytes", -1))
					!= int(before.get("total_free_bytes", -2))
				or int(
					native.get(
						"largest_free_block_bytes",
						-1
					)
				) != int(
					before.get(
						"largest_free_block_bytes",
						-2
					)
				)
				or int(native.get("free_block_count", -1))
					!= int(before.get("free_block_count", -2))
				or int(native.get("page_count", -1))
					!= int(before.get("page_count", -2))
				or int(native.get("allocation_count", -1))
					!= int(before.get("allocation_count", -2))
			):
				return _error(
					"fragmented_topology_changed",
					{"before": before, "after": native}
				)
			var before_offsets := _page_offsets(before)
			var after_offsets := _page_offsets(native)
			if before_offsets != after_offsets:
				return _error(
					"fragmented_offsets_changed",
					{
						"before": before_offsets,
						"after": after_offsets
					}
				)
			var cache_snapshot := _cache.get_residency_snapshot()
			if (
				int(cache_snapshot.get("page_count", -1)) != 1
				or int(
					(cache_snapshot.get(
						"native_snapshot",
						{}
					) as Dictionary).get(
						"fragmented_rejection_count",
						0
					)
				) < 1
			):
				return _error(
					"fragmented_cache_changed",
					cache_snapshot
				)
			var retained_stream := _cache.collect_stream(
				_cache.get_committed_view_state(VIEW_ID)
			)
			if (
				int(retained_stream.get("requested_pairs", -1))
					!= int(
						(_baseline["stream"] as Dictionary).get(
							"requested_pairs",
							-2
						)
					)
				or int(retained_stream.get("admitted_pairs", -1))
					!= int(
						(_baseline["stream"] as Dictionary).get(
							"admitted_pairs",
							-2
						)
					)
				or int(retained_stream.get("emitted_pairs", -1))
					!= int(
						(_baseline["stream"] as Dictionary).get(
							"emitted_pairs",
							-2
						)
					)
			):
				return _error(
					"fragmented_prior_stream_changed",
					retained_stream
				)
			return {
				"fragmentation_pass": {
					"admission": admission,
					"envelope_error_id": envelope_error_id,
					"root_error_id": root_error_id,
					"before": before,
					"after": native,
					"retained_stream": retained_stream,
					"cache": cache_snapshot
				}
			}

		"retire_fillers":
			_runtime.call(&"poll_retirements")
			var native: Dictionary = _runtime.call(&"snapshot")
			if (
				int(native.get("pending_completion_proofs", -1)) == 0
				and int(native.get("active_pages", -1)) == 1
				and int(native.get("page_count", -1)) == 1
			):
				return {"fillers_retired": native}

		"shutdown":
			_cache.poll_native_runtime()
			var native: Dictionary = _runtime.call(&"snapshot")
			if String(native.get("phase", "")) != "destroyed":
				return {}
			if not bool(native.get("terminal_zero", false)):
				return _error("terminal_not_zero", native)
			return {"shutdown_complete": native}
	return {}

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

func _make_reference(
	identity: String,
	point_count: int,
	depth: float
) -> ReferenceNode:
	var node := ReferenceNode.new()
	node.owner_identity = identity
	node.gaussian = GaussianResourceScript.new()
	node.gaussian.point_count = point_count
	node.gaussian.point_data_byte = _make_payload(
		point_count,
		depth
	)
	node.gaussian.aabb = AABB(
		Vector3(-0.1, -0.1, depth - 0.1),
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

func _page_offsets(snapshot: Dictionary) -> Dictionary:
	var offsets: Dictionary = {}
	for page_value: Variant in snapshot.get("page_table", []):
		var page: Dictionary = page_value
		offsets[String(page["content_identity"])] = int(
			page["virtual_offset_bytes"]
		)
	return offsets

func _consume_render_step(outcome: Dictionary) -> void:
	_render_step_pending = false
	if outcome.has("reason"):
		_fail(
			String(outcome["reason"]),
			outcome.get("detail", {})
		)
		return
	if bool(outcome.get("add_candidate", false)):
		_candidate = _make_reference(
			"fragmented-candidate",
			20,
			-4.0
		)
		add_child(_candidate)
		_registry.register_reference(_candidate)
		_stage = "render_fragmented_candidate"
		return
	if outcome.has("fragmentation_pass"):
		var evidence: Dictionary = outcome["fragmentation_pass"]
		_registry.unregister_reference(_candidate)
		_registry.unregister_reference(_parent)
		_baseline["fragmentation"] = evidence
		for index in [0, 2, 4, 6]:
			var filler: Dictionary = _fillers[index]
			var retired: Dictionary = _runtime.call(
				&"request_page_retirement",
				filler["content_identity"],
				filler["generation"],
				0,
				4
			)
			if not bool(retired.get("accepted", false)):
				_fail(
					"filler_cleanup_failed",
					{"index": index, "retirement": retired}
				)
				return
		_stage = "retire_fillers"
		return
	if outcome.has("fillers_retired"):
		_baseline["fillers_retired"] = outcome["fillers_retired"]
		_cache.shutdown()
		_stage = "shutdown"
		return
	if outcome.has("shutdown_complete"):
		print(
			"[gdspatial-gaussian-paged-fragmentation] PASS ",
			JSON.stringify({
				"baseline": _baseline,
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
		"[gdspatial-gaussian-paged-fragmentation] FAIL %s %s" % [
			reason,
			JSON.stringify(detail)
		]
	)
	get_tree().quit(1)
