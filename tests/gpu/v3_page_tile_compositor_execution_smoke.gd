extends SceneTree

## Real RenderingDevice execution smoke for the production page-tile compositor.
##
## This deliberately binds the production shader (rather than the historical
## spike shader), dispatches admission and rendering as separate submissions,
## and performs terminal readback only after the GPU work has completed.

const SHADER_PATH := "res://addons/gdgs/runtime/render/shaders/compute/gsplat_page_tile_kway.glsl"
const WIDTH := 16
const HEIGHT := 16
const PAGE_COUNT := 2
const SPLAT_BYTES := 64
const PAIR_BYTES := 8
const RANGE_BYTES := 8
const STREAM_BYTES := 8
const STATS_BYTES := 16
const TELEMETRY_BYTES := 128
const TARGET_TILE_SPLAT_BYTES := 16
const OCCLUSION_SUMMARY_BYTES := 16
const OCCLUSION_OPAQUE_THRESHOLD := 0.99
const SENTINEL_COLOR := Color(0.125, 0.25, 0.375, 0.5)
const SENTINEL_DEPTH := 123.0
const SENTINEL_TARGET_SPLAT := Vector4(99.0, 98.0, 97.0, 96.0)
const TEXTURE_USAGE_BITS := 0x18B
const RANGE_DENIAL_FLAG := 2

var _failures: Array[String] = []

func _initialize() -> void:
	call_deferred("_run")

func _run() -> void:
	var output_path := ProjectSettings.globalize_path(
		"res://tests/.artifacts/v3-page-tile-compositor-execution-smoke/report.json"
	)
	var rd: RenderingDevice = RenderingServer.create_local_rendering_device()
	if rd == null:
		_fail("GDGS_V3_PAGE_COMPOSITOR_DEVICE_MISSING")
		_finish(output_path, {})
		return
	var shader_text := FileAccess.get_file_as_string(SHADER_PATH)
	if shader_text.is_empty():
		_fail("GDGS_V3_PAGE_COMPOSITOR_SHADER_MISSING")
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
		_fail("GDGS_V3_PAGE_COMPOSITOR_SHADER_COMPILE: %s" % compile_error)
		rd.free()
		_finish(output_path, {})
		return
	var shader := rd.shader_create_from_spirv(spirv, "gdgs-v3-page-tile-compositor-smoke")
	var pipeline := rd.compute_pipeline_create(shader)
	if not shader.is_valid() or not pipeline.is_valid():
		_fail("GDGS_V3_PAGE_COMPOSITOR_PIPELINE_MISSING")
		_free_rids(rd, [pipeline, shader])
		rd.free()
		_finish(output_path, {})
		return

	var valid := _run_case(rd, shader, pipeline, false)
	var invalid := _run_case(rd, shader, pipeline, true)
	var enabled := _run_case(rd, shader, pipeline, false, true)
	_free_rids(rd, [pipeline, shader])
	rd.free()
	_finish(output_path, {
		"schema": "gdgs-v3-page-tile-compositor-execution-smoke-v1",
		"shader": {
			"path": SHADER_PATH,
			"sha256": FileAccess.get_sha256(SHADER_PATH)
		},
		"driver": RenderingServer.get_current_rendering_driver_name(),
		"method": RenderingServer.get_current_rendering_method(),
		"valid": valid,
		"invalid_range_denial": invalid,
		"enabled_occlusion": enabled,
		"dispatches": {
			"valid": ["admission", "render"],
			"invalid": ["admission", "render_fail_closed"]
		}
	})

