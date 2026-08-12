extends SceneTree

const SHADER_PATH := "res://tests/gpu/shaders/gaussian_page_tile_merge_spike.glsl"
const TILE_SIZE := 16
const MAX_PAGES := 32
const SPLAT_BYTES := 48
const PAIR_BYTES := 8
const RANGE_BYTES := 8
const OUTPUT_BYTES := 16
const STATS_BYTES := 16
const DEFAULT_BENCHMARK_WIDTH := 128
const DEFAULT_BENCHMARK_HEIGHT := 128
const DEFAULT_BENCHMARK_PAGES := 8
const DEFAULT_BENCHMARK_ITERATIONS := 32
const DEFAULT_MOTION_FRAMES := 60
const EXACT_TOLERANCE := 1.0e-5

var _failures: Array[String] = []
var _main_device_mutex := Mutex.new()
var _main_device_state: Dictionary = {}

func _initialize() -> void:
	call_deferred("_run")

func _run() -> void:
	var options := _parse_options(OS.get_cmdline_user_args())
	var output_path := String(options.get(
		"output",
		ProjectSettings.globalize_path(
			"res://tests/.artifacts/page-tile-merge-spike/report.json"
		)
	))
	var benchmark_width := maxi(
		int(options.get("benchmark_width", DEFAULT_BENCHMARK_WIDTH)),
		1
	)
	var benchmark_height := maxi(
		int(options.get("benchmark_height", DEFAULT_BENCHMARK_HEIGHT)),
		1
	)
	var benchmark_pages := clampi(
		int(options.get("benchmark_pages", DEFAULT_BENCHMARK_PAGES)),
		1,
		MAX_PAGES
	)
	var benchmark_iterations := maxi(
		int(options.get("benchmark_iterations", DEFAULT_BENCHMARK_ITERATIONS)),
		1
	)
	var motion_frames := maxi(
		int(options.get("motion_frames", DEFAULT_MOTION_FRAMES)),
		1
	)
	var run_real_density_model := (
		int(options.get("run_real_density_model", 0)) == 1
	)
	var run_main_device_async := (
		int(options.get("run_main_device_async", 0)) == 1
	)
	if run_main_device_async:
		await _run_main_device_async(output_path)
		return

	var rd: RenderingDevice = RenderingServer.create_local_rendering_device()
	if rd == null:
		_fail("GDGS_PAGE_TILE_MERGE_DEVICE_MISSING")
		_finish(output_path, {})
		return
	var shader_text := FileAccess.get_file_as_string(SHADER_PATH)
	if shader_text.is_empty():
		_fail("GDGS_PAGE_TILE_MERGE_SHADER_MISSING")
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
		_fail("GDGS_PAGE_TILE_MERGE_SHADER_COMPILE: %s" % compile_error)
		rd.free()
		_finish(output_path, {})
		return
	var shader := rd.shader_create_from_spirv(spirv, "GDGS page tile merge spike")
	var pipeline := rd.compute_pipeline_create(shader)
	if not shader.is_valid() or not pipeline.is_valid():
		_fail("GDGS_PAGE_TILE_MERGE_PIPELINE_MISSING")
		_free_rids(rd, [pipeline, shader])
		rd.free()
		_finish(output_path, {})
		return

	var real_density_model := (
		_run_real_density_model(rd, shader, pipeline)
		if run_real_density_model
		else {}
	)
	var fixtures: Array[Dictionary] = []
	for fixture: Dictionary in _make_fixtures():
		fixtures.push_back(_run_fixture(rd, shader, pipeline, fixture))
	var benchmark_fixture := _make_benchmark_fixture(
		benchmark_width,
		benchmark_height,
		benchmark_pages
	)
	var benchmark := _run_benchmark(
		rd,
		shader,
		pipeline,
		benchmark_fixture,
		benchmark_iterations
	)
	var motion_queue := _run_motion_queue(
		rd,
		shader,
		pipeline,
		benchmark_fixture,
		motion_frames
	)
	_free_rids(rd, [pipeline, shader])
	rd.free()
	_finish(output_path, {
		"schema": "gdspatial-gaussian-page-tile-merge-gpu-spike-v1",
		"rendering_driver": RenderingServer.get_current_rendering_driver_name(),
		"rendering_method": RenderingServer.get_current_rendering_method(),
		"shader": {
			"path": SHADER_PATH,
			"sha256": FileAccess.get_sha256(SHADER_PATH)
		},
		"layout": {
			"splat_bytes": SPLAT_BYTES,
			"pair_bytes": PAIR_BYTES,
			"page_tile_range_bytes": RANGE_BYTES,
			"output_bytes_per_pixel": OUTPUT_BYTES,
			"maximum_pages_per_tile": MAX_PAGES,
			"merge_scope": "one 16x16 workgroup per tile",
			"pair_identity": "page and tile implicit; ordered depth plus splat index"
		},
		"fixtures": fixtures,
		"benchmark": benchmark,
		"synthetic_motion_queue": motion_queue,
		"real_density_model": real_density_model,
		"production_blocking_readback_proven": false,
		"readback_scope": "terminal spike evidence only; no readback occurs between admission and render or between benchmark iterations",
		"candidate": "compact_page_local_tile_ranges_with_bounded_k_way_merge_requires_render_path_integration"
	})

func _run_fixture(
	rd: RenderingDevice,
	shader: RID,
	pipeline: RID,
	fixture: Dictionary
) -> Dictionary:
	var packed := _pack_fixture(fixture)
	var reference := _render_reference(fixture)
	var page_depth := _render_page_depth(fixture)
	var dispatch := _dispatch(
		rd,
		shader,
		pipeline,
		fixture,
		packed,
		int(packed.max_pairs_per_tile),
		1
	)
	var implementation_error := _compare_images(
		reference,
		dispatch.get("image", [])
	)
	var page_depth_error := _compare_images(reference, page_depth)
	_expect(
		bool(dispatch.get("accepted", false)),
		"%s compact merge was rejected" % fixture.name
	)
	_expect(
		float(implementation_error.get("max_abs", INF)) <= EXACT_TOLERANCE,
		"%s compact merge diverged from the CPU oracle" % fixture.name
	)

	var capacity_denial := _dispatch(
		rd,
		shader,
		pipeline,
		fixture,
		packed,
		int(packed.max_pairs_per_tile) - 1,
		1
	)
	_expect(
		not bool(capacity_denial.get("accepted", true)),
		"%s capacity denial was accepted" % fixture.name
	)
	_expect(
		int(capacity_denial.get("stats", {}).get("writes", -1)) == 0,
		"%s capacity denial wrote a partial image" % fixture.name
	)

	var range_denial := _dispatch(
		rd,
		shader,
		pipeline,
		fixture,
		packed,
		int(packed.max_pairs_per_tile),
		1,
		int(packed.pair_count) - 1
	)
	_expect(
		not bool(range_denial.get("accepted", true)),
		"%s invalid range denial was accepted" % fixture.name
	)
	_expect(
		int(range_denial.get("stats", {}).get("writes", -1)) == 0,
		"%s invalid range denial wrote a partial image" % fixture.name
	)
	return {
		"name": fixture.name,
		"pixel_count": int(fixture.width) * int(fixture.height),
		"page_count": fixture.page_count,
		"splat_count": fixture.splats.size(),
		"pair_count": packed.pair_count,
		"max_pairs_per_tile": packed.max_pairs_per_tile,
		"compact_merge_error": implementation_error,
		"page_depth_reference_error": page_depth_error,
		"stats": dispatch.get("stats", {}),
		"capacity_denial": capacity_denial.get("stats", {}),
		"invalid_range_denial": range_denial.get("stats", {})
	}

