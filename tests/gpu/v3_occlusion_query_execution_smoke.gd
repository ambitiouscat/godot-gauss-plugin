extends SceneTree

## Real RenderingDevice execution smoke for the production occlusion query pass.
##
## This fixture intentionally uses the production query-only shader and its
## three storage-buffer bindings (macro summary, query records, result words).
## It uses blocking readback only because this is a terminal GPU smoke; the
## runtime path uses buffer_get_data_async instead.

const SHADER_PATH := "res://addons/gdgs/runtime/render/shaders/compute/gsplat_occlusion_macro_grid_query.glsl"
const CELL_BYTES := 16
const QUERY_BYTES := 88
const RESULT_HEADER_BYTES := 64
const RESULT_RECORD_BYTES := 80
const RESULT_HEADER_WORDS := 16
const RESULT_RECORD_WORDS := 20
const PUSH_CONSTANT_BYTES := 64
const QUERY_COUNT := 2
const GRID_WIDTH := 1
const GRID_HEIGHT := 1
const WIDTH := 16
const HEIGHT := 16
const BATCH_SERIAL := 77
const NO_INCOMPLETE_QUERY := 0xffffffff

const RESULT_MAGIC := 0x4f434331
const RESULT_COMPLETE := 0xc0dec0de
const VERDICT_NOT_OCCLUDED := 0
const VERDICT_OCCLUDED := 1
const REASON_OCCLUDED := 0
const REASON_INVALID_QUERY := 3
const QUERY_FLAG_INVALID := 4

const GENERATIONS := {
	"tileset": 11,
	"view": 21,
	"camera": 31,
	"selection": 41,
	"publication": 51,
	"proxy_reuse": 61,
	"view_group": 71,
	"visible_target": 2,
	"gpu_completion": 81,
	"render_width": WIDTH,
	"render_height": HEIGHT,
	"policy_identity": 91,
}

var _failures: Array[String] = []


func _initialize() -> void:
	call_deferred("_run")


func _run() -> void:
	var options := _parse_options(OS.get_cmdline_user_args())
	var output_path := ProjectSettings.globalize_path(String(options.get(
		"output",
		"res://tests/.artifacts/v3-occlusion-query-execution-smoke/report.json"
	)))
	var rd: RenderingDevice = RenderingServer.create_local_rendering_device()
	if rd == null:
		_fail("GDGS_V3_OCCLUSION_QUERY_DEVICE_MISSING")
		_finish(output_path, {})
		return

	var shader_text := FileAccess.get_file_as_string(SHADER_PATH)
	if shader_text.is_empty():
		_fail("GDGS_V3_OCCLUSION_QUERY_SHADER_MISSING")
		rd.free()
		_finish(output_path, {})
		return
	var source := RDShaderSource.new()
	source.source_compute = shader_text.replace("#[compute]", "").strip_edges()
	var spirv: RDShaderSPIRV = rd.shader_compile_spirv_from_source(source)
	var compile_error := spirv.get_stage_compile_error(
		RenderingDevice.SHADER_STAGE_COMPUTE
	)
	if not compile_error.is_empty():
		_fail("GDGS_V3_OCCLUSION_QUERY_SHADER_COMPILE: %s" % compile_error)
		rd.free()
		_finish(output_path, {})
		return
	var shader := rd.shader_create_from_spirv(
		spirv,
		"gdgs-v3-occlusion-query-execution-smoke"
	)
	var pipeline := rd.compute_pipeline_create(shader)
	if not shader.is_valid() or not pipeline.is_valid():
		_fail("GDGS_V3_OCCLUSION_QUERY_PIPELINE_MISSING")
		_free_rids(rd, [pipeline, shader])
		rd.free()
		_finish(output_path, {})
		return

	var cases: Array[Dictionary] = []
	cases.push_back(_run_case(
		rd,
		shader,
		pipeline,
		"complete",
		NO_INCOMPLETE_QUERY,
		QUERY_COUNT
	))
	cases.push_back(_run_case(
		rd,
		shader,
		pipeline,
		"incomplete_record",
		1,
		QUERY_COUNT
	))
	cases.push_back(_run_case(
		rd,
		shader,
		pipeline,
		"capacity_denied",
		NO_INCOMPLETE_QUERY,
		1
	))
	_free_rids(rd, [pipeline, shader])
	rd.free()
	_finish(output_path, {
		"schema": "gdgs-v3-occlusion-query-execution-smoke-v1",
		"shader": {
			"path": SHADER_PATH,
			"sha256": FileAccess.get_sha256(SHADER_PATH),
		},
		"driver": RenderingServer.get_current_rendering_driver_name(),
		"method": RenderingServer.get_current_rendering_method(),
		"query_record_bytes": QUERY_BYTES,
		"result_header_bytes": RESULT_HEADER_BYTES,
		"result_record_bytes": RESULT_RECORD_BYTES,
		"push_constant_bytes": PUSH_CONSTANT_BYTES,
		"bindings": [0, 1, 2],
		"cases": cases,
	})


