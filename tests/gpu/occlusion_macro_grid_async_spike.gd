extends SceneTree

const Oracle := preload(
	"res://tests/headless/conservative_occlusion_macro_grid_contract.gd"
)
const SHADER_PATH := (
	"res://tests/gpu/shaders/gaussian_occlusion_macro_grid_spike.glsl"
)
const WIDTH := 32
const FIXTURE_HEIGHT := 16
const MACRO_SIZE := 16
const PIXEL_BYTES := 8
const CELL_BYTES := 16
const QUERY_WORDS := 22
const QUERY_BYTES := QUERY_WORDS * 4
const RESULT_HEADER_WORDS := 16
const RESULT_WORDS := 20
const RESULT_BYTES := RESULT_WORDS * 4
const RESULT_MAGIC := 0x4f434331
const RESULT_COMPLETE := 0xc0dec0de
const NO_INCOMPLETE_QUERY := 0xffffffff
const TIMEOUT_USEC := 30000000

const VERDICT_NOT_OCCLUDED := 0
const VERDICT_OCCLUDED := 1
const REASON_OCCLUDED := 0
const REASON_UNSUPPORTED_BOUND := 1
const REASON_NEAR_PLANE := 2
const REASON_INVALID_QUERY := 3
const REASON_UNCOVERED_CELL := 4
const REASON_INSUFFICIENT_DEPTH_MARGIN := 5

const QUERY_FLAG_UNSUPPORTED_BOUND := 1
const QUERY_FLAG_NEAR_PLANE := 2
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
	"policy_identity": 91,
}

var _failures: Array[String] = []
var _async_mutex := Mutex.new()
var _async_state: Dictionary = {}
var _published_results: Array[Dictionary] = []
var _published_batch_serial := 0


func _initialize() -> void:
	call_deferred("_run")


func _run() -> void:
	var options := _parse_options(OS.get_cmdline_user_args())
	var output_path := String(options.get(
		"output",
		ProjectSettings.globalize_path(
			"res://tests/.artifacts/occlusion-macro-grid-async-spike/report.json"
		)
	))
	var policy := _policy()
	var fixtures := _make_fixtures(policy)
	var fixture_evidence := _validate_cpu_fixtures(fixtures, policy)
	var query_count := fixtures.size()
	var batch_definitions: Array[Dictionary] = [
		{
			"id": "complete",
			"batch_serial": 101,
			"capacity": query_count,
			"incomplete_query_index": NO_INCOMPLETE_QUERY,
			"stale_camera": false,
			"expect_accepted": true,
		},
		{
			"id": "incomplete_record",
			"batch_serial": 102,
			"capacity": query_count,
			"incomplete_query_index": 2,
			"stale_camera": false,
			"expect_accepted": false,
		},
		{
			"id": "stale_generation",
			"batch_serial": 103,
			"capacity": query_count,
			"incomplete_query_index": NO_INCOMPLETE_QUERY,
			"stale_camera": true,
			"expect_accepted": false,
		},
		{
			"id": "capacity_denied",
			"batch_serial": 104,
			"capacity": query_count - 1,
			"incomplete_query_index": NO_INCOMPLETE_QUERY,
			"stale_camera": false,
			"expect_accepted": false,
		},
	]
	var batches: Array[Dictionary] = []
	for definition: Dictionary in batch_definitions:
		var publication_before := _published_batch_serial
		var result := await _run_async_batch(
			definition,
			fixtures,
			policy
		)
		var expected_accepted := bool(definition["expect_accepted"])
		_expect(
			bool(result.get("accepted", false)) == expected_accepted,
			"%s acceptance did not match the frozen contract" % definition["id"]
		)
		if expected_accepted:
			_expect(
				_published_batch_serial == int(definition["batch_serial"])
					and _published_results.size() == query_count,
				"%s did not atomically publish every query" % definition["id"]
			)
		else:
			_expect(
				_published_batch_serial == publication_before,
				"%s partially changed publication state" % definition["id"]
			)
		result["publication_serial_before"] = publication_before
		result["publication_serial_after"] = _published_batch_serial
		batches.push_back(result)

	_finish(output_path, {
		"schema": "gdspatial-gaussian-occlusion-macro-grid-async-spike-v1",
		"rendering_driver": RenderingServer.get_current_rendering_driver_name(),
		"rendering_method": RenderingServer.get_current_rendering_method(),
		"shader": {
			"path": SHADER_PATH,
			"sha256": FileAccess.get_sha256(SHADER_PATH),
		},
		"layout": {
			"view_width": WIDTH,
			"view_height": fixtures.size() * FIXTURE_HEIGHT,
			"macro_size": MACRO_SIZE,
			"pixel_evidence_bytes": PIXEL_BYTES,
			"macro_cell_bytes": CELL_BYTES,
			"query_bytes": QUERY_BYTES,
			"result_header_bytes": RESULT_HEADER_WORDS * 4,
			"result_record_bytes": RESULT_BYTES,
			"push_constant_bytes": 64,
			"bounded_result_bytes": (
				RESULT_HEADER_WORDS * 4 + fixtures.size() * RESULT_BYTES
			),
		},
		"policy": policy,
		"fixtures": fixture_evidence,
		"batches": batches,
		"published_batch_serial": _published_batch_serial,
		"published_query_count": _published_results.size(),
		"blocking_syncs": 0,
		"blocking_buffer_readbacks": 0,
		"asynchronous_bounded_readbacks": batches.size(),
		"publication_rule": (
			"callback bytes are staged only; the main thread validates the whole "
			+ "bounded batch and frozen generation tuple before one atomic publish"
		),
		"candidate": (
			"previous-complete-frame 16x16 conservative coverage-depth grid; "
			+ "production integration and proxy lifecycle remain unproven"
		),
	})