func _run_case(
	rd: RenderingDevice,
	shader: RID,
	pipeline: RID,
	invalid_range: bool,
	occlusion_enabled: bool = false
) -> Dictionary:
	var splats := _make_splats(occlusion_enabled)
	var pairs := _make_pairs()
	var ranges := _make_ranges(invalid_range)
	var streams := _make_stream_info()
	var stats := PackedByteArray()
	stats.resize(STATS_BYTES)
	stats.fill(0)
	var telemetry := _make_telemetry()
	var color_bytes := _make_color_bytes(SENTINEL_COLOR)
	var depth_bytes := PackedByteArray()
	depth_bytes.resize(WIDTH * HEIGHT * 4)
	for pixel in WIDTH * HEIGHT:
		depth_bytes.encode_float(pixel * 4, SENTINEL_DEPTH)
	var target_bytes := PackedByteArray()
	target_bytes.resize(TARGET_TILE_SPLAT_BYTES)
	for component in 4:
		target_bytes.encode_float(component * 4, SENTINEL_TARGET_SPLAT[component])
	var occlusion_summary_bytes := PackedByteArray()
	occlusion_summary_bytes.resize(OCCLUSION_SUMMARY_BYTES)
	occlusion_summary_bytes.fill(0)

	var buffers: Array[RID] = [
		rd.storage_buffer_create(splats.size(), splats),
		rd.storage_buffer_create(pairs.size(), pairs),
		rd.storage_buffer_create(ranges.size(), ranges),
		rd.storage_buffer_create(streams.size(), streams),
		rd.storage_buffer_create(stats.size(), stats),
		rd.storage_buffer_create(telemetry.size(), telemetry),
		rd.storage_buffer_create(target_bytes.size(), target_bytes),
		rd.storage_buffer_create(
			occlusion_summary_bytes.size(),
			occlusion_summary_bytes
		)
	]
	var color_texture := _make_texture(
		rd,
		RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT,
		WIDTH,
		HEIGHT,
		color_bytes
	)
	var depth_texture := _make_texture(
		rd,
		RenderingDevice.DATA_FORMAT_R32_SFLOAT,
		WIDTH,
		HEIGHT,
		depth_bytes
	)
	for buffer: RID in buffers:
		if not buffer.is_valid():
			_fail("GDGS_V3_PAGE_COMPOSITOR_BUFFER_MISSING")
	if not color_texture.is_valid() or not depth_texture.is_valid():
		_fail("GDGS_V3_PAGE_COMPOSITOR_TEXTURE_MISSING")
	var uniforms: Array[RDUniform] = []
	for binding in 10:
		var uniform := RDUniform.new()
		uniform.binding = binding
		if binding == 4 or binding == 5:
			uniform.uniform_type = RenderingDevice.UNIFORM_TYPE_IMAGE
			uniform.add_id(color_texture if binding == 4 else depth_texture)
		else:
			uniform.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
			var buffer_index := binding
			if binding >= 6:
				buffer_index = binding - 2
			uniform.add_id(buffers[buffer_index])
		uniforms.push_back(uniform)
	var uniform_set := rd.uniform_set_create(uniforms, shader, 0)
	if not uniform_set.is_valid():
		_fail("GDGS_V3_PAGE_COMPOSITOR_UNIFORM_SET_MISSING")

	var admission_constants := _push_constants(
		0,
		OCCLUSION_OPAQUE_THRESHOLD if occlusion_enabled else 0.0,
		occlusion_enabled
	)
	_submit(rd, pipeline, uniform_set, admission_constants)
	var admission_stats_bytes := rd.buffer_get_data(buffers[4])
	var admission_stats := _decode_stats(admission_stats_bytes)
	if invalid_range:
		_expect(
			(int(admission_stats.get("denied", 0)) & RANGE_DENIAL_FLAG) != 0,
			"invalid range did not set compositor range denial"
		)
	else:
		_expect(int(admission_stats.get("denied", 0)) == 0, "valid admission was denied")
		_expect(int(admission_stats.get("required_max", 0)) == 4, "valid admission required_max mismatch")

	var render_constants := _push_constants(
		1,
		OCCLUSION_OPAQUE_THRESHOLD if occlusion_enabled else 0.0,
		occlusion_enabled
	)
	_submit(rd, pipeline, uniform_set, render_constants)
	var result_color := rd.texture_get_data(color_texture, 0)
	var result_depth := rd.texture_get_data(depth_texture, 0)
	var result_stats := _decode_stats(rd.buffer_get_data(buffers[4]))
	var result_telemetry := _decode_group_telemetry(rd.buffer_get_data(buffers[5]))
	var target_result := rd.buffer_get_data(buffers[6])
	var occlusion_summary_result := rd.buffer_get_data(buffers[7])
	var sample := _decode_center_color(result_color)
	var center_pixel := (HEIGHT / 2) * WIDTH + WIDTH / 2
	var depth_sample := (
		result_depth.decode_float(center_pixel * 4)
		if result_depth.size() >= WIDTH * HEIGHT * 4
		else SENTINEL_DEPTH
	)
	var target_sample := Vector4(
		target_result.decode_float(0),
		target_result.decode_float(4),
		target_result.decode_float(8),
		target_result.decode_float(12)
	) if target_result.size() >= 16 else SENTINEL_TARGET_SPLAT
	if invalid_range:
		_expect(_same_color(sample, SENTINEL_COLOR), "range denial modified color target")
		_expect(is_equal_approx(depth_sample, SENTINEL_DEPTH), "range denial modified depth target")
		_expect(target_sample == SENTINEL_TARGET_SPLAT, "range denial modified target tile witness")
	else:
		_expect(not _same_color(sample, SENTINEL_COLOR), "valid compositor left color target unchanged")
		_expect(is_finite(sample.r) and is_finite(sample.a) and sample.a > 0.0, "valid compositor output was empty/nonfinite")
		_expect(is_finite(depth_sample) and depth_sample < SENTINEL_DEPTH, "valid compositor depth output invalid")
		_expect(target_sample != SENTINEL_TARGET_SPLAT, "valid compositor target tile witness unchanged")
		_expect(int(result_stats.get("writes", 0)) == WIDTH * HEIGHT, "valid compositor write count mismatch")
		if occlusion_enabled:
			var summary_size_valid := occlusion_summary_result.size() == OCCLUSION_SUMMARY_BYTES
			_expect(summary_size_valid, "enabled occlusion summary cell size mismatch")
			var summary_depth_bits := occlusion_summary_result.decode_u32(0) if summary_size_valid else 0
			var summary_depth := _decode_float_bits(summary_depth_bits)
			var summary_valid := occlusion_summary_result.decode_u32(4) if summary_size_valid else 0
			var summary_flags := occlusion_summary_result.decode_u32(8) if summary_size_valid else 1
			var summary_reserved := occlusion_summary_result.decode_u32(12) if summary_size_valid else 1
			_expect(summary_valid == 1, "enabled occlusion summary cell was not valid")
			_expect(
				summary_flags == 0 and summary_reserved == 0,
				"enabled occlusion summary flags/reserved were nonzero"
			)
			_expect(
				is_finite(summary_depth) and summary_depth > 0.0,
				"enabled occlusion summary inflated depth was invalid"
			)
	_free_rids(rd, [uniform_set] + buffers + [color_texture, depth_texture])
	return {
		"invalid_range": invalid_range,
		"admission_stats": admission_stats,
		"render_stats": result_stats,
		"group_telemetry": result_telemetry,
		"center_color": [sample.r, sample.g, sample.b, sample.a],
		"center_depth": depth_sample,
		"target_tile_splat": [target_sample.x, target_sample.y, target_sample.z, target_sample.w],
		"occlusion_summary": [
			occlusion_summary_result.decode_u32(0),
			occlusion_summary_result.decode_u32(4),
			occlusion_summary_result.decode_u32(8),
			occlusion_summary_result.decode_u32(12)
		] if occlusion_summary_result.size() >= OCCLUSION_SUMMARY_BYTES else [],
		"output_bytes": result_color.size(),
		"depth_bytes": result_depth.size()
	}