func _run_case(
	rd: RenderingDevice,
	shader: RID,
	pipeline: RID,
	case_id: String,
	incomplete_query_index: int,
	result_capacity: int
) -> Dictionary:
	var summary_bytes := _make_summary()
	var query_bytes := _make_queries()
	var result_bytes := _make_result_header(result_capacity)
	var buffers: Array[RID] = [
		rd.storage_buffer_create(summary_bytes.size(), summary_bytes),
		rd.storage_buffer_create(query_bytes.size(), query_bytes),
		rd.storage_buffer_create(result_bytes.size(), result_bytes),
	]
	for buffer: RID in buffers:
		if not buffer.is_valid():
			_fail("%s created an invalid storage buffer" % case_id)
			_free_rids(rd, buffers)
			return {"id": case_id, "ok": false}
	var uniforms: Array[RDUniform] = []
	for binding in buffers.size():
		var uniform := RDUniform.new()
		uniform.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
		uniform.binding = binding
		uniform.add_id(buffers[binding])
		uniforms.push_back(uniform)
	var uniform_set := rd.uniform_set_create(uniforms, shader, 0)
	if not uniform_set.is_valid():
		_fail("%s created an invalid uniform set" % case_id)
		_free_rids(rd, buffers)
		return {"id": case_id, "ok": false}

	var constants := _make_push_constants(
		incomplete_query_index,
		result_capacity
	)
	var compute_list := rd.compute_list_begin()
	rd.compute_list_bind_compute_pipeline(compute_list, pipeline)
	rd.compute_list_bind_uniform_set(compute_list, uniform_set, 0)
	rd.compute_list_set_push_constant(
		compute_list,
		constants,
		constants.size()
	)
	rd.compute_list_dispatch(compute_list, QUERY_COUNT, 1, 1)
	rd.compute_list_end()
	rd.submit()
	rd.sync()
	var output := rd.buffer_get_data(buffers[2])
	var evidence := _validate_case(
		case_id,
		output,
		incomplete_query_index,
		result_capacity
	)
	_free_rids(rd, [uniform_set] + buffers)
	return evidence


func _make_summary() -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(CELL_BYTES)
	bytes.fill(0)
	bytes.encode_u32(0, _float_bits(10.0))
	bytes.encode_u32(4, 1) # valid
	bytes.encode_u32(8, 0) # flags
	bytes.encode_u32(12, 0) # reserved
	return bytes


func _make_queries() -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(QUERY_COUNT * QUERY_BYTES)
	bytes.fill(0)
	_write_query(bytes, 0, 101, 0)
	_write_query(bytes, 1, 202, QUERY_FLAG_INVALID)
	return bytes