func _run_async_batch(
	definition: Dictionary,
	fixtures: Array[Dictionary],
	policy: Dictionary
) -> Dictionary:
	var frozen_generations := GENERATIONS.duplicate(true)
	frozen_generations["render_width"] = WIDTH
	frozen_generations["render_height"] = fixtures.size() * FIXTURE_HEIGHT
	var expected_generations := frozen_generations.duplicate(true)
	if bool(definition["stale_camera"]):
		expected_generations["camera"] = int(expected_generations["camera"]) + 1
	var pixels := _pack_pixels(fixtures)
	var queries := _pack_queries(fixtures, frozen_generations, policy)
	var requested_at_usec := Time.get_ticks_usec()
	var requested_frame := Engine.get_process_frames()
	_async_mutex.lock()
	_async_state = {
		"status": "scheduled",
		"callback_completed": false,
		"callback_on_main_thread": false,
		"request_error": OK,
		"cleanup_completed": false,
		"resources": [],
		"requested_at_usec": requested_at_usec,
	}
	_async_mutex.unlock()
	RenderingServer.call_on_render_thread(
		Callable(self, "_gpu_submit").bind(
			pixels,
			queries,
			fixtures.size(),
			int(definition["capacity"]),
			int(definition["batch_serial"]),
			int(definition["incomplete_query_index"]),
			policy
		)
	)

	var frame_intervals_usec: Array[float] = []
	var previous_frame_usec := Time.get_ticks_usec()
	var callback_frame := -1
	var timed_out := false
	while true:
		await process_frame
		var now_usec := Time.get_ticks_usec()
		frame_intervals_usec.push_back(float(now_usec - previous_frame_usec))
		previous_frame_usec = now_usec
		var snapshot := _async_snapshot()
		if int(snapshot.get("request_error", OK)) != OK:
			break
		if bool(snapshot.get("callback_completed", false)):
			callback_frame = Engine.get_process_frames()
			break
		if now_usec - requested_at_usec >= TIMEOUT_USEC:
			timed_out = true
			break

	var final_snapshot := _async_snapshot()
	var ingestion := {
		"accepted": false,
		"published": false,
		"reasons": ["callback unavailable"],
		"ingestion_on_main_thread": Thread.is_main_thread(),
	}
	if bool(final_snapshot.get("callback_completed", false)):
		ingestion = _ingest_readback(
			final_snapshot.get("readback", PackedByteArray()),
			definition,
			fixtures,
			expected_generations
		)
	if (
		bool(final_snapshot.get("callback_completed", false))
		or int(final_snapshot.get("request_error", OK)) != OK
	):
		RenderingServer.call_on_render_thread(Callable(self, "_gpu_cleanup"))
		for cleanup_frame in 120:
			await process_frame
			final_snapshot = _async_snapshot()
			if bool(final_snapshot.get("cleanup_completed", false)):
				break

	var expected_callback_bytes := (
		RESULT_HEADER_WORDS * 4 + int(definition["capacity"]) * RESULT_BYTES
	)
	_expect(not timed_out, "%s asynchronous callback timed out" % definition["id"])
	_expect(
		int(final_snapshot.get("request_error", FAILED)) == OK,
		"%s asynchronous readback request failed" % definition["id"]
	)
	_expect(
		int(final_snapshot.get("readback_bytes", -1)) == expected_callback_bytes,
		"%s returned an unexpected bounded byte count" % definition["id"]
	)
	_expect(
		bool(final_snapshot.get("cleanup_completed", false)),
		"%s GPU resources were not cleaned up" % definition["id"]
	)
	_expect(
		bool(ingestion.get("ingestion_on_main_thread", false)),
		"%s ingestion did not execute on the main thread" % definition["id"]
	)
	return {
		"id": definition["id"],
		"batch_serial": definition["batch_serial"],
		"query_count": fixtures.size(),
		"result_capacity": definition["capacity"],
		"accepted": bool(ingestion.get("accepted", false)),
		"published": bool(ingestion.get("published", false)),
		"rejection_reasons": ingestion.get("reasons", []),
		"header": ingestion.get("header", {}),
		"records": ingestion.get("records", []),
		"frozen_generations": frozen_generations,
		"expected_generations_at_ingestion": expected_generations,
		"callback_completed": bool(final_snapshot.get("callback_completed", false)),
		"callback_on_main_thread": bool(final_snapshot.get("callback_on_main_thread", false)),
		"ingestion_on_main_thread": bool(ingestion.get("ingestion_on_main_thread", false)),
		"callback_wall_usec": int(final_snapshot.get("callback_wall_usec", -1)),
		"main_loop_frames_to_callback": (
			callback_frame - requested_frame if callback_frame >= 0 else -1
		),
		"main_loop_frame_interval_usec": _percentiles(frame_intervals_usec),
		"render_thread_record_usec": int(final_snapshot.get("render_thread_record_usec", -1)),
		"readback_bytes": int(final_snapshot.get("readback_bytes", -1)),
		"expected_readback_bytes": expected_callback_bytes,
		"timed_out": timed_out,
		"cleanup_completed": bool(final_snapshot.get("cleanup_completed", false)),
	}


