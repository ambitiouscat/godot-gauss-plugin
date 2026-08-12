extends SceneTree

const SHADER_PATH := "res://tests/gpu/shaders/gaussian_page_compositor_spike.glsl"
const MODE_PAGE_DEPTH := 0
const MODE_GLOBAL_MERGE := 1
const MODE_WEIGHTED_OIT := 2
const FRAGMENT_BYTES := 32
const RANGE_BYTES := 8
const OUTPUT_BYTES := 16
const STATS_BYTES := 16
const LOCAL_SIZE_X := 64
const DEFAULT_BENCHMARK_PIXELS := 16_384
const DEFAULT_BENCHMARK_PAGES := 8
const DEFAULT_BENCHMARK_ITERATIONS := 32
const EXACT_TOLERANCE := 1.0e-5

var _failures: Array[String] = []

func _initialize() -> void:
	call_deferred("_run")

func _run() -> void:
	var options := _parse_options(OS.get_cmdline_user_args())
	var output_path := String(options.get(
		"output",
		ProjectSettings.globalize_path(
			"res://tests/.artifacts/page-compositor-spike/report.json"
		)
	))
	var benchmark_pixels := maxi(
		int(options.get("benchmark_pixels", DEFAULT_BENCHMARK_PIXELS)),
		1
	)
	var benchmark_pages := clampi(
		int(options.get("benchmark_pages", DEFAULT_BENCHMARK_PAGES)),
		1,
		32
	)
	var benchmark_iterations := maxi(
		int(options.get("benchmark_iterations", DEFAULT_BENCHMARK_ITERATIONS)),
		1
	)

	var rd: RenderingDevice = RenderingServer.create_local_rendering_device()
	if rd == null:
		_fail("GDGS_COMPOSITOR_SPIKE_DEVICE_MISSING")
		_finish(output_path, {})
		return
	var shader_text := FileAccess.get_file_as_string(SHADER_PATH)
	if shader_text.is_empty():
		_fail("GDGS_COMPOSITOR_SPIKE_SHADER_MISSING")
		rd.free()
		_finish(output_path, {})
		return
	var shader_source := RDShaderSource.new()
	shader_source.source_compute = shader_text.replace("#[compute]", "").strip_edges()
	var spirv: RDShaderSPIRV = rd.shader_compile_spirv_from_source(shader_source)
	var compile_error := spirv.get_stage_compile_error(RenderingDevice.SHADER_STAGE_COMPUTE)
	if not compile_error.is_empty():
		_fail("GDGS_COMPOSITOR_SPIKE_SHADER_COMPILE: %s" % compile_error)
		rd.free()
		_finish(output_path, {})
		return
	var shader := rd.shader_create_from_spirv(spirv, "GDGS page compositor spike")
	var pipeline := rd.compute_pipeline_create(shader)
	if not shader.is_valid() or not pipeline.is_valid():
		_fail("GDGS_COMPOSITOR_SPIKE_PIPELINE_MISSING")
		_free_rids(rd, [pipeline, shader])
		rd.free()
		_finish(output_path, {})
		return

	var fixture_reports: Array[Dictionary] = []
	for fixture: Dictionary in _make_fixtures():
		fixture_reports.push_back(_run_fixture(rd, shader, pipeline, fixture))

	var benchmark_fixture := _make_benchmark_fixture(
		benchmark_pixels,
		benchmark_pages
	)
	var benchmark := _run_benchmark(
		rd,
		shader,
		pipeline,
		benchmark_fixture,
		benchmark_iterations
	)

	_free_rids(rd, [pipeline, shader])
	rd.free()
	var evidence := {
		"schema": "gdspatial-gaussian-page-compositor-gpu-spike-v1",
		"rendering_driver": RenderingServer.get_current_rendering_driver_name(),
		"rendering_method": RenderingServer.get_current_rendering_method(),
		"shader": {
			"path": SHADER_PATH,
			"sha256": FileAccess.get_sha256(SHADER_PATH)
		},
		"fixtures": fixture_reports,
		"benchmark": benchmark,
		"production_blocking_readback_proven": false,
		"readback_scope": "terminal spike evidence only; no readback occurs between benchmark dispatches",
		"candidate": "bounded_global_merge_requires_render-path_integration"
	}
	_finish(output_path, evidence)