func _submit(
	rd: RenderingDevice,
	pipeline: RID,
	uniform_set: RID,
	constants: PackedByteArray
) -> void:
	var compute_list := rd.compute_list_begin()
	rd.compute_list_bind_compute_pipeline(compute_list, pipeline)
	rd.compute_list_bind_uniform_set(compute_list, uniform_set, 0)
	rd.compute_list_set_push_constant(compute_list, constants, constants.size())
	rd.compute_list_dispatch(compute_list, 1, 1, 1)
	rd.compute_list_end()
	rd.submit()
	rd.sync()

func _make_splats(opaque: bool = false) -> PackedByteArray:
	var data := PackedByteArray()
	data.resize(4 * SPLAT_BYTES)
	if opaque:
		var depths := [0.20, 0.80, 0.40, 0.60]
		for index in 4:
			_write_splat(
				data,
				index,
				Vector2(7.5, 7.5),
				Vector4(1.0, 1.0, 1.0, 1.0),
				float(depths[index]),
				10 if index < 2 else 20
			)
			var base := index * SPLAT_BYTES
			data.encode_float(base + 16, 0.0)
			data.encode_float(base + 24, 0.0)
		return data
	_write_splat(data, 0, Vector2(7.5, 7.5), Vector4(1.0, 0.0, 0.0, 0.45), 0.20, 10)
	_write_splat(data, 1, Vector2(7.5, 7.5), Vector4(0.0, 1.0, 0.0, 0.35), 0.80, 10)
	_write_splat(data, 2, Vector2(7.5, 7.5), Vector4(0.0, 0.0, 1.0, 0.40), 0.40, 20)
	_write_splat(data, 3, Vector2(7.5, 7.5), Vector4(1.0, 1.0, 0.0, 0.20), 0.60, 20)
	return data