func _gpu_submit(
	pixels: PackedByteArray,
	queries: PackedByteArray,
	query_count: int,
	result_capacity: int,
	batch_serial: int,
	incomplete_query_index: int,
	policy: Dictionary
) -> void:
	var rd := RenderingServer.get_rendering_device()
	if rd == null:
		_async_update({"status": "device_missing", "request_error": ERR_UNAVAILABLE})
		return
	var shader_text := FileAccess.get_file_as_string(SHADER_PATH)
	if shader_text.is_empty():
		_async_update({"status": "shader_missing", "request_error": ERR_FILE_NOT_FOUND})
		return
	var source := RDShaderSource.new()
	source.source_compute = shader_text.replace("#[compute]", "").strip_edges()
	var spirv := rd.shader_compile_spirv_from_source(source)
	var compile_error := spirv.get_stage_compile_error(
		RenderingDevice.SHADER_STAGE_COMPUTE
	)
	if not compile_error.is_empty():
		_async_update({
			"status": "shader_compile_failed",
			"request_error": ERR_COMPILATION_FAILED,
			"compile_error": compile_error,
		})
		return
	var shader := rd.shader_create_from_spirv(
		spirv,
		"GDGS conservative occlusion macro-grid async spike"
	)
	var pipeline := rd.compute_pipeline_create(shader)
	if not shader.is_valid() or not pipeline.is_valid():
		_free_rids(rd, [pipeline, shader])
		_async_update({"status": "pipeline_missing", "request_error": ERR_CANT_CREATE})
		return

	var height := query_count * FIXTURE_HEIGHT
	var grid_width := ceili(float(WIDTH) / float(MACRO_SIZE))
	var grid_height := ceili(float(height) / float(MACRO_SIZE))
	var grid_bytes := PackedByteArray()
	grid_bytes.resize(grid_width * grid_height * CELL_BYTES)
	grid_bytes.fill(0)
	var result_bytes := PackedByteArray()
	result_bytes.resize(RESULT_HEADER_WORDS * 4 + result_capacity * RESULT_BYTES)
	result_bytes.fill(0)
	result_bytes.encode_u32(4 * 4, batch_serial)
	result_bytes.encode_u32(5 * 4, query_count)
	result_bytes.encode_u32(6 * 4, result_capacity)
	var buffers: Array[RID] = [
		rd.storage_buffer_create(pixels.size(), pixels),
		rd.storage_buffer_create(grid_bytes.size(), grid_bytes),
		rd.storage_buffer_create(queries.size(), queries),
		rd.storage_buffer_create(result_bytes.size(), result_bytes),
	]
	for buffer: RID in buffers:
		if not buffer.is_valid():
			_free_rids(rd, buffers + [pipeline, shader])
			_async_update({"status": "buffer_missing", "request_error": ERR_CANT_CREATE})
			return
	var uniforms: Array[RDUniform] = []
	for binding in buffers.size():
		var uniform := RDUniform.new()
		uniform.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
		uniform.binding = binding
		uniform.add_id(buffers[binding])
		uniforms.push_back(uniform)
	var uniform_set := rd.uniform_set_create(uniforms, shader, 0)
	if not uniform_set.is_valid():
		_free_rids(rd, buffers + [pipeline, shader])
		_async_update({"status": "uniform_set_missing", "request_error": ERR_CANT_CREATE})
		return

	var record_begin := Time.get_ticks_usec()
	var compute_list := rd.compute_list_begin()
	rd.compute_list_bind_compute_pipeline(compute_list, pipeline)
	rd.compute_list_bind_uniform_set(compute_list, uniform_set, 0)
	var build_constants := _push_constants(
		0,
		WIDTH,
		height,
		grid_width,
		grid_height,
		query_count,
		result_capacity,
		batch_serial,
		incomplete_query_index,
		policy
	)
	rd.compute_list_set_push_constant(
		compute_list,
		build_constants,
		build_constants.size()
	)
	rd.compute_list_dispatch(compute_list, grid_width, grid_height, 1)
	rd.compute_list_add_barrier(compute_list)
	var query_constants := build_constants.duplicate()
	query_constants.encode_u32(0, 1)
	rd.compute_list_set_push_constant(
		compute_list,
		query_constants,
		query_constants.size()
	)
	rd.compute_list_dispatch(compute_list, query_count, 1, 1)
	rd.compute_list_add_barrier(compute_list)
	rd.compute_list_end()
	_async_update({
		"status": "recorded",
		"resources": [uniform_set] + buffers + [pipeline, shader],
		"render_thread_record_usec": Time.get_ticks_usec() - record_begin,
	})
	var request_error: Error = rd.buffer_get_data_async(
		buffers[3],
		Callable(self, "_on_async_readback"),
		0,
		result_bytes.size()
	)
	_async_update({
		"status": "pending" if request_error == OK else "request_failed",
		"request_error": request_error,
	})


