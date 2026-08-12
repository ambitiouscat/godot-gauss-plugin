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
const Capacity := preload(
	"res://addons/gdgs/runtime/render/gaussian_paged_projection_capacity.gd"
)

const RUNTIME_SINGLETON := &"GDSpatialGaussianRuntimeInternal"
const VIEW_ID := "dg5b-paged-projection-safety"
const VIEW_GENERATION := 1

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

var _registry = WorldRegistryScript.new()
var _cache = PagedCacheScript.new()
var _renderer = PagedRendererScript.new()
var _runtime: Object
var _reference: ReferenceNode
var _scenario := "bin_counts"
var _texture_size := Vector2i(1920, 1080)
var _output_path := ""
var _projection := Projection()
var _stage := "render"
var _render_step_pending := false
var _frame_count := 0
var _evidence: Dictionary = {}

func _ready() -> void:
	var options := _parse_options(OS.get_cmdline_user_args())
	_scenario = String(options.get("scenario", "bin_counts"))
	_texture_size = _parse_size(
		String(options.get("size", "1920x1080"))
	)
	_output_path = String(options.get("output", ""))
	if (
		_texture_size.x <= 0
		or _texture_size.y <= 0
		or _output_path.is_empty()
	):
		_fail("invalid_options", options)
		return
	_projection = Projection.create_perspective(
		60.0,
		float(_texture_size.x) / float(_texture_size.y),
		0.05,
		10_000.0
	)
	var specs := _scenario_specs()
	if specs.is_empty():
		_fail("unknown_scenario", {"scenario": _scenario})
		return
	_reference = ReferenceNode.new()
	_reference.name = "PagedProjectionSafetyReference"
	_reference.owner_identity = "dg5b-projection-%s" % _scenario
	_reference.gaussian = _make_resource(specs)
	add_child(_reference)
	_registry.register_reference(_reference)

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
		"render":
			var rendered := _render(_texture_size)
			if rendered.is_empty():
				return {}
			var admission: Dictionary = rendered.get(
				"admission",
				{}
			)
			if not bool(admission.get("accepted", false)):
				return _error("render_rejected", rendered)
			var state = _cache.get_committed_view_state(VIEW_ID)
			if state == null:
				return _error(
					"committed_state_missing",
					_cache.get_residency_snapshot()
				)
			var ranges := _cache.collect_projection_ranges(state)
			var stream := _cache.collect_stream(state)
			var storage_validation := _validate_storage_buffers(
				state.workspace_layout
			)
			if storage_validation.has("reason"):
				return storage_validation
			var validation := _validate_scenario(
				ranges,
				stream,
				admission
			)
			if not validation.is_empty():
				return validation
			var invalid_rejection := _validate_non_finite_rejection()
			if invalid_rejection.has("reason"):
				return invalid_rejection
			var zero_viewport := _validate_zero_viewport(stream)
			if zero_viewport.has("reason"):
				return zero_viewport
			return {
				"complete": {
					"scenario": _scenario,
					"texture_size": _texture_size,
					"admission": admission,
					"ranges": ranges,
					"stream": stream,
					"non_finite_rejection": invalid_rejection,
					"zero_viewport": zero_viewport,
					"workspace":
						state.workspace_accounting.duplicate(true),
					"residency": _cache.get_residency_snapshot()
				}
			}

		"shutdown":
			_cache.poll_native_runtime()
			var native: Dictionary = (
				_cache.get_residency_snapshot()
				.get("native_snapshot", {})
			)
			if String(native.get("phase", "")) != "destroyed":
				return {}
			if not bool(native.get("terminal_zero", false)):
				return _error("terminal_not_zero", native)
			return {"shutdown_complete": native}
	return {}

func _validate_storage_buffers(layout: Dictionary) -> Dictionary:
	var allocations: Dictionary = layout.get("allocations", {})
	if allocations.is_empty():
		return _error(
			"workspace_allocations_missing",
			layout
		)
	var portable_limit := int(
		Capacity.PORTABLE_STORAGE_BUFFER_RANGE_BYTES
	)
	for allocation_name: Variant in allocations:
		var allocation_bytes := int(allocations[allocation_name])
		if allocation_bytes > portable_limit:
			return _error(
				"storage_buffer_range_exceeded",
				{
					"allocation": String(allocation_name),
					"allocation_bytes": allocation_bytes,
					"storage_buffer_range_bytes": portable_limit,
					"layout": layout
				}
			)
	return {}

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