func _write_splat(
	data: PackedByteArray,
	index: int,
	position: Vector2,
	color: Vector4,
	depth: float,
	page_id: int
) -> void:
	var base := index * SPLAT_BYTES
	data.encode_float(base, position.x)
	data.encode_float(base + 4, position.y)
	data.encode_float(base + 8, position.x)
	data.encode_float(base + 12, position.y)
	data.encode_float(base + 16, 0.12)
	data.encode_float(base + 20, 0.0)
	data.encode_float(base + 24, 0.12)
	data.encode_float(base + 28, 0.0)
	for component in 4:
		data.encode_float(base + 32 + component * 4, color[component])
	data.encode_float(base + 48, depth)
	data.encode_float(base + 52, float(page_id))
	data.encode_float(base + 56, 0.0)
	data.encode_float(base + 60, 0.0)

func _make_pairs() -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(4 * PAIR_BYTES)
	var depths := [0.20, 0.80, 0.40, 0.60]
	for index in 4:
		bytes.encode_u32(index * PAIR_BYTES, _float_bits(float(depths[index])))
		bytes.encode_u32(index * PAIR_BYTES + 4, index)
	return bytes

func _make_ranges(invalid: bool) -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(PAGE_COUNT * RANGE_BYTES)
	bytes.encode_u32(0, 0)
	bytes.encode_u32(4, 2)
	bytes.encode_u32(8, 2 if not invalid else 999)
	bytes.encode_u32(12, 2)
	return bytes

func _make_stream_info() -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(PAGE_COUNT * STREAM_BYTES)
	bytes.encode_u32(0, 10)
	bytes.encode_u32(4, 0)
	bytes.encode_u32(8, 20)
	bytes.encode_u32(12, 2)
	return bytes