func _on_async_readback(bytes: PackedByteArray) -> void:
	var snapshot := _async_snapshot()
	_async_update({
		"status": "callback_completed",
		"callback_completed": true,
		"callback_on_main_thread": Thread.is_main_thread(),
		"callback_wall_usec": (
			Time.get_ticks_usec()
			- int(snapshot.get("requested_at_usec", Time.get_ticks_usec()))
		),
		"readback": bytes.duplicate(),
		"readback_bytes": bytes.size(),
	})


func _gpu_cleanup() -> void:
	var rd := RenderingServer.get_rendering_device()
	var snapshot := _async_snapshot()
	if rd != null:
		_free_rids(rd, snapshot.get("resources", []))
	_async_update({
		"resources": [],
		"cleanup_completed": true,
	})


func _ingest_readback(
	bytes: PackedByteArray,
	definition: Dictionary,
	fixtures: Array[Dictionary],
	expected_generations: Dictionary
) -> Dictionary:
	var reasons: Array[String] = []
	var capacity := int(definition["capacity"])
	var query_count := fixtures.size()
	var expected_size := RESULT_HEADER_WORDS * 4 + capacity * RESULT_BYTES
	if bytes.size() != expected_size:
		reasons.push_back("RESULT_SIZE_MISMATCH")
		return _rejected_ingestion(reasons)
	var header := {
		"built_cells": bytes.decode_u32(0),
		"complete_results": bytes.decode_u32(4),
		"injected_incomplete": bytes.decode_u32(8),
		"capacity_denied": bytes.decode_u32(12),
		"batch_serial": bytes.decode_u32(16),
		"query_count": bytes.decode_u32(20),
		"result_capacity": bytes.decode_u32(24),
	}
	var expected_cell_count := 2 * fixtures.size()
	if int(header["built_cells"]) != expected_cell_count:
		reasons.push_back("GRID_INCOMPLETE")
	if int(header["batch_serial"]) != int(definition["batch_serial"]):
		reasons.push_back("HEADER_BATCH_STALE")
	if int(header["query_count"]) != query_count:
		reasons.push_back("HEADER_QUERY_COUNT_MISMATCH")
	if int(header["result_capacity"]) != capacity:
		reasons.push_back("HEADER_CAPACITY_MISMATCH")
	if capacity < query_count or int(header["capacity_denied"]) != 0:
		reasons.push_back("CAPACITY_DENIED")
	if (
		int(header["complete_results"]) != query_count
		or int(header["injected_incomplete"]) != 0
	):
		reasons.push_back("BATCH_INCOMPLETE")

	var staged: Array[Dictionary] = []
	for query_index in mini(query_count, capacity):
		var fixture: Dictionary = fixtures[query_index]
		var base := RESULT_HEADER_WORDS * 4 + query_index * RESULT_BYTES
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
			"maximum_depth": bytes.decode_float(base + 44),
			"batch_serial": bytes.decode_u32(base + 48),
			"completion": bytes.decode_u32(base + 52),
			"view_group_identity": bytes.decode_u32(base + 56),
			"visible_target_index": bytes.decode_u32(base + 60),
			"gpu_completion_token": bytes.decode_u32(base + 64),
			"internal_render_width": bytes.decode_u32(base + 68),
			"internal_render_height": bytes.decode_u32(base + 72),
			"occlusion_policy_identity": bytes.decode_u32(base + 76),
		}
		if int(record["magic"]) != RESULT_MAGIC:
			reasons.push_back("RECORD_%d_MAGIC_INVALID" % query_index)
		if int(record["completion"]) != RESULT_COMPLETE:
			reasons.push_back("RECORD_%d_INCOMPLETE" % query_index)
		if int(record["query_id"]) != int(fixture["query_id"]):
			reasons.push_back("RECORD_%d_ID_MISMATCH" % query_index)
		if int(record["batch_serial"]) != int(definition["batch_serial"]):
			reasons.push_back("RECORD_%d_BATCH_STALE" % query_index)
		if not _record_generations_match(record, expected_generations):
			reasons.push_back("RECORD_%d_GENERATION_STALE" % query_index)
		if int(record["verdict"]) != int(fixture["expected_verdict"]):
			reasons.push_back("RECORD_%d_VERDICT_MISMATCH" % query_index)
		if int(record["reason"]) != int(fixture["expected_gpu_reason"]):
			reasons.push_back("RECORD_%d_REASON_MISMATCH" % query_index)
		if (
			int(record["verdict"]) == VERDICT_OCCLUDED
			and not bool(fixture["oracle"].get("occluded", false))
		):
			reasons.push_back("RECORD_%d_FALSE_OCCLUSION" % query_index)
		staged.push_back(record)
	if not reasons.is_empty():
		var rejected := _rejected_ingestion(reasons)
		rejected["header"] = header
		rejected["records"] = staged
		return rejected
	_published_results = staged
	_published_batch_serial = int(definition["batch_serial"])
	return {
		"accepted": true,
		"published": true,
		"reasons": [],
		"header": header,
		"records": staged,
		"ingestion_on_main_thread": Thread.is_main_thread(),
	}