func _validate_scenario(
	ranges: Dictionary,
	stream: Dictionary,
	admission: Dictionary
) -> Dictionary:
	if ranges.is_empty() or stream.is_empty():
		return _error(
			"diagnostic_readback_missing",
			{"ranges": ranges, "stream": stream}
		)
	if (
		int(stream.get("requested_pairs", -1))
			!= int(admission.get("requested_pairs", -2))
		or int(stream.get("admitted_pairs", -1))
			!= int(admission.get("admitted_pairs", -2))
		or int(stream.get("emitted_pairs", -1))
			!= int(admission.get("emitted_pairs", -2))
		or int(stream.get("dropped_pairs", -1)) != 0
		or int(stream.get("flags", -1)) != 0
	):
		return _error(
			"stream_accounting_invalid",
			{"admission": admission, "stream": stream}
		)
	var histogram: Dictionary = ranges.get(
		"requested_histogram",
		{}
	)
	match _scenario:
		"bin_counts":
			if (
				int(histogram.get(0, 0)) < 1
				or int(histogram.get(1, 0)) < 1
				or int(histogram.get(10, 0)) < 1
				or int(histogram.get(11, 0)) < 1
				or int(
					ranges.get(
						"maximum_requested_pairs_per_splat",
						0
					)
				) <= 100
			):
				return _error(
					"bin_count_matrix_missing",
					ranges
				)
		"extreme_covariance":
			if (
				int(ranges.get("valid_count", 0)) < 1
				or int(
					ranges.get(
						"maximum_requested_pairs_per_splat",
						0
					)
				) <= 100
			):
				return _error(
					"extreme_covariance_not_exercised",
					ranges
				)
		"near_plane":
			if (
				int(ranges.get("range_count", -1)) != 2
				or int(ranges.get("valid_count", 0)) != 2
				or int(
					ranges.get(
						"maximum_requested_pairs_per_splat",
						0
					)
				) <= 0
			):
				return _error(
					"near_plane_matrix_missing",
					ranges
				)
		"8k", "ultrawide":
			var grid := Vector2i(
				(_texture_size.x + 15) / 16,
				(_texture_size.y + 15) / 16
			)
			var bin_count := grid.x * grid.y
			var maximum_bin := -1
			for entry_value: Variant in stream.get("entries", []):
				var entry: Dictionary = entry_value
				maximum_bin = maxi(
					maximum_bin,
					int(entry.get("screen_bin_id", -1))
				)
			if (
				bin_count <= 65_536
				or maximum_bin <= 65_535
				or maximum_bin >= bin_count
			):
				return _error(
					"high_bin_matrix_missing",
					{
						"grid": grid,
						"bin_count": bin_count,
						"maximum_bin": maximum_bin,
						"stream": stream
					}
				)
	return {}

func _validate_non_finite_rejection() -> Dictionary:
	if not Engine.has_singleton(RUNTIME_SINGLETON):
		return _error("native_runtime_missing")
	_runtime = Engine.get_singleton(RUNTIME_SINGLETON)
	var before: Dictionary = _runtime.call(&"snapshot")
	var nan_payload := _single_payload(
		Vector3.ZERO,
		Vector3(0.001, 0.001, 0.001)
	)
	var nan_values := nan_payload.to_float32_array()
	nan_values[4] = NAN
	var nan_result: Dictionary = _runtime.call(
		&"admit_page",
		"dg5b-invalid-nan-%s" % _scenario,
		"invalid-nan",
		1,
		1,
		1,
		1,
		Vector3(-1.0, -1.0, -1.0),
		Vector3(1.0, 1.0, 1.0),
		"model_local_meters",
		nan_values.to_byte_array()
	)
	var inf_payload := _single_payload(
		Vector3.ZERO,
		Vector3(0.001, 0.001, 0.001)
	)
	var inf_values := inf_payload.to_float32_array()
	inf_values[0] = INF
	var inf_result: Dictionary = _runtime.call(
		&"admit_page",
		"dg5b-invalid-inf-%s" % _scenario,
		"invalid-inf",
		1,
		1,
		1,
		1,
		Vector3(-1.0, -1.0, -1.0),
		Vector3(1.0, 1.0, 1.0),
		"model_local_meters",
		inf_values.to_byte_array()
	)
	var after: Dictionary = _runtime.call(&"snapshot")
	if (
		bool(nan_result.get("accepted", true))
		or String(nan_result.get("status", ""))
			!= "NON_FINITE_ATTRIBUTE"
		or bool(inf_result.get("accepted", true))
		or String(inf_result.get("status", ""))
			!= "NON_FINITE_ATTRIBUTE"
		or int(after.get("allocation_count", -1))
			!= int(before.get("allocation_count", -2))
		or int(after.get("page_count", -1))
			!= int(before.get("page_count", -2))
	):
		return _error(
			"non_finite_rejection_failed",
			{
				"before": before,
				"nan": nan_result,
				"inf": inf_result,
				"after": after
			}
		)
	return {
		"nan": nan_result,
		"inf": inf_result,
		"allocation_count_unchanged": true,
		"page_count_unchanged": true
	}