func _make_telemetry() -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(TELEMETRY_BYTES)
	bytes.fill(0)
	# Base telemetry fields: layout version, generation, resident/visible splats.
	bytes.encode_u32(0, 4)
	bytes.encode_u32(4, 1)
	bytes.encode_u32(8, 4)
	bytes.encode_u32(12, 4)
	# Group telemetry starts at byte 64.
	bytes.encode_u32(64, 1) # group layout version
	bytes.encode_u32(68, 1) # serial
	bytes.encode_u32(72, 1) # view generation
	bytes.encode_u32(76, PAGE_COUNT) # expected batches
	bytes.encode_u32(80, PAGE_COUNT) # count completed
	bytes.encode_u32(84, PAGE_COUNT) # full completed
	bytes.encode_u32(88, 1) # admitted/ready decision
	bytes.encode_u32(92, 0) # group flags
	bytes.encode_u32(96, 4) # requested low
	bytes.encode_u32(104, 4) # admitted low
	bytes.encode_u32(112, 4) # emitted low
	return bytes

func _make_color_bytes(color: Color) -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(WIDTH * HEIGHT * 8)
	for pixel in WIDTH * HEIGHT:
		for component in 4:
			bytes.encode_half(pixel * 8 + component * 2, color[component])
	return bytes

func _make_texture(
	rd: RenderingDevice,
	format: RenderingDevice.DataFormat,
	width: int,
	height: int,
	data: PackedByteArray
) -> RID:
	var texture_format := RDTextureFormat.new()
	texture_format.format = format
	texture_format.width = width
	texture_format.height = height
	texture_format.usage_bits = TEXTURE_USAGE_BITS
	return rd.texture_create(texture_format, RDTextureView.new(), [data])

func _push_constants(
	phase: int,
	occlusion_opaque_threshold: float = 0.0,
	occlusion_enabled: bool = false
) -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(32)
	bytes.fill(0)
	bytes.encode_u32(0, PAGE_COUNT)
	bytes.encode_u32(4, 4)
	bytes.encode_u32(8, 8192)
	bytes.encode_u32(12, phase)
	bytes.encode_float(16, 0.5)
	bytes.encode_u32(20, 0)
	bytes.encode_float(24, occlusion_opaque_threshold)
	bytes.encode_u32(28, 1 if occlusion_enabled else 0)
	return bytes

func _decode_stats(bytes: PackedByteArray) -> Dictionary:
	return {
		"denied": bytes.decode_u32(0) if bytes.size() >= 4 else 0xffffffff,
		"required_max": bytes.decode_u32(4) if bytes.size() >= 8 else 0,
		"comparisons": bytes.decode_u32(8) if bytes.size() >= 12 else 0,
		"writes": bytes.decode_u32(12) if bytes.size() >= 16 else 0
	}

func _decode_group_telemetry(bytes: PackedByteArray) -> Dictionary:
	return {
		"decision": bytes.decode_u32(88) if bytes.size() >= 92 else 0,
		"flags": bytes.decode_u32(92) if bytes.size() >= 96 else 0,
		"admitted_low": bytes.decode_u32(104) if bytes.size() >= 108 else 0,
		"emitted_low": bytes.decode_u32(112) if bytes.size() >= 116 else 0
	}

func _decode_center_color(bytes: PackedByteArray) -> Color:
	var pixel := (HEIGHT / 2) * WIDTH + WIDTH / 2
	var offset := pixel * 8
	return Color(
		bytes.decode_half(offset),
		bytes.decode_half(offset + 2),
		bytes.decode_half(offset + 4),
		bytes.decode_half(offset + 6)
	) if bytes.size() >= offset + 8 else SENTINEL_COLOR

func _same_color(left: Color, right: Color) -> bool:
	return (
		is_equal_approx(left.r, right.r)
		and is_equal_approx(left.g, right.g)
		and is_equal_approx(left.b, right.b)
		and is_equal_approx(left.a, right.a)
	)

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
		push_error("Unable to write page compositor execution report")
		quit(1)
		return
	file.store_string(JSON.stringify(evidence, "  "))
	file.close()
	print("[gdgs-v3-page-tile-compositor-execution-smoke] %s %s" % [
		"PASS" if _failures.is_empty() else "FAIL",
		output_path
	])
	quit(0 if _failures.is_empty() else 1)