func _record_generations_match(
	record: Dictionary,
	expected: Dictionary
) -> bool:
	return (
		int(record["tileset_generation"]) == int(expected["tileset"])
		and int(record["view_generation"]) == int(expected["view"])
		and int(record["camera_generation"]) == int(expected["camera"])
		and int(record["selection_generation"]) == int(expected["selection"])
		and int(record["publication_serial"]) == int(expected["publication"])
		and int(record["proxy_reuse_generation"]) == int(expected["proxy_reuse"])
		and int(record["view_group_identity"]) == int(expected["view_group"])
		and int(record["visible_target_index"]) == int(expected["visible_target"])
		and int(record["gpu_completion_token"]) == int(expected["gpu_completion"])
		and int(record["internal_render_width"]) == int(expected["render_width"])
		and int(record["internal_render_height"]) == int(expected["render_height"])
		and int(record["occlusion_policy_identity"]) == int(expected["policy_identity"])
	)


func _rejected_ingestion(reasons: Array[String]) -> Dictionary:
	return {
		"accepted": false,
		"published": false,
		"reasons": reasons,
		"header": {},
		"records": [],
		"ingestion_on_main_thread": Thread.is_main_thread(),
	}


func _pack_pixels(fixtures: Array[Dictionary]) -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(WIDTH * FIXTURE_HEIGHT * fixtures.size() * PIXEL_BYTES)
	for fixture_index in fixtures.size():
		var source: Dictionary = fixtures[fixture_index]["source"]
		var alpha: PackedFloat32Array = source["alpha"]
		var depth: PackedFloat32Array = source["threshold_depth"]
		for pixel_index in WIDTH * FIXTURE_HEIGHT:
			var stacked_index := fixture_index * WIDTH * FIXTURE_HEIGHT + pixel_index
			var base := stacked_index * PIXEL_BYTES
			bytes.encode_float(base, alpha[pixel_index])
			bytes.encode_float(base + 4, depth[pixel_index])
	return bytes