func _run_fixture(
	rd: RenderingDevice,
	shader: RID,
	pipeline: RID,
	fixture: Dictionary
) -> Dictionary:
	var reference := _render_reference(fixture)
	var page_depth_cpu := _render_page_depth_cpu(fixture)
	var weighted_oit_cpu := _render_weighted_oit_cpu(fixture)
	var mode_reports := {}
	for mode in [MODE_PAGE_DEPTH, MODE_GLOBAL_MERGE, MODE_WEIGHTED_OIT]:
		var dispatch := _dispatch(
			rd,
			shader,
			pipeline,
			fixture,
			mode,
			int(fixture.get("max_fragments_per_pixel", 0)),
			1
		)
		var expected: Array[Color] = reference
		if mode == MODE_PAGE_DEPTH:
			expected = page_depth_cpu
		elif mode == MODE_WEIGHTED_OIT:
			expected = weighted_oit_cpu
		var implementation_error := _compare_images(
			expected,
			dispatch.get("image", [])
		)
		var reference_error := _compare_images(
			reference,
			dispatch.get("image", [])
		)
		_expect(
			bool(dispatch.get("accepted", false)),
			"%s mode %d was rejected" % [fixture.get("name", ""), mode]
		)
		_expect(
			float(implementation_error.get("max_abs", INF)) <= EXACT_TOLERANCE,
			"%s mode %d diverged from its CPU oracle" % [fixture.get("name", ""), mode]
		)
		mode_reports[_mode_name(mode)] = {
			"implementation_error": implementation_error,
			"reference_error": reference_error,
			"stats": dispatch.get("stats", {})
		}

	var denied := _dispatch(
		rd,
		shader,
		pipeline,
		fixture,
		MODE_GLOBAL_MERGE,
		int(fixture.get("max_fragments_per_pixel", 0)) - 1,
		1
	)
	_expect(
		not bool(denied.get("accepted", true)),
		"%s capacity denial was accepted" % fixture.get("name", "")
	)
	_expect(
		int(denied.get("stats", {}).get("writes", -1)) == 0,
		"%s capacity denial wrote a partial image" % fixture.get("name", "")
	)
	return {
		"name": fixture.get("name", ""),
		"pixel_count": fixture.get("pixel_count", 0),
		"page_count": fixture.get("page_count", 0),
		"modes": mode_reports,
		"capacity_denial": denied.get("stats", {})
	}

func _run_benchmark(
	rd: RenderingDevice,
	shader: RID,
	pipeline: RID,
	fixture: Dictionary,
	iterations: int
) -> Dictionary:
	var dispatch := _dispatch(
		rd,
		shader,
		pipeline,
		fixture,
		MODE_GLOBAL_MERGE,
		int(fixture.get("max_fragments_per_pixel", 0)),
		iterations
	)
	_expect(bool(dispatch.get("accepted", false)), "GPU merge benchmark was rejected")
	var gpu_total_usec := float(dispatch.get("gpu_total_usec", -1.0))
	_expect(gpu_total_usec >= 0.0, "GPU merge benchmark timestamp was unavailable")
	var pixel_count := int(fixture.get("pixel_count", 0))
	var fragment_count := int(fixture.get("fragments", []).size())
	return {
		"pixel_count": pixel_count,
		"page_count": fixture.get("page_count", 0),
		"fragments_per_pixel": fixture.get("max_fragments_per_pixel", 0),
		"fragment_count": fragment_count,
		"iterations": iterations,
		"dispatches_per_iteration": 2,
		"gpu_total_usec": gpu_total_usec,
		"gpu_usec_per_iteration": (
			gpu_total_usec / float(iterations) if gpu_total_usec >= 0.0 else -1.0
		),
		"cpu_submit_and_terminal_wait_usec": dispatch.get("wall_usec", -1),
		"stats": dispatch.get("stats", {}),
		"workspace_model": {
			"fragment_record_bytes": FRAGMENT_BYTES,
			"range_bytes": pixel_count * int(fixture.get("page_count", 0)) * RANGE_BYTES,
			"fragment_bytes": fragment_count * FRAGMENT_BYTES,
			"output_bytes": pixel_count * OUTPUT_BYTES,
			"stats_bytes": STATS_BYTES
		}
	}