func _run_real_density_model(
	rd: RenderingDevice,
	shader: RID,
	pipeline: RID
) -> Dictionary:
	const WIDTH := 1920
	const HEIGHT := 1080
	const PAGE_COUNT := 5
	const NONEMPTY_TILES := 420
	const TOTAL_PAIRS := 574185
	const HOTSPOT_PAIRS := 4981
	const NONEMPTY_PAGE_TILES := 526
	var generation_begin := Time.get_ticks_usec()
	var packed := _pack_real_density_model(
		WIDTH,
		HEIGHT,
		PAGE_COUNT,
		NONEMPTY_TILES,
		TOTAL_PAIRS,
		HOTSPOT_PAIRS
	)
	var generation_usec := Time.get_ticks_usec() - generation_begin
	if not bool(packed.get("accepted", false)):
		_fail("GDGS_PAGE_TILE_REAL_DENSITY_PACK_FAILED")
		return packed
	var dispatch := _dispatch_real_density_model(
		rd,
		shader,
		pipeline,
		WIDTH,
		HEIGHT,
		PAGE_COUNT,
		packed
	)
	var workspace := {
		"splats": (packed.splats as PackedByteArray).size(),
		"pairs": (packed.pairs as PackedByteArray).size(),
		"page_tile_ranges": (packed.ranges as PackedByteArray).size(),
		"output": WIDTH * HEIGHT * OUTPUT_BYTES,
		"stats": STATS_BYTES,
	}
	workspace["total"] = (
		int(workspace.splats)
		+ int(workspace.pairs)
		+ int(workspace.page_tile_ranges)
		+ int(workspace.output)
		+ int(workspace.stats)
	)
	var accepted := (
		bool(dispatch.get("accepted", false))
		and int(packed.get("pair_count", -1)) == TOTAL_PAIRS
		and int(packed.get("nonempty_page_tiles", -1))
			== NONEMPTY_PAGE_TILES
		and int(packed.get("maximum_pairs_per_tile", -1))
			== HOTSPOT_PAIRS
	)
	_expect(accepted, "Compact merge real-density pressure model failed")
	return {
		"accepted": accepted,
		"kind": (
			"deterministic pressure surrogate matching the observed SSE=1024 "
			+ "total/nonempty/hotspot/page-tile counts; not an image oracle"
		),
		"source_evidence": (
			"current-sse1024-pair-distribution-2026-08-03.json"
		),
		"width": WIDTH,
		"height": HEIGHT,
		"page_count": PAGE_COUNT,
		"nonempty_tiles": NONEMPTY_TILES,
		"nonempty_page_tiles": NONEMPTY_PAGE_TILES,
		"pair_count": TOTAL_PAIRS,
		"maximum_pairs_per_tile": HOTSPOT_PAIRS,
		"generation_usec": generation_usec,
		"workspace_bytes": workspace,
		"dispatch": dispatch,
		"limitations": [
			"The surrogate preserves aggregate and hotspot pressure, not the exact per-tile histogram or real projected geometry.",
			"Terminal sync/readback is probe-only; no readback occurs between admission and render.",
		]
	}

func _run_main_device_async(output_path: String) -> void:
	const WIDTH := 1920
	const HEIGHT := 1080
	const PAGE_COUNT := 5
	const NONEMPTY_TILES := 420
	const TOTAL_PAIRS := 574185
	const HOTSPOT_PAIRS := 4981
	const NONEMPTY_PAGE_TILES := 526
	const TIMEOUT_USEC := 30000000
	const TIMESTAMP_GRACE_FRAMES := 8
	var generation_begin := Time.get_ticks_usec()
	var packed := _pack_real_density_model(
		WIDTH,
		HEIGHT,
		PAGE_COUNT,
		NONEMPTY_TILES,
		TOTAL_PAIRS,
		HOTSPOT_PAIRS
	)
	var generation_usec := Time.get_ticks_usec() - generation_begin
	if not bool(packed.get("accepted", false)):
		_fail("GDGS_PAGE_TILE_MAIN_DEVICE_PACK_FAILED")
		_finish(output_path, {
			"schema": "gdspatial-gaussian-page-tile-merge-main-device-async-spike-v1",
			"main_device_async": {"accepted": false, "packing": packed}
		})
		return

	var requested_at_usec := Time.get_ticks_usec()
	var requested_process_frame := Engine.get_process_frames()
	_main_device_mutex.lock()
	_main_device_state = {
		"status": "scheduled",
		"requested_at_usec": requested_at_usec,
		"requested_process_frame": requested_process_frame,
		"callback_completed": false,
		"request_error": OK,
		"gpu_usec": -1.0,
		"cleanup_completed": false,
	}
	_main_device_mutex.unlock()
	RenderingServer.call_on_render_thread(
		Callable(self, "_main_device_submit").bind(
			packed,
			WIDTH,
			HEIGHT,
			PAGE_COUNT
		)
	)

	var frame_intervals_usec: Array[float] = []
	var previous_frame_usec := Time.get_ticks_usec()
	var completion_observed_frame := -1
	var timed_out := false
	while true:
		await process_frame
		var now_usec := Time.get_ticks_usec()
		frame_intervals_usec.push_back(float(now_usec - previous_frame_usec))
		previous_frame_usec = now_usec
		RenderingServer.call_on_render_thread(
			Callable(self, "_main_device_poll_timestamp")
		)
		var snapshot := _main_device_snapshot()
		if int(snapshot.get("request_error", OK)) != OK:
			break
		if bool(snapshot.get("callback_completed", false)):
			if completion_observed_frame < 0:
				completion_observed_frame = Engine.get_process_frames()
			if (
				float(snapshot.get("gpu_usec", -1.0)) >= 0.0
				or Engine.get_process_frames() - completion_observed_frame
					>= TIMESTAMP_GRACE_FRAMES
			):
				break
		if now_usec - requested_at_usec >= TIMEOUT_USEC:
			timed_out = true
			break

	var final_snapshot := _main_device_snapshot()
	if (
		bool(final_snapshot.get("callback_completed", false))
		or int(final_snapshot.get("request_error", OK)) != OK
	):
		RenderingServer.call_on_render_thread(
			Callable(self, "_main_device_cleanup")
		)
		for cleanup_frame in 120:
			await process_frame
			final_snapshot = _main_device_snapshot()
			if bool(final_snapshot.get("cleanup_completed", false)):
				break

	var stats: Dictionary = final_snapshot.get("stats", {})
	var expected_writes := WIDTH * HEIGHT
	var accepted := (
		not timed_out
		and bool(final_snapshot.get("callback_completed", false))
		and int(final_snapshot.get("request_error", FAILED)) == OK
		and int(final_snapshot.get("readback_bytes", -1)) == STATS_BYTES
		and int(stats.get("denied_flags", -1)) == 0
		and int(stats.get("required_max", -1)) == HOTSPOT_PAIRS
		and int(stats.get("writes", -1)) == expected_writes
		and bool(final_snapshot.get("cleanup_completed", false))
	)
	_expect(accepted, "Compact merge main-device asynchronous pressure spike failed")
	var workspace := {
		"splats": (packed.splats as PackedByteArray).size(),
		"pairs": (packed.pairs as PackedByteArray).size(),
		"page_tile_ranges": (packed.ranges as PackedByteArray).size(),
		"output": WIDTH * HEIGHT * OUTPUT_BYTES,
		"stats": STATS_BYTES,
	}
	workspace["total"] = (
		int(workspace.splats)
		+ int(workspace.pairs)
		+ int(workspace.page_tile_ranges)
		+ int(workspace.output)
		+ int(workspace.stats)
	)
	_finish(output_path, {
		"schema": "gdspatial-gaussian-page-tile-merge-main-device-async-spike-v1",
		"rendering_driver": RenderingServer.get_current_rendering_driver_name(),
		"rendering_method": RenderingServer.get_current_rendering_method(),
		"shader": {
			"path": SHADER_PATH,
			"sha256": FileAccess.get_sha256(SHADER_PATH)
		},
		"main_device_async": {
			"accepted": accepted,
			"kind": "main RenderingDevice asynchronous real-density pressure surrogate; not an image oracle or integrated camera path",
			"width": WIDTH,
			"height": HEIGHT,
			"page_count": PAGE_COUNT,
			"nonempty_tiles": NONEMPTY_TILES,
			"nonempty_page_tiles": NONEMPTY_PAGE_TILES,
			"pair_count": TOTAL_PAIRS,
			"maximum_pairs_per_tile": HOTSPOT_PAIRS,
			"generation_usec": generation_usec,
			"workspace_bytes": workspace,
			"dispatches": 2,
			"explicit_submits": 0,
			"blocking_syncs": 0,
			"blocking_buffer_readbacks": 0,
			"asynchronous_terminal_readbacks": 1,
			"request_error": int(final_snapshot.get("request_error", FAILED)),
			"render_thread_record_usec": int(final_snapshot.get("render_thread_record_usec", -1)),
			"callback_wall_usec": int(final_snapshot.get("callback_wall_usec", -1)),
			"main_loop_frames_to_callback": (
				completion_observed_frame - requested_process_frame
				if completion_observed_frame >= 0
				else -1
			),
			"main_loop_frame_interval_usec": _percentiles(frame_intervals_usec),
			"gpu_usec": float(final_snapshot.get("gpu_usec", -1.0)),
			"captured_timestamp_frame": int(final_snapshot.get("captured_timestamp_frame", -1)),
			"readback_bytes": int(final_snapshot.get("readback_bytes", -1)),
			"stats": stats,
			"expected_writes": expected_writes,
			"timed_out": timed_out,
			"cleanup_completed": bool(final_snapshot.get("cleanup_completed", false)),
			"limitations": [
				"The surrogate preserves aggregate and hotspot pressure, not the exact per-tile histogram or real projected geometry.",
				"The asynchronous stats readback is terminal test evidence; the output image is neither read back nor presented.",
				"This probe does not measure camera projection, integrated motion, presented-camera age or compositor image error."
			]
		},
		"production_blocking_readback_proven": false,
		"candidate": "compact_page_local_tile_ranges_with_bounded_k_way_merge_requires_render_path_integration"
	})