func _pack_queries(
	fixtures: Array[Dictionary],
	generations: Dictionary,
	policy: Dictionary
) -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(fixtures.size() * QUERY_BYTES)
	bytes.fill(0)
	for index in fixtures.size():
		var fixture: Dictionary = fixtures[index]
		var base := index * QUERY_BYTES
		bytes.encode_u32(base + 0, 0)
		bytes.encode_u32(base + 4, index)
		bytes.encode_u32(base + 8, 2)
		bytes.encode_u32(base + 12, index + 1)
		bytes.encode_float(base + 16, float(fixture["nearest_depth"]))
		bytes.encode_float(base + 20, float(policy["depth_bias"]))
		bytes.encode_float(base + 24, float(policy["epsilon"]))
		bytes.encode_u32(base + 28, int(fixture["query_id"]))
		bytes.encode_u32(base + 32, int(generations["tileset"]))
		bytes.encode_u32(base + 36, int(generations["view"]))
		bytes.encode_u32(base + 40, int(generations["camera"]))
		bytes.encode_u32(base + 44, int(generations["selection"]))
		bytes.encode_u32(base + 48, int(generations["publication"]))
		bytes.encode_u32(base + 52, int(generations["proxy_reuse"]))
		bytes.encode_u32(base + 56, int(fixture["flags"]))
		bytes.encode_u32(base + 60, 1)
		bytes.encode_u32(base + 64, int(generations["view_group"]))
		bytes.encode_u32(base + 68, int(generations["visible_target"]))
		bytes.encode_u32(base + 72, int(generations["gpu_completion"]))
		bytes.encode_u32(base + 76, int(generations["render_width"]))
		bytes.encode_u32(base + 80, int(generations["render_height"]))
		bytes.encode_u32(base + 84, int(generations["policy_identity"]))
	return bytes


func _push_constants(
	phase: int,
	width: int,
	height: int,
	grid_width: int,
	grid_height: int,
	query_count: int,
	result_capacity: int,
	batch_serial: int,
	incomplete_query_index: int,
	policy: Dictionary
) -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(64)
	bytes.encode_u32(0, phase)
	bytes.encode_u32(4, width)
	bytes.encode_u32(8, height)
	bytes.encode_u32(12, grid_width)
	bytes.encode_u32(16, grid_height)
	bytes.encode_u32(20, query_count)
	bytes.encode_u32(24, result_capacity)
	bytes.encode_u32(28, batch_serial)
	bytes.encode_u32(32, incomplete_query_index)
	bytes.encode_float(36, float(policy["opaque_threshold"]))
	bytes.encode_float(40, float(policy["near_plane"]))
	bytes.encode_float(44, float(policy["epsilon"]))
	bytes.encode_u32(48, width * height)
	bytes.encode_u32(52, grid_width * grid_height)
	bytes.encode_u32(56, query_count)
	bytes.encode_u32(
		60,
		RESULT_HEADER_WORDS + result_capacity * RESULT_WORDS
	)
	return bytes