func _validate_zero_viewport(
	prior_stream: Dictionary
) -> Dictionary:
	var before := _cache.get_residency_snapshot()
	var zero_result := _render(Vector2i.ZERO)
	var after := _cache.get_residency_snapshot()
	var retained_state = _cache.get_committed_view_state(VIEW_ID)
	var retained_stream := _cache.collect_stream(retained_state)
	if (
		not zero_result.is_empty()
		or String(
			(after.get("last_error", {}) as Dictionary)
				.get("error_id", "")
		) != "GDGS_PAGED_VIEW_INVALID"
		or int(after.get("view_count", -1)) != 1
		or int(after.get("candidate_view_count", -1)) != 0
		or int(after.get("page_count", -1))
			!= int(before.get("page_count", -2))
		or int(retained_stream.get("requested_pairs", -1))
			!= int(prior_stream.get("requested_pairs", -2))
		or int(retained_stream.get("emitted_pairs", -1))
			!= int(prior_stream.get("emitted_pairs", -2))
	):
		return _error(
			"zero_viewport_rejection_failed",
			{
				"result": zero_result,
				"before": before,
				"after": after,
				"prior_stream": prior_stream,
				"retained_stream": retained_stream
			}
		)
	return {
		"error_id": "GDGS_PAGED_VIEW_INVALID",
		"candidate_view_count": 0,
		"prior_submission_unchanged": true
	}

func _scenario_specs() -> Array[Dictionary]:
	match _scenario:
		"bin_counts":
			return [
				_spec(
					Vector3(0.0, 0.0, 3.0),
					Vector3(0.000001, 0.000001, 0.000001)
				),
				_spec(
					Vector3(-0.0241, 0.0, -3.0),
					Vector3(0.000001, 0.000001, 0.000001)
				),
				_spec(
					Vector3(0.0, 0.0, -3.0),
					Vector3(0.00825, 0.000001, 0.000001)
				),
				_spec(
					Vector3(-0.0241, 0.0, -3.0),
					Vector3(0.01075, 0.000001, 0.000001)
				),
				_spec(
					Vector3(0.0, 0.0, -3.0),
					Vector3(0.02, 0.02, 0.000001)
				)
			]
		"extreme_covariance":
			return [
				_spec(
					Vector3(0.0, 0.0, -3.0),
					Vector3(1_000_000.0, 1_000_000.0, 1.0)
				)
			]
		"near_plane":
			return [
				_spec(
					Vector3(0.0, 0.0, -0.051),
					Vector3(0.00001, 0.00001, 0.00001)
				),
				_spec(
					Vector3(0.0, 0.0, -0.049),
					Vector3(0.00001, 0.00001, 0.00001)
				)
			]
		"8k", "ultrawide":
			var depth := 3.0
			var ndc := Vector2(0.995, 0.995)
			var edge_position := Vector3(
				ndc.x * depth / _projection.x[0],
				ndc.y * depth / _projection.y[1],
				-depth
			)
			return [
				_spec(
					edge_position,
					Vector3(0.000001, 0.000001, 0.000001)
				),
				_spec(
					Vector3(0.0, 0.0, -depth),
					Vector3(0.000001, 0.000001, 0.000001)
				)
			]
	return []

func _spec(
	position: Vector3,
	covariance_diagonal: Vector3
) -> Dictionary:
	return {
		"position": position,
		"covariance_diagonal": covariance_diagonal
	}