func _write_query(
	bytes: PackedByteArray,
	index: int,
	query_id: int,
	flags: int
) -> void:
	var base := index * QUERY_BYTES
	bytes.encode_u32(base + 0, 0)
	bytes.encode_u32(base + 4, 0)
	bytes.encode_u32(base + 8, 1)
	bytes.encode_u32(base + 12, 1)
	bytes.encode_float(base + 16, 12.0) # nearest depth > 10 + bias + epsilon
	bytes.encode_float(base + 20, 0.1)
	bytes.encode_float(base + 24, 0.01)
	bytes.encode_u32(base + 28, query_id)
	bytes.encode_u32(base + 32, GENERATIONS["tileset"])
	bytes.encode_u32(base + 36, GENERATIONS["view"])
	bytes.encode_u32(base + 40, GENERATIONS["camera"])
	bytes.encode_u32(base + 44, GENERATIONS["selection"])
	bytes.encode_u32(base + 48, GENERATIONS["publication"])
	bytes.encode_u32(base + 52, GENERATIONS["proxy_reuse"])
	bytes.encode_u32(base + 56, flags)
	bytes.encode_u32(base + 60, 1) # active_query
	bytes.encode_u32(base + 64, GENERATIONS["view_group"])
	bytes.encode_u32(base + 68, GENERATIONS["visible_target"])
	bytes.encode_u32(base + 72, GENERATIONS["gpu_completion"])
	bytes.encode_u32(base + 76, GENERATIONS["render_width"])
	bytes.encode_u32(base + 80, GENERATIONS["render_height"])
	bytes.encode_u32(base + 84, GENERATIONS["policy_identity"])


func _make_result_header(result_capacity: int) -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(RESULT_HEADER_BYTES + result_capacity * RESULT_RECORD_BYTES)
	bytes.fill(0)
	bytes.encode_u32(RESULT_HEADER_BYTES - RESULT_HEADER_BYTES, 0) # layout/reserved
	bytes.encode_u32(4, 0) # complete results
	bytes.encode_u32(8, 0) # incomplete results
	bytes.encode_u32(12, 0) # capacity denied
	bytes.encode_u32(16, BATCH_SERIAL)
	bytes.encode_u32(20, QUERY_COUNT)
	bytes.encode_u32(24, result_capacity)
	return bytes


func _make_push_constants(
	incomplete_query_index: int,
	result_capacity: int
) -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(PUSH_CONSTANT_BYTES)
	bytes.fill(0)
	bytes.encode_u32(0, 1) # PHASE_QUERY
	bytes.encode_u32(4, WIDTH)
	bytes.encode_u32(8, HEIGHT)
	bytes.encode_u32(12, GRID_WIDTH)
	bytes.encode_u32(16, GRID_HEIGHT)
	bytes.encode_u32(20, QUERY_COUNT)
	bytes.encode_u32(24, result_capacity)
	bytes.encode_u32(28, BATCH_SERIAL)
	bytes.encode_u32(32, incomplete_query_index)
	bytes.encode_float(36, 0.99)
	bytes.encode_float(40, 0.1)
	bytes.encode_float(44, 0.01)
	bytes.encode_u32(48, WIDTH * HEIGHT)
	bytes.encode_u32(52, GRID_WIDTH * GRID_HEIGHT)
	bytes.encode_u32(56, QUERY_COUNT)
	bytes.encode_u32(
		60,
		RESULT_HEADER_WORDS + result_capacity * RESULT_RECORD_WORDS
	)
	return bytes