func _make_fixtures(policy: Dictionary) -> Array[Dictionary]:
	var fixtures: Array[Dictionary] = []
	var opaque := _source(1.0, 10.0)
	_set_right_cell_depth(opaque, 11.0)
	fixtures.push_back(_fixture(
		1, "opaque_two_cells", opaque, 11.2, 0,
		VERDICT_OCCLUDED, REASON_OCCLUDED, true, false, policy
	))
	var transparent := _source(1.0, 10.0)
	transparent["alpha"][0] = 0.8
	fixtures.push_back(_fixture(
		2, "transparent_pixel", transparent, 12.0, 0,
		VERDICT_NOT_OCCLUDED, REASON_UNCOVERED_CELL, true, false, policy
	))
	var hole := _source(1.0, 10.0)
	hole["alpha"][77] = 0.0
	fixtures.push_back(_fixture(
		3, "one_pixel_hole", hole, 12.0, 0,
		VERDICT_NOT_OCCLUDED, REASON_UNCOVERED_CELL, true, false, policy
	))
	var interpenetrating := _source(1.0, 10.0)
	interpenetrating["threshold_depth"][31] = 12.1
	fixtures.push_back(_fixture(
		4, "interpenetrating_depth", interpenetrating, 12.0, 0,
		VERDICT_NOT_OCCLUDED, REASON_INSUFFICIENT_DEPTH_MARGIN,
		true, false, policy
	))
	var numerical_blocked := _source(1.0, 10.0)
	fixtures.push_back(_fixture(
		5, "numerical_margin_blocked", numerical_blocked, 10.1, 0,
		VERDICT_NOT_OCCLUDED, REASON_INSUFFICIENT_DEPTH_MARGIN,
		true, false, policy
	))
	var numerical_clear := _source(1.0, 10.0)
	fixtures.push_back(_fixture(
		6, "numerical_margin_clear", numerical_clear, 10.2, 0,
		VERDICT_OCCLUDED, REASON_OCCLUDED, true, false, policy
	))
	var near_plane := _source(1.0, 10.0)
	fixtures.push_back(_fixture(
		7, "near_plane_crossing", near_plane, 12.0,
		QUERY_FLAG_NEAR_PLANE, VERDICT_NOT_OCCLUDED, REASON_NEAR_PLANE,
		true, true, policy
	))
	var unsupported := _source(1.0, 10.0)
	fixtures.push_back(_fixture(
		8, "unsupported_bound", unsupported, 12.0,
		QUERY_FLAG_UNSUPPORTED_BOUND, VERDICT_NOT_OCCLUDED,
		REASON_UNSUPPORTED_BOUND, false, false, policy
	))
	var nonfinite := _source(1.0, 10.0)
	nonfinite["threshold_depth"][255] = NAN
	fixtures.push_back(_fixture(
		9, "nonfinite_depth", nonfinite, 12.0, 0,
		VERDICT_NOT_OCCLUDED, REASON_UNCOVERED_CELL, true, false, policy
	))
	var invalid_query := _source(1.0, 10.0)
	fixtures.push_back(_fixture(
		10, "unknown_flag_and_nonfinite_query", invalid_query, NAN, 8,
		VERDICT_NOT_OCCLUDED, REASON_INVALID_QUERY, true, false, policy
	))
	return fixtures


func _fixture(
	query_id: int,
	id: String,
	source: Dictionary,
	nearest_depth: float,
	flags: int,
	expected_verdict: int,
	expected_gpu_reason: int,
	supported: bool,
	near_plane_crossing: bool,
	policy: Dictionary
) -> Dictionary:
	var query := {
		"supported": supported,
		"near_plane_crossing": near_plane_crossing,
		"screen_rect": Rect2(0.0, 0.0, float(WIDTH), float(FIXTURE_HEIGHT)),
		"nearest_depth": nearest_depth,
	}
	var oracle := Oracle.classify_pixel_oracle(
		Vector2i(WIDTH, FIXTURE_HEIGHT),
		source["alpha"],
		source["threshold_depth"],
		query,
		policy
	)
	return {
		"query_id": query_id,
		"id": id,
		"source": source,
		"query": query,
		"nearest_depth": nearest_depth,
		"flags": flags,
		"expected_verdict": expected_verdict,
		"expected_gpu_reason": expected_gpu_reason,
		"oracle": oracle,
	}