func _main_device_submit(
	packed: Dictionary,
	width: int,
	height: int,
	page_count: int
) -> void:
	var rd := RenderingServer.get_rendering_device()
	if rd == null:
		_main_device_update({
			"status": "device_missing",
			"request_error": ERR_UNAVAILABLE,
		})
		return
	var shader_text := FileAccess.get_file_as_string(SHADER_PATH)
	if shader_text.is_empty():
		_main_device_update({
			"status": "shader_missing",
			"request_error": ERR_FILE_NOT_FOUND,
		})
		return
	var source := RDShaderSource.new()
	source.source_compute = shader_text.replace("#[compute]", "").strip_edges()
	var spirv := rd.shader_compile_spirv_from_source(source)
	var compile_error := spirv.get_stage_compile_error(
		RenderingDevice.SHADER_STAGE_COMPUTE
	)
	if not compile_error.is_empty():
		_main_device_update({
			"status": "shader_compile_failed",
			"request_error": ERR_COMPILATION_FAILED,
			"compile_error": compile_error,
		})
		return
	var shader := rd.shader_create_from_spirv(
		spirv,
		"GDGS page tile merge main-device async spike"
	)
	var pipeline := rd.compute_pipeline_create(shader)
	if not shader.is_valid() or not pipeline.is_valid():
		_free_rids(rd, [pipeline, shader])
		_main_device_update({
			"status": "pipeline_missing",
			"request_error": ERR_CANT_CREATE,
		})
		return
	var output_bytes := PackedByteArray()
	output_bytes.resize(width * height * OUTPUT_BYTES)
	var stats_bytes := PackedByteArray()
	stats_bytes.resize(STATS_BYTES)
	var buffers: Array[RID] = [
		rd.storage_buffer_create(packed.splats.size(), packed.splats),
		rd.storage_buffer_create(packed.pairs.size(), packed.pairs),
		rd.storage_buffer_create(packed.ranges.size(), packed.ranges),
		rd.storage_buffer_create(output_bytes.size(), output_bytes),
		rd.storage_buffer_create(stats_bytes.size(), stats_bytes),
	]
	for buffer: RID in buffers:
		if not buffer.is_valid():
			_free_rids(rd, buffers + [pipeline, shader])
			_main_device_update({
				"status": "buffer_missing",
				"request_error": ERR_CANT_CREATE,
			})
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
		_main_device_update({
			"status": "uniform_set_missing",
			"request_error": ERR_CANT_CREATE,
		})
		return

	var marker := "gdgs_ptma_%d" % Time.get_ticks_usec()
	var record_begin := Time.get_ticks_usec()
	rd.capture_timestamp(marker + "_begin")
	var compute_list := rd.compute_list_begin()
	rd.compute_list_bind_compute_pipeline(compute_list, pipeline)
	rd.compute_list_bind_uniform_set(compute_list, uniform_set, 0)
	for phase in 2:
		var constants := _push_constants(
			width,
			height,
			page_count,
			int(packed.splat_count),
			int(packed.pair_count),
			int(packed.maximum_pairs_per_tile),
			phase,
			0
		)
		rd.compute_list_set_push_constant(
			compute_list,
			constants,
			constants.size()
		)
		rd.compute_list_dispatch(
			compute_list,
			ceili(float(width) / float(TILE_SIZE)),
			ceili(float(height) / float(TILE_SIZE)),
			1
		)
		rd.compute_list_add_barrier(compute_list)
	rd.compute_list_end()
	rd.capture_timestamp(marker + "_end")
	_main_device_update({
		"status": "recorded",
		"marker": marker,
		"resources": [uniform_set] + buffers + [pipeline, shader],
		"render_thread_record_usec": Time.get_ticks_usec() - record_begin,
	})
	var request_error: Error = rd.buffer_get_data_async(
		buffers[4],
		Callable(self, "_on_main_device_async_readback"),
		0,
		STATS_BYTES
	)
	_main_device_update({
		"status": "pending" if request_error == OK else "request_failed",
		"request_error": request_error,
	})