func _dispatch(
	rd: RenderingDevice,
	shader: RID,
	pipeline: RID,
	fixture: Dictionary,
	mode: int,
	record_capacity: int,
	iterations: int
) -> Dictionary:
	var packed := _pack_fixture(fixture)
	var pixel_count := int(fixture.get("pixel_count", 0))
	var output_bytes := PackedByteArray()
	output_bytes.resize(pixel_count * OUTPUT_BYTES)
	for pixel in pixel_count:
		for component in 4:
			output_bytes.encode_float(pixel * OUTPUT_BYTES + component * 4, -1.0)
	var stats_bytes := PackedByteArray()
	stats_bytes.resize(STATS_BYTES)
	stats_bytes.fill(0)

	var buffers: Array[RID] = [
		rd.storage_buffer_create(packed.fragments.size(), packed.fragments),
		rd.storage_buffer_create(packed.ranges.size(), packed.ranges),
		rd.storage_buffer_create(packed.page_depths.size(), packed.page_depths),
		rd.storage_buffer_create(output_bytes.size(), output_bytes),
		rd.storage_buffer_create(stats_bytes.size(), stats_bytes)
	]
	for buffer: RID in buffers:
		if not buffer.is_valid():
			_fail("GDGS_COMPOSITOR_SPIKE_BUFFER_MISSING")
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
		_fail("GDGS_COMPOSITOR_SPIKE_UNIFORM_SET_MISSING")
		_free_rids(rd, buffers)
		return {"accepted": false, "stats": {}}

	var marker_prefix := "gdgs_page_merge_%d_%d" % [Time.get_ticks_usec(), mode]
	rd.capture_timestamp(marker_prefix + "_begin")
	var wall_begin := Time.get_ticks_usec()
	var compute_list := rd.compute_list_begin()
	rd.compute_list_bind_compute_pipeline(compute_list, pipeline)
	rd.compute_list_bind_uniform_set(compute_list, uniform_set, 0)
	for iteration in iterations:
		var admission_constants := _push_constants(
			pixel_count,
			int(fixture.get("page_count", 0)),
			record_capacity,
			mode,
			iteration,
			0
		)
		rd.compute_list_set_push_constant(
			compute_list,
			admission_constants,
			admission_constants.size()
		)
		rd.compute_list_dispatch(
			compute_list,
			ceili(float(pixel_count) / float(LOCAL_SIZE_X)),
			1,
			1
		)
		rd.compute_list_add_barrier(compute_list)
		var render_constants := _push_constants(
			pixel_count,
			int(fixture.get("page_count", 0)),
			record_capacity,
			mode,
			iteration,
			1
		)
		rd.compute_list_set_push_constant(
			compute_list,
			render_constants,
			render_constants.size()
		)
		rd.compute_list_dispatch(
			compute_list,
			ceili(float(pixel_count) / float(LOCAL_SIZE_X)),
			1,
			1
		)
		rd.compute_list_add_barrier(compute_list)
	rd.compute_list_end()
	rd.capture_timestamp(marker_prefix + "_end")
	rd.submit()
	rd.sync()
	var wall_usec := Time.get_ticks_usec() - wall_begin
	var gpu_total_usec := _timestamp_delta_usec(
		rd,
		marker_prefix + "_begin",
		marker_prefix + "_end"
	)
	var result_bytes := rd.buffer_get_data(buffers[3])
	var result_stats := rd.buffer_get_data(buffers[4])
	var image: Array[Color] = []
	for pixel in pixel_count:
		var base := pixel * OUTPUT_BYTES
		image.push_back(Color(
			result_bytes.decode_float(base + 0),
			result_bytes.decode_float(base + 4),
			result_bytes.decode_float(base + 8),
			result_bytes.decode_float(base + 12)
		))
	var stats := {
		"denied_flags": result_stats.decode_u32(0),
		"required_max": result_stats.decode_u32(4),
		"operations": result_stats.decode_u32(8),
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
	var fragments: Array[Dictionary] = fixture.get("fragments", []).duplicate(true)
	fragments.sort_custom(func(left: Dictionary, right: Dictionary) -> bool:
		if int(left.pixel) != int(right.pixel):
			return int(left.pixel) < int(right.pixel)
		if int(left.page) != int(right.page):
			return int(left.page) < int(right.page)
		if float(left.depth) != float(right.depth):
			return float(left.depth) < float(right.depth)
		return int(left.sequence) < int(right.sequence)
	)
	var fragment_bytes := PackedByteArray()
	fragment_bytes.resize(fragments.size() * FRAGMENT_BYTES)
	var pixel_count := int(fixture.get("pixel_count", 0))
	var page_count := int(fixture.get("page_count", 0))
	var range_words := PackedInt32Array()
	range_words.resize(pixel_count * page_count * 2)
	var depths: Array[Vector2] = []
	for _page in page_count:
		depths.push_back(Vector2(INF, -INF))
	for index in fragments.size():
		var fragment: Dictionary = fragments[index]
		var base := index * FRAGMENT_BYTES
		var color: Color = fragment.color
		fragment_bytes.encode_float(base + 0, color.r)
		fragment_bytes.encode_float(base + 4, color.g)
		fragment_bytes.encode_float(base + 8, color.b)
		fragment_bytes.encode_float(base + 12, color.a)
		fragment_bytes.encode_float(base + 16, float(fragment.depth))
		fragment_bytes.encode_u32(base + 20, int(fragment.page))
		fragment_bytes.encode_u32(base + 24, int(fragment.pixel))
		fragment_bytes.encode_u32(base + 28, int(fragment.sequence))
		var range_index := (int(fragment.pixel) * page_count + int(fragment.page)) * 2
		if range_words[range_index + 1] == 0:
			range_words[range_index] = index
		range_words[range_index + 1] += 1
		var interval := depths[int(fragment.page)]
		interval.x = minf(interval.x, float(fragment.depth))
		interval.y = maxf(interval.y, float(fragment.depth))
		depths[int(fragment.page)] = interval
	var depth_values := PackedFloat32Array()
	depth_values.resize(page_count * 2)
	for page in page_count:
		depth_values[page * 2] = depths[page].x
		depth_values[page * 2 + 1] = depths[page].y
	return {
		"fragments": fragment_bytes,
		"ranges": range_words.to_byte_array(),
		"page_depths": depth_values.to_byte_array()
	}

func _render_reference(fixture: Dictionary) -> Array[Color]:
	var result: Array[Color] = []
	for _pixel in int(fixture.pixel_count):
		result.push_back(Color(0, 0, 0, 0))
	for pixel in int(fixture.pixel_count):
		var fragments: Array[Dictionary] = []
		for fragment: Dictionary in fixture.fragments:
			if int(fragment.pixel) == pixel:
				fragments.push_back(fragment)
		fragments.sort_custom(_fragment_before)
		for fragment: Dictionary in fragments:
			result[pixel] = _over(result[pixel], fragment.color)
	return result

func _render_page_depth_cpu(fixture: Dictionary) -> Array[Color]:
	var pages: Array[int] = []
	var intervals: Dictionary = {}
	for fragment: Dictionary in fixture.fragments:
		var page := int(fragment.page)
		if not intervals.has(page):
			pages.push_back(page)
			intervals[page] = Vector2(float(fragment.depth), float(fragment.depth))
		else:
			var interval: Vector2 = intervals[page]
			interval.x = minf(interval.x, float(fragment.depth))
			interval.y = maxf(interval.y, float(fragment.depth))
			intervals[page] = interval
	pages.sort_custom(func(left: int, right: int) -> bool:
		var left_interval: Vector2 = intervals[left]
		var right_interval: Vector2 = intervals[right]
		var left_center := 0.5 * (left_interval.x + left_interval.y)
		var right_center := 0.5 * (right_interval.x + right_interval.y)
		return left_center < right_center if left_center != right_center else left < right
	)
	var result: Array[Color] = []
	for _pixel in int(fixture.pixel_count):
		result.push_back(Color(0, 0, 0, 0))
	for page in pages:
		for pixel in int(fixture.pixel_count):
			var local: Array[Dictionary] = []
			for fragment: Dictionary in fixture.fragments:
				if int(fragment.page) == page and int(fragment.pixel) == pixel:
					local.push_back(fragment)
			local.sort_custom(_fragment_before)
			var local_color := Color(0, 0, 0, 0)
			for fragment: Dictionary in local:
				local_color = _over(local_color, fragment.color)
			if local_color.a > 1.0e-12:
				local_color.r /= local_color.a
				local_color.g /= local_color.a
				local_color.b /= local_color.a
			result[pixel] = _over(result[pixel], local_color)
	return result

func _render_weighted_oit_cpu(fixture: Dictionary) -> Array[Color]:
	var result: Array[Color] = []
	for pixel in int(fixture.pixel_count):
		var weighted := Vector4(0, 0, 0, 0)
		var revealage := 1.0
		for fragment: Dictionary in fixture.fragments:
			if int(fragment.pixel) != pixel:
				continue
			var color: Color = fragment.color
			var alpha := clampf(color.a, 0.0, 1.0)
			var weight := clampf(alpha * 8.0 + 0.01, 0.01, 8.0)
			weighted.x += color.r * alpha * weight
			weighted.y += color.g * alpha * weight
			weighted.z += color.b * alpha * weight
			weighted.w += alpha * weight
			revealage *= 1.0 - alpha
		var alpha := 1.0 - revealage
		result.push_back(
			Color(weighted.x / weighted.w * alpha, weighted.y / weighted.w * alpha, weighted.z / weighted.w * alpha, alpha)
			if weighted.w > 1.0e-7 else Color(0, 0, 0, 0)
		)
	return result

func _over(accumulated: Color, straight: Color) -> Color:
	var alpha := clampf(straight.a, 0.0, 1.0)
	var remaining := 1.0 - accumulated.a
	return Color(
		accumulated.r + remaining * straight.r * alpha,
		accumulated.g + remaining * straight.g * alpha,
		accumulated.b + remaining * straight.b * alpha,
		accumulated.a + remaining * alpha
	)

func _fragment_before(left: Dictionary, right: Dictionary) -> bool:
	if float(left.depth) != float(right.depth):
		return float(left.depth) < float(right.depth)
	if int(left.page) != int(right.page):
		return int(left.page) < int(right.page)
	return int(left.sequence) < int(right.sequence)

func _compare_images(reference: Array[Color], candidate: Array) -> Dictionary:
	if reference.size() != candidate.size() or reference.is_empty():
		return {"rmse": INF, "max_abs": INF}
	var squared := 0.0
	var maximum := 0.0
	for index in reference.size():
		var expected := Vector4(reference[index].r, reference[index].g, reference[index].b, reference[index].a)
		var actual_color: Color = candidate[index]
		var actual := Vector4(actual_color.r, actual_color.g, actual_color.b, actual_color.a)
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
			_fragment(0, 0, 0, 0.10, Color(1, 0, 0, 0.55)),
			_fragment(0, 0, 1, 0.20, Color(1, 0.8, 0, 0.25)),
			_fragment(1, 0, 2, 0.70, Color(0, 0.2, 1, 0.50)),
			_fragment(1, 0, 3, 0.80, Color(0, 1, 0.2, 0.20)),
			_fragment(0, 1, 4, 0.12, Color(1, 0.1, 0.1, 0.45)),
			_fragment(1, 1, 5, 0.74, Color(0.1, 0.1, 1, 0.65))
		]),
		_fixture("overlapping", [
			_fragment(0, 0, 0, 0.10, Color(1, 0, 0, 0.55)),
			_fragment(0, 0, 1, 0.90, Color(0, 0, 1, 0.55)),
			_fragment(1, 0, 2, 0.40, Color(0, 1, 0, 0.55)),
			_fragment(1, 0, 3, 0.50, Color(1, 1, 0, 0.40)),
			_fragment(0, 1, 4, 0.12, Color(1, 0.2, 0, 0.60)),
			_fragment(0, 1, 5, 0.88, Color(0, 0.2, 1, 0.45)),
			_fragment(1, 1, 6, 0.42, Color(0, 1, 0.2, 0.50)),
			_fragment(1, 1, 7, 0.52, Color(1, 1, 0.2, 0.35))
		]),
		_fixture("interpenetrating", [
			_fragment(0, 0, 0, 0.10, Color(1, 0, 0, 0.65)),
			_fragment(1, 0, 1, 0.75, Color(0, 0, 1, 0.65)),
			_fragment(0, 1, 2, 0.80, Color(1, 0, 0, 0.65)),
			_fragment(1, 1, 3, 0.12, Color(0, 0, 1, 0.65))
		])
	]