func _make_resource(specs: Array[Dictionary]) -> Resource:
	var resource = GaussianResourceScript.new()
	resource.point_count = specs.size()
	resource.point_data_byte = _payload_for_specs(specs)
	resource.aabb = AABB(
		Vector3(-100.0, -100.0, -100.0),
		Vector3(200.0, 200.0, 200.0)
	)
	return resource

func _payload_for_specs(
	specs: Array[Dictionary]
) -> PackedByteArray:
	var values := PackedFloat32Array()
	values.resize(specs.size() * 60)
	for index in specs.size():
		var spec: Dictionary = specs[index]
		var base := index * 60
		var position: Vector3 = spec["position"]
		var covariance: Vector3 = spec["covariance_diagonal"]
		values[base] = position.x
		values[base + 1] = position.y
		values[base + 2] = position.z
		values[base + 3] = -100.0
		values[base + 4] = covariance.x
		values[base + 7] = covariance.y
		values[base + 9] = covariance.z
		values[base + 10] = 0.95
		values[base + 12] = 0.8
		values[base + 13] = 0.4
		values[base + 14] = 0.2
	return values.to_byte_array()

func _single_payload(
	position: Vector3,
	covariance: Vector3
) -> PackedByteArray:
	return _payload_for_specs([
		_spec(position, covariance)
	])

func _consume_render_step(outcome: Dictionary) -> void:
	_render_step_pending = false
	if outcome.has("reason"):
		_fail(
			String(outcome["reason"]),
			outcome.get("detail", {})
		)
		return
	if outcome.has("complete"):
		_evidence = outcome["complete"]
		_registry.unregister_reference(_reference)
		_cache.shutdown()
		_stage = "shutdown"
		return
	if outcome.has("shutdown_complete"):
		_evidence["final"] = outcome["shutdown_complete"]
		var report := {
			"schema": "gdspatial-dg5b-paged-projection-safety-v1",
			"ok": true,
			"scenario": _scenario,
			"evidence": _evidence
		}
		if _write_json(report) != OK:
			_fail("report_write_failed", {"path": _output_path})
			return
		print(
			"[gdspatial-gaussian-paged-projection] PASS ",
			JSON.stringify(_json_ready(report))
		)
		get_tree().quit(0)

func _write_json(report: Dictionary) -> Error:
	var directory_error := DirAccess.make_dir_recursive_absolute(
		_output_path.get_base_dir()
	)
	if directory_error != OK:
		return directory_error
	var file := FileAccess.open(_output_path, FileAccess.WRITE)
	if file == null:
		return FileAccess.get_open_error()
	file.store_string(
		JSON.stringify(_json_ready(report), "\t") + "\n"
	)
	return OK

func _json_ready(value: Variant) -> Variant:
	if value is Dictionary:
		var dictionary: Dictionary = {}
		for key: Variant in value:
			dictionary[str(key)] = _json_ready(value[key])
		return dictionary
	if value is Array:
		var array: Array = []
		for item: Variant in value:
			array.push_back(_json_ready(item))
		return array
	if value is PackedInt64Array:
		return Array(value)
	if value is Vector2i:
		return [value.x, value.y]
	if value is RID:
		return str(value)
	return value

func _parse_options(arguments: PackedStringArray) -> Dictionary:
	var result: Dictionary = {}
	for argument: String in arguments:
		if not argument.begins_with("--") or not argument.contains("="):
			continue
		var separator := argument.find("=")
		result[argument.substr(2, separator - 2)] = (
			argument.substr(separator + 1)
		)
	return result

func _parse_size(value: String) -> Vector2i:
	var parts := value.to_lower().split("x")
	if (
		parts.size() != 2
		or not parts[0].is_valid_int()
		or not parts[1].is_valid_int()
	):
		return Vector2i.ZERO
	return Vector2i(int(parts[0]), int(parts[1]))

func _error(
	reason: String,
	detail: Variant = {}
) -> Dictionary:
	return {"reason": reason, "detail": detail}

func _fail(reason: String, detail: Variant) -> void:
	push_error(
		"[gdspatial-gaussian-paged-projection] FAIL %s %s" % [
			reason,
			JSON.stringify(_json_ready(detail))
		]
	)
	get_tree().quit(1)