func _on_main_device_async_readback(bytes: PackedByteArray) -> void:
	var snapshot := _main_device_snapshot()
	var marker := String(snapshot.get("marker", ""))
	var rd := RenderingServer.get_rendering_device()
	var gpu_usec := -1.0
	var captured_frame := -1
	if rd != null and not marker.is_empty():
		gpu_usec = _timestamp_delta_usec(
			rd,
			marker + "_begin",
			marker + "_end"
		)
		captured_frame = rd.get_captured_timestamps_frame()
	var stats := {}
	if bytes.size() == STATS_BYTES:
		stats = {
			"denied_flags": bytes.decode_u32(0),
			"required_max": bytes.decode_u32(4),
			"comparisons": bytes.decode_u32(8),
			"writes": bytes.decode_u32(12),
		}
	_main_device_update({
		"status": "callback_completed",
		"callback_completed": true,
		"callback_wall_usec": (
			Time.get_ticks_usec()
			- int(snapshot.get("requested_at_usec", Time.get_ticks_usec()))
		),
		"readback_bytes": bytes.size(),
		"stats": stats,
		"gpu_usec": gpu_usec,
		"captured_timestamp_frame": captured_frame,
	})

func _main_device_poll_timestamp() -> void:
	var snapshot := _main_device_snapshot()
	if float(snapshot.get("gpu_usec", -1.0)) >= 0.0:
		return
	var marker := String(snapshot.get("marker", ""))
	var rd := RenderingServer.get_rendering_device()
	if rd == null or marker.is_empty():
		return
	var gpu_usec := _timestamp_delta_usec(
		rd,
		marker + "_begin",
		marker + "_end"
	)
	if gpu_usec >= 0.0:
		_main_device_update({
			"gpu_usec": gpu_usec,
			"captured_timestamp_frame": rd.get_captured_timestamps_frame(),
		})

func _main_device_cleanup() -> void:
	var rd := RenderingServer.get_rendering_device()
	var snapshot := _main_device_snapshot()
	if rd != null:
		_free_rids(rd, snapshot.get("resources", []))
	_main_device_update({
		"resources": [],
		"cleanup_completed": true,
	})

func _main_device_update(values: Dictionary) -> void:
	_main_device_mutex.lock()
	for key: Variant in values:
		_main_device_state[key] = values[key]
	_main_device_mutex.unlock()

func _main_device_snapshot() -> Dictionary:
	_main_device_mutex.lock()
	var result := _main_device_state.duplicate(true)
	_main_device_mutex.unlock()
	return result

func _pack_real_density_model(
	width: int,
	height: int,
	page_count: int,
	nonempty_tiles: int,
	total_pairs: int,
	hotspot_pairs: int
) -> Dictionary:
	var tile_grid_x := ceili(float(width) / float(TILE_SIZE))
	var tile_grid_y := ceili(float(height) / float(TILE_SIZE))
	var tile_count := tile_grid_x * tile_grid_y
	if (
		nonempty_tiles <= 0
		or nonempty_tiles > tile_count
		or total_pairs < hotspot_pairs
		or page_count <= 0
		or page_count > MAX_PAGES
	):
		return {"accepted": false, "error_id": "INVALID_MODEL_INPUT"}
	var tile_pairs := PackedInt32Array()
	tile_pairs.resize(nonempty_tiles)
	tile_pairs[0] = hotspot_pairs
	var remaining := total_pairs - hotspot_pairs
	var base := int(remaining / (nonempty_tiles - 1))
	var remainder := remaining - base * (nonempty_tiles - 1)
	for tile in range(1, nonempty_tiles):
		tile_pairs[tile] = base + (1 if tile <= remainder else 0)

	var range_words := PackedInt32Array()
	range_words.resize(tile_count * page_count * 2)
	var splat_words := PackedFloat32Array()
	splat_words.resize(total_pairs * 12)
	var pair_words := PackedInt32Array()
	pair_words.resize(total_pairs * 2)
	var output_index := 0
	var nonempty_page_tile_count := 0
	for tile in nonempty_tiles:
		var active_pages := 1
		if tile == 1:
			active_pages = 4
		elif tile in [2, 3]:
			active_pages = 3
		elif tile >= 4 and tile < 103:
			active_pages = 2
		var count_for_tile := int(tile_pairs[tile])
		var per_page := int(count_for_tile / active_pages)
		var per_page_remainder := count_for_tile - per_page * active_pages
		for page_slot in active_pages:
			var page := (tile + page_slot) % page_count
			var count := per_page + (
				1 if page_slot < per_page_remainder else 0
			)
			var range_index := (tile * page_count + page) * 2
			range_words[range_index] = output_index
			range_words[range_index + 1] = count
			nonempty_page_tile_count += 1
			for local_index in count:
				var splat_index := output_index
				var splat_base := splat_index * 12
				var tile_x := tile % tile_grid_x
				var tile_y := int(tile / tile_grid_x)
				var pixel_x := tile_x * TILE_SIZE + (local_index % TILE_SIZE)
				var pixel_y := tile_y * TILE_SIZE + (
					int(local_index / TILE_SIZE) % TILE_SIZE
				)
				var depth := (
					0.05
					+ 0.9 * float(local_index) / float(maxi(count, 1))
					+ float(page_slot) * 1.0e-6
				)
				splat_words[splat_base] = 0.2 + float(page) * 0.1
				splat_words[splat_base + 1] = 0.7
				splat_words[splat_base + 2] = 0.4
				splat_words[splat_base + 3] = 0.08
				splat_words[splat_base + 4] = float(pixel_x)
				splat_words[splat_base + 5] = float(pixel_y)
				splat_words[splat_base + 6] = 0.035
				splat_words[splat_base + 7] = 0.0
				splat_words[splat_base + 8] = 0.035
				splat_words[splat_base + 9] = depth
				splat_words[splat_base + 10] = float(page)
				splat_words[splat_base + 11] = float(splat_index)
				pair_words[splat_index * 2] = _float_bits(depth)
				pair_words[splat_index * 2 + 1] = splat_index
				output_index += 1
	return {
		"accepted": (
			output_index == total_pairs
			and nonempty_page_tile_count == 526
		),
		"splats": splat_words.to_byte_array(),
		"pairs": pair_words.to_byte_array(),
		"ranges": range_words.to_byte_array(),
		"splat_count": output_index,
		"pair_count": output_index,
		"tile_count": tile_count,
		"nonempty_page_tiles": nonempty_page_tile_count,
		"maximum_pairs_per_tile": hotspot_pairs,
	}