func _make_benchmark_fixture(pixel_count: int, page_count: int) -> Dictionary:
	var fragments: Array[Dictionary] = []
	var sequence := 0
	for pixel in pixel_count:
		for page in page_count:
			for local in 2:
				var depth := 0.05 + float((page * 31 + local * 13 + pixel) % 997) / 1100.0
				var color := Color(
					float((page * 37 + 11) % 255) / 255.0,
					float((page * 73 + 29) % 255) / 255.0,
					float((page * 19 + 101) % 255) / 255.0,
					0.12 + float(local) * 0.04
				)
				fragments.push_back(_fragment(page, pixel, sequence, depth, color))
				sequence += 1
	return _fixture("benchmark", fragments, pixel_count, page_count)

func _fixture(
	name: String,
	fragments: Array[Dictionary],
	pixel_count: int = 2,
	page_count: int = 2
) -> Dictionary:
	var counts := {}
	var maximum := 0
	for fragment: Dictionary in fragments:
		var pixel := int(fragment.pixel)
		counts[pixel] = int(counts.get(pixel, 0)) + 1
		maximum = maxi(maximum, int(counts[pixel]))
	return {
		"name": name,
		"pixel_count": pixel_count,
		"page_count": page_count,
		"max_fragments_per_pixel": maximum,
		"fragments": fragments
	}