func _validate_case(
	case_id: String,
	bytes: PackedByteArray,
	incomplete_query_index: int,
	result_capacity: int
) -> Dictionary:
	var expected_complete := 0
	var expected_incomplete := 0
	var expected_capacity_denied := 0
	if result_capacity == QUERY_COUNT:
		expected_complete = QUERY_COUNT - (1 if incomplete_query_index != NO_INCOMPLETE_QUERY else 0)
		expected_incomplete = 1 if incomplete_query_index != NO_INCOMPLETE_QUERY else 0
	else:
		expected_complete = result_capacity
		expected_capacity_denied = QUERY_COUNT - result_capacity
	var expected_size := RESULT_HEADER_BYTES + result_capacity * RESULT_RECORD_BYTES
	_expect(
		bytes.size() == expected_size,
		"%s result size mismatch (%d != %d)" % [case_id, bytes.size(), expected_size]
	)
	var header_ok := bytes.size() >= RESULT_HEADER_BYTES
	var complete_count := bytes.decode_u32(4) if header_ok else 0xffffffff
	var incomplete_count := bytes.decode_u32(8) if header_ok else 0xffffffff
	var capacity_denied := bytes.decode_u32(12) if header_ok else 0xffffffff
	var batch_serial := bytes.decode_u32(16) if header_ok else 0
	var query_count := bytes.decode_u32(20) if header_ok else 0
	var header_capacity := bytes.decode_u32(24) if header_ok else 0
	_expect(header_ok, "%s result header missing" % case_id)
	_expect(complete_count == expected_complete, "%s complete count mismatch" % case_id)
	_expect(incomplete_count == expected_incomplete, "%s incomplete count mismatch" % case_id)
	_expect(capacity_denied == expected_capacity_denied, "%s capacity count mismatch" % case_id)
	_expect(batch_serial == BATCH_SERIAL, "%s batch identity mismatch" % case_id)
	_expect(query_count == QUERY_COUNT, "%s query count header mismatch" % case_id)
	_expect(header_capacity == result_capacity, "%s result capacity header mismatch" % case_id)

	var records: Array[Dictionary] = []
	for index in result_capacity:
		var base := RESULT_HEADER_BYTES + index * RESULT_RECORD_BYTES
		var record := {
			"magic": bytes.decode_u32(base + 0),
			"query_id": bytes.decode_u32(base + 4),
			"verdict": bytes.decode_u32(base + 8),
			"reason": bytes.decode_u32(base + 12),
			"tileset_generation": bytes.decode_u32(base + 16),
			"view_generation": bytes.decode_u32(base + 20),
			"camera_generation": bytes.decode_u32(base + 24),
			"selection_generation": bytes.decode_u32(base + 28),
			"publication_serial": bytes.decode_u32(base + 32),
			"proxy_reuse_generation": bytes.decode_u32(base + 36),
			"cells_tested": bytes.decode_u32(base + 40),
			"batch_serial": bytes.decode_u32(base + 48),
			"completion": bytes.decode_u32(base + 52),
			"view_group_identity": bytes.decode_u32(base + 56),
			"visible_target_index": bytes.decode_u32(base + 60),
			"gpu_completion_token": bytes.decode_u32(base + 64),
			"internal_render_width": bytes.decode_u32(base + 68),
			"internal_render_height": bytes.decode_u32(base + 72),
			"occlusion_policy_identity": bytes.decode_u32(base + 76),
		}
		var expected_query_id := 101 if index == 0 else 202
		var expected_verdict := VERDICT_OCCLUDED if index == 0 else VERDICT_NOT_OCCLUDED
		var expected_reason := REASON_OCCLUDED if index == 0 else REASON_INVALID_QUERY
		_expect(record["magic"] == RESULT_MAGIC, "%s record %d magic mismatch" % [case_id, index])
		_expect(record["query_id"] == expected_query_id, "%s record %d query identity mismatch" % [case_id, index])
		_expect(record["verdict"] == expected_verdict, "%s record %d verdict mismatch" % [case_id, index])
		_expect(record["reason"] == expected_reason, "%s record %d reason mismatch" % [case_id, index])
		_expect(record["tileset_generation"] == GENERATIONS["tileset"], "%s record %d tileset identity mismatch" % [case_id, index])
		_expect(record["view_generation"] == GENERATIONS["view"], "%s record %d view identity mismatch" % [case_id, index])
		_expect(record["camera_generation"] == GENERATIONS["camera"], "%s record %d camera identity mismatch" % [case_id, index])
		_expect(record["selection_generation"] == GENERATIONS["selection"], "%s record %d selection identity mismatch" % [case_id, index])
		_expect(record["publication_serial"] == GENERATIONS["publication"], "%s record %d publication identity mismatch" % [case_id, index])
		_expect(record["proxy_reuse_generation"] == GENERATIONS["proxy_reuse"], "%s record %d proxy identity mismatch" % [case_id, index])
		_expect(record["cells_tested"] == 1, "%s record %d cells tested mismatch" % [case_id, index])
		_expect(record["batch_serial"] == BATCH_SERIAL, "%s record %d batch identity mismatch" % [case_id, index])
		_expect(record["view_group_identity"] == GENERATIONS["view_group"], "%s record %d view group identity mismatch" % [case_id, index])
		_expect(record["visible_target_index"] == GENERATIONS["visible_target"], "%s record %d visible target identity mismatch" % [case_id, index])
		_expect(record["gpu_completion_token"] == GENERATIONS["gpu_completion"], "%s record %d completion token mismatch" % [case_id, index])
		_expect(record["internal_render_width"] == WIDTH, "%s record %d width identity mismatch" % [case_id, index])
		_expect(record["internal_render_height"] == HEIGHT, "%s record %d height identity mismatch" % [case_id, index])
		_expect(record["occlusion_policy_identity"] == GENERATIONS["policy_identity"], "%s record %d policy identity mismatch" % [case_id, index])
		var expected_completion := 0 if index == incomplete_query_index else RESULT_COMPLETE
		_expect(record["completion"] == expected_completion, "%s record %d completion marker mismatch" % [case_id, index])
		record["maximum_depth_bits"] = bytes.decode_u32(base + 44)
		record["maximum_depth"] = _decode_float_bits(record["maximum_depth_bits"])
		_expect(is_finite(record["maximum_depth"]) and record["maximum_depth"] > 0.0, "%s record %d depth invalid" % [case_id, index])
		record.erase("maximum_depth_bits")
		record.erase("maximum_depth")
		record["completion_expected"] = expected_completion
		records.push_back(record)
	return {
		"id": case_id,
		"ok": true,
		"complete": complete_count,
		"incomplete": incomplete_count,
		"capacity_denied": capacity_denied,
		"result_capacity": result_capacity,
		"records": records,
	}