func _dispatch_real_density_model(
	rd: RenderingDevice,
	shader: RID,
	pipeline: RID,
	width: int,
	height: int,
	page_count: int,
	packed: Dictionary
) -> Dictionary:
	var output_bytes := PackedByteArray()
	output_bytes.resize(width * height * OUTPUT_BYTES)
	var stats_bytes := PackedByteArray()
	stats_bytes.resize(STATS_BYTES)
	var buffers: Array[RID] = [
		rd.storage_buffer_create(packed.splats.size(), packed.splats),
		rd.storage_buffer_create(packed.pairs.size(), packed.pairs),
		rd.storage_buffer_create(packed.ranges.size(), packed.ranges),
		rd.storage_buffer_create(output_bytes.size(), output_bytes),
		rd.storage_buffer_create(stats_bytes.size(), stats_bytes),
	]
	for buffer: RID in buffers:
		if not buffer.is_valid():
			_free_rids(rd, buffers)
			return {"accepted": false, "error_id": "BUFFER_MISSING"}
	var uniforms: Array[RDUniform] = []
	for binding in buffers.size():
		var uniform := RDUniform.new()
		uniform.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
		uniform.binding = binding
		uniform.add_id(buffers[binding])
		uniforms.push_back(uniform)
	var uniform_set := rd.uniform_set_create(uniforms, shader, 0)
	if not uniform_set.is_valid():
		_free_rids(rd, buffers)
		return {"accepted": false, "error_id": "UNIFORM_SET_MISSING"}
	# Keep both suffixes within RenderingDevice's timestamp-name limit.
	var marker := "gdgs_pt_rd_%d" % Time.get_ticks_usec()
	rd.capture_timestamp(marker + "_begin")
	var wall_begin := Time.get_ticks_usec()
	var compute_list := rd.compute_list_begin()
	rd.compute_list_bind_compute_pipeline(compute_list, pipeline)
	rd.compute_list_bind_uniform_set(compute_list, uniform_set, 0)
	for phase in 2:
		var constants := _push_constants(
			width,
			height,
			page_count,
			int(packed.splat_count),
			int(packed.pair_count),
			int(packed.maximum_pairs_per_tile),
			phase,
			0
		)
		rd.compute_list_set_push_constant(
			compute_list,
			constants,
			constants.size()
		)
		rd.compute_list_dispatch(
			compute_list,
			ceili(float(width) / float(TILE_SIZE)),
			ceili(float(height) / float(TILE_SIZE)),
			1
		)
		rd.compute_list_add_barrier(compute_list)
	rd.compute_list_end()
	rd.capture_timestamp(marker + "_end")
	rd.submit()
	rd.sync()
	var wall_usec := Time.get_ticks_usec() - wall_begin
	var result_stats := rd.buffer_get_data(buffers[4])
	var stats := {
		"denied_flags": result_stats.decode_u32(0),
		"required_max": result_stats.decode_u32(4),
		"comparisons": result_stats.decode_u32(8),
		"writes": result_stats.decode_u32(12),
	}
	var expected_writes := width * height
	var accepted := (
		int(stats.denied_flags) == 0
		and int(stats.required_max)
			== int(packed.maximum_pairs_per_tile)
		and int(stats.writes) == expected_writes
	)
	var gpu_usec := _timestamp_delta_usec(
		rd,
		marker + "_begin",
		marker + "_end"
	)
	_free_rids(rd, [uniform_set] + buffers)
	return {
		"accepted": accepted,
		"dispatches": 2,
		"host_readbacks_between_dispatches": 0,
		"terminal_syncs": 1,
		"terminal_readbacks": 1,
		"gpu_usec": gpu_usec,
		"cpu_submit_and_terminal_wait_usec": wall_usec,
		"stats": stats,
		"expected_writes": expected_writes,
	}

func _run_motion_queue(
	rd: RenderingDevice,
	shader: RID,
	pipeline: RID,
	fixture: Dictionary,
	frames: int
) -> Dictionary:
	var packed := _pack_fixture(fixture)
	var pixel_count := int(fixture.width) * int(fixture.height)
	var output_bytes := PackedByteArray()
	output_bytes.resize(pixel_count * OUTPUT_BYTES)
	output_bytes.fill(0)
	var stats_bytes := PackedByteArray()
	stats_bytes.resize(STATS_BYTES)
	stats_bytes.fill(0)
	var buffers: Array[RID] = [
		rd.storage_buffer_create(packed.splats.size(), packed.splats),
		rd.storage_buffer_create(packed.pairs.size(), packed.pairs),
		rd.storage_buffer_create(packed.ranges.size(), packed.ranges),
		rd.storage_buffer_create(output_bytes.size(), output_bytes),
		rd.storage_buffer_create(stats_bytes.size(), stats_bytes)
	]
	for buffer: RID in buffers:
		if not buffer.is_valid():
			_fail("GDGS_PAGE_TILE_MERGE_MOTION_BUFFER_MISSING")
			_free_rids(rd, buffers)
			return {"accepted": false}
	var uniforms: Array[RDUniform] = []
	for binding in buffers.size():
		var uniform := RDUniform.new()
		uniform.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
		uniform.binding = binding
		uniform.add_id(buffers[binding])
		uniforms.push_back(uniform)
	var uniform_set := rd.uniform_set_create(uniforms, shader, 0)
	if not uniform_set.is_valid():
		_fail("GDGS_PAGE_TILE_MERGE_MOTION_UNIFORM_SET_MISSING")
		_free_rids(rd, buffers)
		return {"accepted": false}

	var marker_root := "gdgs_page_tile_motion_%d" % Time.get_ticks_usec()
	var marker_pairs: Array[PackedStringArray] = []
	var cpu_record_usec: Array[float] = []
	var queue_wall_begin := Time.get_ticks_usec()
	for frame in frames:
		var begin_name := "%s_%03d_begin" % [marker_root, frame]
		var end_name := "%s_%03d_end" % [marker_root, frame]
		marker_pairs.push_back(PackedStringArray([begin_name, end_name]))
		rd.capture_timestamp(begin_name)
		var record_begin := Time.get_ticks_usec()
		var compute_list := rd.compute_list_begin()
		rd.compute_list_bind_compute_pipeline(compute_list, pipeline)
		rd.compute_list_bind_uniform_set(compute_list, uniform_set, 0)
		for phase in 2:
			var constants := _push_constants(
				int(fixture.width),
				int(fixture.height),
				int(fixture.page_count),
				int(packed.splat_count),
				int(packed.pair_count),
				int(packed.max_pairs_per_tile),
				phase,
				frame
			)
			rd.compute_list_set_push_constant(
				compute_list,
				constants,
				constants.size()
			)
			rd.compute_list_dispatch(
				compute_list,
				ceili(float(fixture.width) / float(TILE_SIZE)),
				ceili(float(fixture.height) / float(TILE_SIZE)),
				1
			)
			rd.compute_list_add_barrier(compute_list)
		rd.compute_list_end()
		rd.capture_timestamp(end_name)
		cpu_record_usec.push_back(float(Time.get_ticks_usec() - record_begin))
	rd.submit()
	var queued_wall_usec := Time.get_ticks_usec() - queue_wall_begin
	var terminal_wait_begin := Time.get_ticks_usec()
	rd.sync()
	var terminal_wait_usec := Time.get_ticks_usec() - terminal_wait_begin

	var gpu_frame_usec: Array[float] = []
	for marker_pair: PackedStringArray in marker_pairs:
		var sample := _timestamp_delta_usec(rd, marker_pair[0], marker_pair[1])
		if sample >= 0.0:
			gpu_frame_usec.push_back(sample)
	var result_stats := rd.buffer_get_data(buffers[4])
	var stats := {
		"denied_flags": result_stats.decode_u32(0),
		"required_max": result_stats.decode_u32(4),
		"comparisons": result_stats.decode_u32(8),
		"writes": result_stats.decode_u32(12)
	}
	var expected_writes := pixel_count * frames
	var accepted := (
		int(stats.denied_flags) == 0
		and int(stats.writes) == expected_writes
		and gpu_frame_usec.size() == frames
	)
	_expect(accepted, "Compact merge synthetic motion queue failed")
	_free_rids(rd, [uniform_set] + buffers)
	return {
		"accepted": accepted,
		"kind": "synthetic cross-page depth-order perturbation; not camera projection",
		"frames": frames,
		"submissions": 1,
		"command_lists": frames,
		"dispatches_per_frame": 2,
		"syncs_before_terminal_wait": 0,
		"host_readbacks_before_terminal_wait": 0,
		"terminal_syncs": 1,
		"terminal_readbacks": 1,
		"queued_wall_usec": queued_wall_usec,
		"terminal_wait_usec": terminal_wait_usec,
		"cpu_record_usec": _percentiles(cpu_record_usec),
		"gpu_frame_usec": _percentiles(gpu_frame_usec),
		"stats": stats,
		"expected_writes": expected_writes
	}