func _fragment(
	page: int,
	pixel: int,
	sequence: int,
	depth: float,
	color: Color
) -> Dictionary:
	return {
		"page": page,
		"pixel": pixel,
		"sequence": sequence,
		"depth": depth,
		"color": color
	}

func _push_constants(
	pixel_count: int,
	page_count: int,
	record_capacity: int,
	mode: int,
	motion_phase: int,
	phase: int
) -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(32)
	bytes.fill(0)
	bytes.encode_u32(0, pixel_count)
	bytes.encode_u32(4, page_count)
	bytes.encode_u32(8, record_capacity)
	bytes.encode_u32(12, mode)
	bytes.encode_u32(16, motion_phase)
	bytes.encode_u32(20, phase)
	return bytes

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
	return float(end_nsec - begin_nsec) / 1000.0 if begin_nsec >= 0 and end_nsec >= begin_nsec else -1.0

func _mode_name(mode: int) -> String:
	match mode:
		MODE_PAGE_DEPTH:
			return "page_depth"
		MODE_GLOBAL_MERGE:
			return "bounded_global_merge"
		MODE_WEIGHTED_OIT:
			return "weighted_oit"
	return "unknown"

func _parse_options(arguments: PackedStringArray) -> Dictionary:
	var options := {}
	for argument in arguments:
		var text := String(argument)
		if not text.begins_with("--") or not text.contains("="):
			continue
		var separator := text.find("=")
		options[text.substr(2, separator - 2)] = text.substr(separator + 1)
	return options

func _expect(condition: bool, message: String) -> void:
	if not condition:
		_fail(message)

func _fail(message: String) -> void:
	_failures.push_back(message)
	push_error(message)

func _free_rids(rd: RenderingDevice, rids: Array) -> void:
	for rid_value: Variant in rids:
		var rid: RID = rid_value
		if rid.is_valid():
			rd.free_rid(rid)

func _finish(output_path: String, evidence: Dictionary) -> void:
	evidence["ok"] = _failures.is_empty()
	evidence["failures"] = _failures.duplicate()
	evidence["captured_at_utc"] = Time.get_datetime_string_from_system(true, true)
	DirAccess.make_dir_recursive_absolute(output_path.get_base_dir())
	var file := FileAccess.open(output_path, FileAccess.WRITE)
	if file == null:
		push_error("Unable to write compositor spike report: %s" % output_path)
		quit(1)
		return
	file.store_string(JSON.stringify(evidence, "  "))
	file.close()
	print("[gdgs-page-compositor-spike] %s %s" % ["PASS" if _failures.is_empty() else "FAIL", output_path])
	quit(0 if _failures.is_empty() else 1)