func _validate_cpu_fixtures(
	fixtures: Array[Dictionary],
	policy: Dictionary
) -> Array[Dictionary]:
	var evidence: Array[Dictionary] = []
	for fixture: Dictionary in fixtures:
		var grid := Oracle.build_grid(
			Vector2i(WIDTH, FIXTURE_HEIGHT),
			fixture["source"]["alpha"],
			fixture["source"]["threshold_depth"],
			policy
		)
		var candidate := Oracle.classify_grid(grid, fixture["query"], policy)
		var oracle: Dictionary = fixture["oracle"]
		var expected_occluded := int(fixture["expected_verdict"]) == VERDICT_OCCLUDED
		_expect(
			bool(candidate.get("occluded", false)) == expected_occluded,
			"%s CPU grid verdict was not frozen" % fixture["id"]
		)
		_expect(
			bool(oracle.get("occluded", false)) == expected_occluded,
			"%s pixel oracle verdict was not frozen" % fixture["id"]
		)
		_expect(
			not bool(candidate.get("occluded", false))
				or bool(oracle.get("occluded", false)),
			"%s CPU candidate violated the no-false-occlusion invariant" % fixture["id"]
		)
		evidence.push_back({
			"id": fixture["id"],
			"query_id": fixture["query_id"],
			"expected_occluded": expected_occluded,
			"expected_gpu_reason": fixture["expected_gpu_reason"],
			"candidate_reason": candidate.get("reason", ""),
			"oracle_reason": oracle.get("reason", ""),
		})
	return evidence


func _source(alpha_value: float, depth_value: float) -> Dictionary:
	var alpha := PackedFloat32Array()
	alpha.resize(WIDTH * FIXTURE_HEIGHT)
	alpha.fill(alpha_value)
	var depth := PackedFloat32Array()
	depth.resize(WIDTH * FIXTURE_HEIGHT)
	depth.fill(depth_value)
	return {
		"alpha": alpha,
		"threshold_depth": depth,
	}


func _set_right_cell_depth(source: Dictionary, value: float) -> void:
	for y in FIXTURE_HEIGHT:
		for x in range(MACRO_SIZE, WIDTH):
			source["threshold_depth"][y * WIDTH + x] = value


func _policy() -> Dictionary:
	return {
		"macro_size": MACRO_SIZE,
		"opaque_threshold": 0.99,
		"depth_bias": 0.1,
		"epsilon": 0.00001,
		"near_plane": 0.1,
	}


func _async_update(values: Dictionary) -> void:
	_async_mutex.lock()
	for key: Variant in values:
		_async_state[key] = values[key]
	_async_mutex.unlock()


func _async_snapshot() -> Dictionary:
	_async_mutex.lock()
	var result := _async_state.duplicate(true)
	_async_mutex.unlock()
	return result


func _parse_options(arguments: PackedStringArray) -> Dictionary:
	var options := {}
	for argument in arguments:
		var value := String(argument)
		if not value.begins_with("--") or not value.contains("="):
			continue
		var separator := value.find("=")
		options[value.substr(2, separator - 2)] = value.substr(separator + 1)
	return options


func _percentiles(values: Array[float]) -> Dictionary:
	if values.is_empty():
		return {"count": 0, "p50": -1.0, "p95": -1.0, "maximum": -1.0}
	var sorted := values.duplicate()
	sorted.sort()
	return {
		"count": sorted.size(),
		"p50": _percentile_pick(sorted, 0.50),
		"p95": _percentile_pick(sorted, 0.95),
		"maximum": sorted.back(),
	}


func _percentile_pick(sorted: Array[float], fraction: float) -> float:
	var index := clampi(
		int(ceili(fraction * float(sorted.size() - 1))),
		0,
		sorted.size() - 1
	)
	return sorted[index]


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
		push_error("Unable to write occlusion async spike report: %s" % output_path)
		quit(1)
		return
	file.store_string(JSON.stringify(evidence, "  "))
	file.close()
	print("[gdgs-occlusion-macro-grid-async-spike] %s %s" % [
		"PASS" if _failures.is_empty() else "FAIL",
		output_path,
	])
	quit(0 if _failures.is_empty() else 1)