func _run_benchmark(
	rd: RenderingDevice,
	shader: RID,
	pipeline: RID,
	fixture: Dictionary,
	iterations: int
) -> Dictionary:
	var packed := _pack_fixture(fixture)
	var dispatch := _dispatch(
		rd,
		shader,
		pipeline,
		fixture,
		packed,
		int(packed.max_pairs_per_tile),
		iterations
	)
	_expect(bool(dispatch.get("accepted", false)), "Compact merge benchmark was rejected")
	var gpu_total_usec := float(dispatch.get("gpu_total_usec", -1.0))
	_expect(gpu_total_usec >= 0.0, "Compact merge GPU timestamp was unavailable")
	var pixel_count := int(fixture.width) * int(fixture.height)
	var tile_count := int(packed.tile_count)
	var workspace := {
		"splat_bytes": int(packed.splat_count) * SPLAT_BYTES,
		"pair_bytes": int(packed.pair_count) * PAIR_BYTES,
		"page_tile_range_bytes": tile_count * int(fixture.page_count) * RANGE_BYTES,
		"output_bytes": pixel_count * OUTPUT_BYTES,
		"stats_bytes": STATS_BYTES
	}
	workspace["total_bytes"] = (
		int(workspace.splat_bytes)
		+ int(workspace.pair_bytes)
		+ int(workspace.page_tile_range_bytes)
		+ int(workspace.output_bytes)
		+ int(workspace.stats_bytes)
	)
	return {
		"width": fixture.width,
		"height": fixture.height,
		"pixel_count": pixel_count,
		"tile_count": tile_count,
		"page_count": fixture.page_count,
		"splats_per_page_per_tile": fixture.splats_per_page_per_tile,
		"splat_count": packed.splat_count,
		"pair_count": packed.pair_count,
		"pairs_per_splat": float(packed.pair_count) / float(packed.splat_count),
		"max_pairs_per_tile": packed.max_pairs_per_tile,
		"iterations": iterations,
		"dispatches_per_iteration": 2,
		"gpu_total_usec": gpu_total_usec,
		"gpu_usec_per_iteration": (
			gpu_total_usec / float(iterations) if gpu_total_usec >= 0.0 else -1.0
		),
		"cpu_submit_and_terminal_wait_usec": dispatch.get("wall_usec", -1),
		"stats": dispatch.get("stats", {}),
		"workspace_model": workspace,
		"limitations": [
			"Synthetic splats overlap one tile each, so pairs_per_splat is one.",
			"The lane-zero binary heap is a bounded spike implementation; cooperative subgroup selection remains a possible production optimization.",
			"Terminal sync and readback are probe-only."
		]
	}

func _dispatch(
	rd: RenderingDevice,
	shader: RID,
	pipeline: RID,
	fixture: Dictionary,
	packed: Dictionary,
	pair_capacity_per_tile: int,
	iterations: int,
	pair_count_override: int = -1
) -> Dictionary:
	var pixel_count := int(fixture.width) * int(fixture.height)
	var output_bytes := PackedByteArray()
	output_bytes.resize(pixel_count * OUTPUT_BYTES)
	for pixel in pixel_count:
		for component in 4:
			output_bytes.encode_float(pixel * OUTPUT_BYTES + component * 4, -1.0)
	var stats_bytes := PackedByteArray()
	stats_bytes.resize(STATS_BYTES)
	stats_bytes.fill(0)
	var buffers: Array[RID] = [
		rd.storage_buffer_create(packed.splats.size(), packed.splats),
		rd.storage_buffer_create(packed.pairs.size(), packed.pairs),
		rd.storage_buffer_create(packed.ranges.size(), packed.ranges),
		rd.storage_buffer_create(output_bytes.size(), output_bytes),
		rd.storage_buffer_create(stats_bytes.size(), stats_bytes)
	]
	for buffer: RID in buffers:
		if not buffer.is_valid():
			_fail("GDGS_PAGE_TILE_MERGE_BUFFER_MISSING")
			_free_rids(rd, buffers)
			return {"accepted": false, "stats": {}}
	var uniforms: Array[RDUniform] = []
	for binding in buffers.size():
		var uniform := RDUniform.new()
		uniform.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
		uniform.binding = binding
		uniform.add_id(buffers[binding])
		uniforms.push_back(uniform)
	var uniform_set := rd.uniform_set_create(uniforms, shader, 0)
	if not uniform_set.is_valid():
		_fail("GDGS_PAGE_TILE_MERGE_UNIFORM_SET_MISSING")
		_free_rids(rd, buffers)
		return {"accepted": false, "stats": {}}

	var declared_pair_count := (
		int(packed.pair_count)
		if pair_count_override < 0
		else pair_count_override
	)
	var marker := "gdgs_page_tile_merge_%d" % Time.get_ticks_usec()
	rd.capture_timestamp(marker + "_begin")
	var wall_begin := Time.get_ticks_usec()
	var compute_list := rd.compute_list_begin()
	rd.compute_list_bind_compute_pipeline(compute_list, pipeline)
	rd.compute_list_bind_uniform_set(compute_list, uniform_set, 0)
	for iteration in iterations:
		for phase in 2:
			var constants := _push_constants(
				int(fixture.width),
				int(fixture.height),
				int(fixture.page_count),
				int(packed.splat_count),
				declared_pair_count,
				pair_capacity_per_tile,
				phase,
				iteration
			)
			rd.compute_list_set_push_constant(
				compute_list,
				constants,
				constants.size()
			)
			rd.compute_list_dispatch(
				compute_list,
				ceili(float(fixture.width) / float(TILE_SIZE)),
				ceili(float(fixture.height) / float(TILE_SIZE)),
				1
			)
			rd.compute_list_add_barrier(compute_list)
	rd.compute_list_end()
	rd.capture_timestamp(marker + "_end")
	rd.submit()
	rd.sync()
	var wall_usec := Time.get_ticks_usec() - wall_begin
	var gpu_total_usec := _timestamp_delta_usec(
		rd,
		marker + "_begin",
		marker + "_end"
	)
	var result_bytes := rd.buffer_get_data(buffers[3])
	var result_stats := rd.buffer_get_data(buffers[4])
	var image: Array[Color] = []
	for pixel in pixel_count:
		var base := pixel * OUTPUT_BYTES
		image.push_back(Color(
			result_bytes.decode_float(base),
			result_bytes.decode_float(base + 4),
			result_bytes.decode_float(base + 8),
			result_bytes.decode_float(base + 12)
		))
	var stats := {
		"denied_flags": result_stats.decode_u32(0),
		"required_max": result_stats.decode_u32(4),
		"comparisons": result_stats.decode_u32(8),
		"writes": result_stats.decode_u32(12)
	}
	_free_rids(rd, [uniform_set] + buffers)
	return {
		"accepted": int(stats.denied_flags) == 0 and int(stats.writes) > 0,
		"image": image,
		"stats": stats,
		"gpu_total_usec": gpu_total_usec,
		"wall_usec": wall_usec
	}