func _parse_options(arguments: PackedStringArray) -> Dictionary:
	var options := {}
	for argument in arguments:
		var value := String(argument)
		if not value.begins_with("--") or not value.contains("="):
			continue
		var separator := value.find("=")
		options[value.substr(2, separator - 2)] = value.substr(separator + 1)
	return options


func _float_bits(value: float) -> int:
	var bytes := PackedByteArray()
	bytes.resize(4)
	bytes.encode_float(0, value)
	return bytes.decode_u32(0)


func _decode_float_bits(value: int) -> float:
	var bytes := PackedByteArray()
	bytes.resize(4)
	bytes.encode_u32(0, value)
	return bytes.decode_float(0)


func _free_rids(rd: RenderingDevice, rids: Array) -> void:
	for value: Variant in rids:
		var rid: RID = value
		if rid.is_valid():
			rd.free_rid(rid)


func _expect(condition: bool, message: String) -> void:
	if not condition:
		_fail(message)


func _fail(message: String) -> void:
	_failures.push_back(message)
	push_error(message)


func _finish(output_path: String, evidence: Dictionary) -> void:
	evidence["ok"] = _failures.is_empty()
	evidence["failures"] = _failures.duplicate()
	evidence["captured_at_utc"] = Time.get_datetime_string_from_system(true, true)
	DirAccess.make_dir_recursive_absolute(output_path.get_base_dir())
	var file := FileAccess.open(output_path, FileAccess.WRITE)
	if file == null:
		push_error("Unable to write occlusion query execution report")
		quit(1)
		return
	file.store_string(JSON.stringify(evidence, "  "))
	file.close()
	print("[gdgs-v3-occlusion-query-execution-smoke] %s %s" % [
		"PASS" if _failures.is_empty() else "FAIL",
		output_path,
	])
	quit(0 if _failures.is_empty() else 1)