func _pack_fixture(fixture: Dictionary) -> Dictionary:
	var splat_bytes := PackedByteArray()
	var splat_count := int(fixture.splats.size())
	splat_bytes.resize(splat_count * SPLAT_BYTES)
	for index in splat_count:
		var splat: Dictionary = fixture.splats[index]
		var base := index * SPLAT_BYTES
		var color: Color = splat.color
		var position: Vector2 = splat.position
		var conic: Vector3 = splat.conic
		splat_bytes.encode_float(base, color.r)
		splat_bytes.encode_float(base + 4, color.g)
		splat_bytes.encode_float(base + 8, color.b)
		splat_bytes.encode_float(base + 12, color.a)
		splat_bytes.encode_float(base + 16, position.x)
		splat_bytes.encode_float(base + 20, position.y)
		splat_bytes.encode_float(base + 24, conic.x)
		splat_bytes.encode_float(base + 28, conic.y)
		splat_bytes.encode_float(base + 32, conic.z)
		splat_bytes.encode_float(base + 36, float(splat.depth))
		splat_bytes.encode_float(base + 40, float(splat.page))
		splat_bytes.encode_float(base + 44, float(splat.sequence))

	var tile_grid_x := ceili(float(fixture.width) / float(TILE_SIZE))
	var tile_grid_y := ceili(float(fixture.height) / float(TILE_SIZE))
	var tile_count := tile_grid_x * tile_grid_y
	var range_words := PackedInt32Array()
	range_words.resize(tile_count * int(fixture.page_count) * 2)
	var pair_records: Array[Vector2i] = []
	var maximum := 0
	for tile in tile_count:
		var tile_total := 0
		for page in int(fixture.page_count):
			var indices: Array[int] = []
			for index in fixture.splats.size():
				var splat: Dictionary = fixture.splats[index]
				if int(splat.tile) == tile and int(splat.page) == page:
					indices.push_back(index)
			indices.sort_custom(func(left: int, right: int) -> bool:
				var left_splat: Dictionary = fixture.splats[left]
				var right_splat: Dictionary = fixture.splats[right]
				if float(left_splat.depth) != float(right_splat.depth):
					return float(left_splat.depth) < float(right_splat.depth)
				return int(left_splat.sequence) < int(right_splat.sequence)
			)
			var range_index := (tile * int(fixture.page_count) + page) * 2
			range_words[range_index] = pair_records.size()
			range_words[range_index + 1] = indices.size()
			tile_total += indices.size()
			for index in indices:
				pair_records.push_back(Vector2i(
					_float_bits(float(fixture.splats[index].depth)),
					index
				))
		maximum = maxi(maximum, tile_total)
	var pair_words := PackedInt32Array()
	pair_words.resize(pair_records.size() * 2)
	for index in pair_records.size():
		pair_words[index * 2] = pair_records[index].x
		pair_words[index * 2 + 1] = pair_records[index].y
	return {
		"splats": splat_bytes,
		"pairs": pair_words.to_byte_array(),
		"ranges": range_words.to_byte_array(),
		"splat_count": fixture.splats.size(),
		"pair_count": pair_records.size(),
		"tile_count": tile_count,
		"max_pairs_per_tile": maximum
	}

func _render_reference(fixture: Dictionary) -> Array[Color]:
	var order: Array[int] = []
	for index in fixture.splats.size():
		order.push_back(index)
	order.sort_custom(func(left: int, right: int) -> bool:
		var left_splat: Dictionary = fixture.splats[left]
		var right_splat: Dictionary = fixture.splats[right]
		if float(left_splat.depth) != float(right_splat.depth):
			return float(left_splat.depth) < float(right_splat.depth)
		if int(left_splat.page) != int(right_splat.page):
			return int(left_splat.page) < int(right_splat.page)
		return int(left_splat.sequence) < int(right_splat.sequence)
	)
	return _render_order(fixture, order)

func _render_page_depth(fixture: Dictionary) -> Array[Color]:
	var pages: Array[int] = []
	var intervals := {}
	for splat: Dictionary in fixture.splats:
		var page := int(splat.page)
		if not intervals.has(page):
			pages.push_back(page)
			intervals[page] = Vector2(float(splat.depth), float(splat.depth))
		else:
			var interval: Vector2 = intervals[page]
			interval.x = minf(interval.x, float(splat.depth))
			interval.y = maxf(interval.y, float(splat.depth))
			intervals[page] = interval
	pages.sort_custom(func(left: int, right: int) -> bool:
		var left_interval: Vector2 = intervals[left]
		var right_interval: Vector2 = intervals[right]
		var left_center := 0.5 * (left_interval.x + left_interval.y)
		var right_center := 0.5 * (right_interval.x + right_interval.y)
		return left_center < right_center if left_center != right_center else left < right
	)
	var order: Array[int] = []
	for page in pages:
		var local: Array[int] = []
		for index in fixture.splats.size():
			if int(fixture.splats[index].page) == page:
				local.push_back(index)
		local.sort_custom(func(left: int, right: int) -> bool:
			var left_splat: Dictionary = fixture.splats[left]
			var right_splat: Dictionary = fixture.splats[right]
			if float(left_splat.depth) != float(right_splat.depth):
				return float(left_splat.depth) < float(right_splat.depth)
			return int(left_splat.sequence) < int(right_splat.sequence)
		)
		order.append_array(local)
	return _render_order(fixture, order)

func _render_order(fixture: Dictionary, order: Array[int]) -> Array[Color]:
	var result: Array[Color] = []
	for y in int(fixture.height):
		for x in int(fixture.width):
			var accumulated := Color(0, 0, 0, 0)
			for index in order:
				var splat: Dictionary = fixture.splats[index]
				var offset: Vector2 = splat.position - Vector2(x, y)
				var conic: Vector3 = splat.conic
				var power := -0.5 * (
					conic.x * offset.x * offset.x
					+ conic.z * offset.y * offset.y
				) - conic.y * offset.x * offset.y
				if power > 0.0:
					continue
				var color: Color = splat.color
				var alpha := minf(0.99, color.a * exp(power))
				if alpha < 1.0 / 255.0:
					continue
				var remaining := 1.0 - accumulated.a
				accumulated.r += remaining * color.r * alpha
				accumulated.g += remaining * color.g * alpha
				accumulated.b += remaining * color.b * alpha
				accumulated.a += remaining * alpha
			result.push_back(accumulated)
	return result

func _compare_images(reference: Array[Color], candidate: Array) -> Dictionary:
	if reference.size() != candidate.size() or reference.is_empty():
		return {"rmse": INF, "max_abs": INF}
	var squared := 0.0
	var maximum := 0.0
	for index in reference.size():
		var expected := Vector4(
			reference[index].r,
			reference[index].g,
			reference[index].b,
			reference[index].a
		)
		var actual_color: Color = candidate[index]
		var actual := Vector4(
			actual_color.r,
			actual_color.g,
			actual_color.b,
			actual_color.a
		)
		for component in 4:
			var difference := actual[component] - expected[component]
			squared += difference * difference
			maximum = maxf(maximum, absf(difference))
	return {
		"rmse": sqrt(squared / float(reference.size() * 4)),
		"max_abs": maximum
	}

func _make_fixtures() -> Array[Dictionary]:
	return [
		_fixture("disjoint", [
			_splat(0, 0, 0.10, Color(1, 0, 0, 0.55), Vector2(0, 0)),
			_splat(0, 1, 0.20, Color(1, 0.8, 0, 0.25), Vector2(1, 0)),
			_splat(1, 2, 0.70, Color(0, 0.2, 1, 0.50), Vector2(0, 0)),
			_splat(1, 3, 0.80, Color(0, 1, 0.2, 0.20), Vector2(1, 0))
		]),
		_fixture("overlapping", [
			_splat(0, 0, 0.10, Color(1, 0, 0, 0.55), Vector2(0, 0)),
			_splat(0, 1, 0.90, Color(0, 0, 1, 0.55), Vector2(1, 0)),
			_splat(1, 2, 0.40, Color(0, 1, 0, 0.55), Vector2(0, 0)),
			_splat(1, 3, 0.50, Color(1, 1, 0, 0.40), Vector2(1, 0))
		]),
		_fixture("interpenetrating", [
			_splat(0, 0, 0.10, Color(1, 0, 0, 0.65), Vector2(0, 0)),
			_splat(0, 1, 0.80, Color(1, 0, 0, 0.65), Vector2(1, 0)),
			_splat(1, 2, 0.75, Color(0, 0, 1, 0.65), Vector2(0, 0)),
			_splat(1, 3, 0.12, Color(0, 0, 1, 0.65), Vector2(1, 0))
		])
	]

func _make_benchmark_fixture(width: int, height: int, page_count: int) -> Dictionary:
	var splats: Array[Dictionary] = []
	var tile_grid_x := ceili(float(width) / float(TILE_SIZE))
	var tile_grid_y := ceili(float(height) / float(TILE_SIZE))
	var sequence := 0
	for tile_y in tile_grid_y:
		for tile_x in tile_grid_x:
			var tile := tile_y * tile_grid_x + tile_x
			for page in page_count:
				for local in 2:
					var position := Vector2(
						mini(tile_x * TILE_SIZE + 5 + local * 5, width - 1),
						mini(tile_y * TILE_SIZE + 6 + local * 4, height - 1)
					)
					var depth := 0.05 + float(
						(page * 31 + local * 13 + tile) % 997
					) / 1100.0
					var color := Color(
						float((page * 37 + 11) % 255) / 255.0,
						float((page * 73 + 29) % 255) / 255.0,
						float((page * 19 + 101) % 255) / 255.0,
						0.12 + float(local) * 0.04
					)
					splats.push_back(_splat(
						page,
						sequence,
						depth,
						color,
						position,
						tile,
						Vector3(0.035, 0.0, 0.035)
					))
					sequence += 1
	return {
		"name": "benchmark",
		"width": width,
		"height": height,
		"page_count": page_count,
		"splats_per_page_per_tile": 2,
		"splats": splats
	}

func _fixture(name: String, splats: Array[Dictionary]) -> Dictionary:
	return {
		"name": name,
		"width": 2,
		"height": 1,
		"page_count": 2,
		"splats": splats
	}

func _splat(
	page: int,
	sequence: int,
	depth: float,
	color: Color,
	position: Vector2,
	tile: int = 0,
	conic: Vector3 = Vector3(18.0, 0.0, 18.0)
) -> Dictionary:
	return {
		"page": page,
		"sequence": sequence,
		"depth": depth,
		"color": color,
		"position": position,
		"tile": tile,
		"conic": conic
	}

func _push_constants(
	width: int,
	height: int,
	page_count: int,
	splat_count: int,
	pair_count: int,
	pair_capacity_per_tile: int,
	phase: int,
	motion_phase: int
) -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(32)
	bytes.fill(0)
	bytes.encode_u32(0, width)
	bytes.encode_u32(4, height)
	bytes.encode_u32(8, page_count)
	bytes.encode_u32(12, splat_count)
	bytes.encode_u32(16, pair_count)
	bytes.encode_u32(20, maxi(pair_capacity_per_tile, 0))
	bytes.encode_u32(24, phase)
	bytes.encode_u32(28, motion_phase)
	return bytes

func _float_bits(value: float) -> int:
	var bytes := PackedByteArray()
	bytes.resize(4)
	bytes.encode_float(0, value)
	return bytes.decode_u32(0)

func _timestamp_delta_usec(
	rd: RenderingDevice,
	begin_name: String,
	end_name: String
) -> float:
	var begin_nsec := -1
	var end_nsec := -1
	for index in rd.get_captured_timestamps_count():
		var name := rd.get_captured_timestamp_name(index)
		if name == begin_name:
			begin_nsec = rd.get_captured_timestamp_gpu_time(index)
		elif name == end_name:
			end_nsec = rd.get_captured_timestamp_gpu_time(index)
	return (
		float(end_nsec - begin_nsec) / 1000.0
		if begin_nsec >= 0 and end_nsec >= begin_nsec
		else -1.0
	)

func _percentiles(values: Array[float]) -> Dictionary:
	if values.is_empty():
		return {
			"count": 0,
			"p50": -1.0,
			"p95": -1.0,
			"p99": -1.0,
			"maximum": -1.0
		}
	var sorted := values.duplicate()
	sorted.sort()
	return {
		"count": sorted.size(),
		"p50": _percentile_pick(sorted, 0.50),
		"p95": _percentile_pick(sorted, 0.95),
		"p99": _percentile_pick(sorted, 0.99),
		"maximum": sorted.back()
	}

func _percentile_pick(sorted: Array[float], fraction: float) -> float:
	var index := clampi(
		int(ceili(fraction * float(sorted.size() - 1))),
		0,
		sorted.size() - 1
	)
	return sorted[index]

func _parse_options(arguments: PackedStringArray) -> Dictionary:
	var options := {}
	for argument in arguments:
		var value := String(argument)
		if not value.begins_with("--") or not value.contains("="):
			continue
		var separator := value.find("=")
		options[value.substr(2, separator - 2)] = value.substr(separator + 1)
	return options

func _expect(condition: bool, message: String) -> void:
	if not condition:
		_fail(message)

func _fail(message: String) -> void:
	_failures.push_back(message)
	push_error(message)

func _free_rids(rd: RenderingDevice, rids: Array) -> void:
	for value: Variant in rids:
		var rid: RID = value
		if rid.is_valid():
			rd.free_rid(rid)

func _finish(output_path: String, evidence: Dictionary) -> void:
	evidence["ok"] = _failures.is_empty()
	evidence["failures"] = _failures.duplicate()
	evidence["captured_at_utc"] = Time.get_datetime_string_from_system(true, true)
	DirAccess.make_dir_recursive_absolute(output_path.get_base_dir())
	var file := FileAccess.open(output_path, FileAccess.WRITE)
	if file == null:
		push_error("Unable to write compact merge report: %s" % output_path)
		quit(1)
		return
	file.store_string(JSON.stringify(evidence, "  "))
	file.close()
	print("[gdgs-page-tile-merge-spike] %s %s" % [
		"PASS" if _failures.is_empty() else "FAIL",
		output_path
	])
	quit(0 if _failures.is_empty() else 1)
