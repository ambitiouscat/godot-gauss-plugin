extends SceneTree

## Real RenderingDevice execution smoke for the v3 compact page camera radix.
## The production page upsweep/downsweep use the shared legacy spine, but
## store only (tile, ordered_depth) in a uvec2. All eight camera passes are
## recorded before the one terminal readback so this exercises the same
## ping-pong/barrier contract as the renderer.

const PAGE_RADIX_UPSWEEP_SHADER := (
	"res://addons/gdgs/runtime/render/shaders/compute/"
	+ "radix_sort_page_upsweep.glsl"
)
const PAGED_RADIX_SPINE_SHADER := (
	"res://addons/gdgs/runtime/render/shaders/compute/"
	+ "radix_sort_paged_spine.glsl"
)
const PAGE_RADIX_DOWNSWEEP_SHADER := (
	"res://addons/gdgs/runtime/render/shaders/compute/"
	+ "radix_sort_page_downsweep.glsl"
)

const RADIX := 256
const RADIX_PASSES := 16
const FIRST_CAMERA_PASS := 8
const PARTITION_SIZE := 4096
const FIXTURE_RECORD_COUNT := PARTITION_SIZE + 17
const KEY_RECORD_BYTES := 8
const VALUE_RECORD_BYTES := 4
const GUARD_RECORDS := 4

const KEY_GUARD_X := 0xa5a5_a5a5
const KEY_GUARD_Y := 0x5a5a_5a5a
const VALUE_GUARD := 0xf0f0_f0f0

var _failures: Array[String] = []

func _initialize() -> void:
	call_deferred("_run")

func _run() -> void:
	var records: Array = _records()
	var record_count := records.size()
	var slot_stride := record_count + GUARD_RECORDS
	var partition_count := int(
		(record_count + PARTITION_SIZE - 1) / PARTITION_SIZE
	)
	if record_count <= PARTITION_SIZE or partition_count != 2:
		_fail(
			"GDGS_V3_PAGE_RADIX_FIXTURE_INVALID",
			"fixture must contain 4096 + 17 records in exactly two partitions"
		)
		_finish()
		return

	var device: RenderingDevice = (
		RenderingServer.create_local_rendering_device()
	)
	if device == null:
		_fail(
			"GDGS_V3_PAGE_RADIX_DEVICE_MISSING",
			"RenderingDevice could not be created"
		)
		_finish()
		return

	var pipeline_specs: Array[Dictionary] = []
	for shader_path: String in [
		PAGE_RADIX_UPSWEEP_SHADER,
		PAGED_RADIX_SPINE_SHADER,
		PAGE_RADIX_DOWNSWEEP_SHADER
	]:
		var pipeline_spec := _load_pipeline(device, shader_path)
		if pipeline_spec.is_empty():
			_cleanup(device, pipeline_specs, [], [])
			device.free()
			_finish()
			return
		pipeline_specs.push_back(pipeline_spec)

	var histogram_bytes := PackedByteArray()
	histogram_bytes.resize(
		4
		+ RADIX_PASSES * RADIX * 4
		+ partition_count * RADIX * 4
	)
	histogram_bytes.fill(0)
	# The production admission pass atomically writes the admitted pair count
	# into this first word before the radix sequence begins.
	histogram_bytes.encode_u32(0, record_count)
	var key_bytes := _make_key_bytes(records, slot_stride)
	var value_bytes := _make_value_bytes(records, slot_stride)
	var histogram_buffer := device.storage_buffer_create(
		histogram_bytes.size(),
		histogram_bytes
	)
	var key_buffer := device.storage_buffer_create(
		key_bytes.size(),
		key_bytes
	)
	var value_buffer := device.storage_buffer_create(
		value_bytes.size(),
		value_bytes
	)
	var buffers: Array = [
		histogram_buffer,
		key_buffer,
		value_buffer
	]
	for buffer: RID in buffers:
		if not buffer.is_valid():
			_fail(
				"GDGS_V3_PAGE_RADIX_BUFFER_CREATE_FAILED",
				"storage buffer allocation returned an invalid RID"
			)
			_cleanup(device, pipeline_specs, [], buffers)
			device.free()
			_finish()
			return

	var upsweep_set := _create_uniform_set(
		device,
		pipeline_specs[0]["shader"],
		[histogram_buffer, key_buffer]
	)
	var spine_set := _create_uniform_set(
		device,
		pipeline_specs[1]["shader"],
		[histogram_buffer]
	)
	var downsweep_set := _create_uniform_set(
		device,
		pipeline_specs[2]["shader"],
		[histogram_buffer, key_buffer, value_buffer]
	)
	var uniform_sets: Array = [upsweep_set, spine_set, downsweep_set]
	for uniform_set: RID in uniform_sets:
		if not uniform_set.is_valid():
			_fail(
				"GDGS_V3_PAGE_RADIX_DESCRIPTOR_SET_FAILED",
				"radix shader uniform set allocation returned an invalid RID"
			)
			_cleanup(device, pipeline_specs, uniform_sets, buffers)
			device.free()
			_finish()
			return

	var compute_list := device.compute_list_begin()
	for radix_pass in range(FIRST_CAMERA_PASS, RADIX_PASSES):
		var slot_index := radix_pass & 1
		var in_offset := slot_stride * slot_index
		var out_offset := slot_stride * (1 - slot_index)
		var push_constants := _push_constants(
			radix_pass,
			in_offset,
			out_offset
		)

		device.compute_list_bind_compute_pipeline(
			compute_list,
			pipeline_specs[0]["pipeline"]
		)
		device.compute_list_bind_uniform_set(
			compute_list,
			upsweep_set,
			0
		)
		device.compute_list_set_push_constant(
			compute_list,
			push_constants,
			push_constants.size()
		)
		device.compute_list_dispatch(
			compute_list,
			partition_count,
			1,
			1
		)
		device.compute_list_add_barrier(compute_list)

		device.compute_list_bind_compute_pipeline(
			compute_list,
			pipeline_specs[1]["pipeline"]
		)
		device.compute_list_bind_uniform_set(
			compute_list,
			spine_set,
			0
		)
		device.compute_list_set_push_constant(
			compute_list,
			push_constants,
			push_constants.size()
		)
		device.compute_list_dispatch(
			compute_list,
			RADIX,
			1,
			1
		)
		device.compute_list_add_barrier(compute_list)

		device.compute_list_bind_compute_pipeline(
			compute_list,
			pipeline_specs[2]["pipeline"]
		)
		device.compute_list_bind_uniform_set(
			compute_list,
			downsweep_set,
			0
		)
		device.compute_list_set_push_constant(
			compute_list,
			push_constants,
			push_constants.size()
		)
		device.compute_list_dispatch(
			compute_list,
			partition_count,
			1,
			1
		)
		device.compute_list_add_barrier(compute_list)
	device.compute_list_end()
	device.submit()
	device.sync()

	# Terminal-only readback: no intermediate key/value observation can mask a
	# broken pass-to-pass barrier or ping-pong offset.
	var sorted_key_bytes: PackedByteArray = device.buffer_get_data(
		key_buffer
	)
	var sorted_value_bytes: PackedByteArray = device.buffer_get_data(
		value_buffer
	)
	_validate_sorted_output(
		records,
		sorted_key_bytes,
		sorted_value_bytes,
		slot_stride
	)
	_cleanup(device, pipeline_specs, uniform_sets, buffers)
	device.free()
	_finish()

func _load_pipeline(
	device: RenderingDevice,
	shader_path: String
) -> Dictionary:
	var shader_text := FileAccess.get_file_as_string(shader_path)
	if shader_text.is_empty():
		_fail(
			"GDGS_V3_PAGE_RADIX_SHADER_MISSING",
			shader_path
		)
		return {}
	var source := RDShaderSource.new()
	source.source_compute = shader_text.replace(
		"#[compute]",
		""
	).strip_edges()
	var spirv: RDShaderSPIRV = (
		device.shader_compile_spirv_from_source(source)
	)
	var compile_error := spirv.get_stage_compile_error(
		RenderingDevice.SHADER_STAGE_COMPUTE
	)
	if not compile_error.is_empty():
		_fail(
			"GDGS_V3_PAGE_RADIX_SHADER_COMPILE_FAILED",
			"%s: %s" % [shader_path, compile_error]
		)
		return {}
	var shader := device.shader_create_from_spirv(
		spirv,
		shader_path.get_file()
	)
	if not shader.is_valid():
		_fail(
			"GDGS_V3_PAGE_RADIX_SHADER_CREATE_FAILED",
			shader_path
		)
		return {}
	var pipeline := device.compute_pipeline_create(shader)
	if not pipeline.is_valid():
		device.free_rid(shader)
		_fail(
			"GDGS_V3_PAGE_RADIX_PIPELINE_CREATE_FAILED",
			shader_path
		)
		return {}
	return {"shader": shader, "pipeline": pipeline}

func _create_uniform_set(
	device: RenderingDevice,
	shader: RID,
	buffers: Array
) -> RID:
	var uniforms: Array[RDUniform] = []
	for binding in buffers.size():
		var uniform := RDUniform.new()
		uniform.binding = binding
		uniform.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
		uniform.add_id(buffers[binding])
		uniforms.push_back(uniform)
	return device.uniform_set_create(uniforms, shader, 0)

func _push_constants(
	radix_pass: int,
	in_offset: int,
	out_offset: int
) -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(16)
	bytes.fill(0)
	bytes.encode_s32(0, radix_pass)
	bytes.encode_u32(4, in_offset)
	bytes.encode_u32(8, out_offset)
	return bytes

func _records() -> Array:
	var records: Array = []
	for ordinal in FIXTURE_RECORD_COUNT:
		var tile := int(
			((ordinal * 0x9e37_79b9) ^ (ordinal >> 3))
			& 0x0fff_ffff
		)
		var depth := int(
			((ordinal * 0x7f4a_7c15) ^ (ordinal * 17))
			& 0x0fff_ffff
		)
		records.push_back({
			"tile": tile,
			"depth": depth,
			"value": 100_000 + ordinal,
			"ordinal": ordinal
		})

	# Explicit extrema ensure both ends of the unsigned key domain are tested.
	records[0] = {
		"tile": 0x0000_0000,
		"depth": 0x0000_0000,
		"value": 100_000,
		"ordinal": 0
	}
	records[1] = {
		"tile": 0xffff_ffff,
		"depth": 0xffff_ffff,
		"value": 100_001,
		"ordinal": 1
	}

	# This key straddles the 4096-element partition boundary. The ordinal is
	# the final oracle field so a correct stable radix keeps these values in
	# original order even though the records are processed by separate groups.
	for ordinal in [4094, 4095, 4096, 4100]:
		records[ordinal] = {
			"tile": 0x0000_1234,
			"depth": 0x0000_5678,
			"value": 100_000 + ordinal,
			"ordinal": ordinal
		}
	return records

func _make_key_bytes(records: Array, slot_stride: int) -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(2 * slot_stride * KEY_RECORD_BYTES)
	for slot in 2:
		for index in slot_stride:
			var offset := (
				slot * slot_stride + index
			) * KEY_RECORD_BYTES
			bytes.encode_u32(offset, KEY_GUARD_X)
			bytes.encode_u32(offset + 4, KEY_GUARD_Y)
	for index in records.size():
		var offset := index * KEY_RECORD_BYTES
		bytes.encode_u32(offset, int(records[index]["tile"]))
		bytes.encode_u32(
			offset + 4,
			int(records[index]["depth"])
		)
	return bytes

func _make_value_bytes(records: Array, slot_stride: int) -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(2 * slot_stride * VALUE_RECORD_BYTES)
	for index in range(int(bytes.size() / VALUE_RECORD_BYTES)):
		bytes.encode_u32(index * VALUE_RECORD_BYTES, VALUE_GUARD)
	for index in records.size():
		bytes.encode_u32(
			index * VALUE_RECORD_BYTES,
			int(records[index]["value"])
		)
	return bytes

func _validate_sorted_output(
	records: Array,
	key_bytes: PackedByteArray,
	value_bytes: PackedByteArray,
	slot_stride: int
) -> void:
	var expected := _expected_sorted(records)
	var expected_key_bytes := expected.size() * KEY_RECORD_BYTES
	var expected_value_bytes := expected.size() * VALUE_RECORD_BYTES
	if (
		key_bytes.size() < expected_key_bytes
		or value_bytes.size() < expected_value_bytes
	):
		_fail(
			"GDGS_V3_PAGE_RADIX_READBACK_SHORT",
			"terminal key/value readback is shorter than the output fixture"
		)
		return
	for index in expected.size():
		var key_offset := index * KEY_RECORD_BYTES
		var value_offset := index * VALUE_RECORD_BYTES
		var actual_tile := key_bytes.decode_u32(key_offset)
		var actual_depth := key_bytes.decode_u32(key_offset + 4)
		var actual_value := value_bytes.decode_u32(value_offset)
		if (
			actual_tile != int(expected[index]["tile"])
			or actual_depth != int(expected[index]["depth"])
			or actual_value != int(expected[index]["value"])
		):
			_fail(
				"GDGS_V3_PAGE_RADIX_SORT_MISMATCH",
				"index %d got (%08x,%08x)->%d, expected (%08x,%08x)->%d"
				% [
					index,
					actual_tile,
					actual_depth,
					actual_value,
					int(expected[index]["tile"]),
					int(expected[index]["depth"]),
					int(expected[index]["value"])
				]
			)

	# The output slot is selected by the final odd pass. Guard records in both
	# ping-pong slots must remain untouched even though only slot zero is read as
	# the final sorted sequence.
	for slot in 2:
		for index in range(records.size(), slot_stride):
			var key_offset := (
				slot * slot_stride + index
			) * KEY_RECORD_BYTES
			var value_offset := (
				slot * slot_stride + index
			) * VALUE_RECORD_BYTES
			if (
				key_bytes.decode_u32(key_offset) != KEY_GUARD_X
				or key_bytes.decode_u32(key_offset + 4) != KEY_GUARD_Y
				or value_bytes.decode_u32(value_offset) != VALUE_GUARD
			):
				_fail(
					"GDGS_V3_PAGE_RADIX_BUFFER_GUARD_OVERWRITE",
					"slot %d guard record %d changed after radix execution"
					% [slot, index]
				)

func _expected_sorted(records: Array) -> Array:
	var sorted: Array = records.duplicate(true)
	sorted.sort_custom(Callable(self, "_record_less"))
	return sorted

func _record_less(left: Dictionary, right: Dictionary) -> bool:
	var left_tile := int(left["tile"])
	var right_tile := int(right["tile"])
	if left_tile != right_tile:
		return left_tile < right_tile
	var left_depth := int(left["depth"])
	var right_depth := int(right["depth"])
	if left_depth != right_depth:
		return left_depth < right_depth
	return int(left["ordinal"]) < int(right["ordinal"])

func _cleanup(
	device: RenderingDevice,
	pipeline_specs: Array,
	uniform_sets: Array,
	buffers: Array
) -> void:
	for uniform_set_value: Variant in uniform_sets:
		var uniform_set: RID = uniform_set_value
		if uniform_set.is_valid():
			device.free_rid(uniform_set)
	for buffer_value: Variant in buffers:
		var buffer: RID = buffer_value
		if buffer.is_valid():
			device.free_rid(buffer)
	for pipeline_spec: Dictionary in pipeline_specs:
		var pipeline: RID = pipeline_spec.get("pipeline", RID())
		var shader: RID = pipeline_spec.get("shader", RID())
		if pipeline.is_valid():
			device.free_rid(pipeline)
		if shader.is_valid():
			device.free_rid(shader)

func _fail(code: String, message: String) -> void:
	var failure := "%s: %s" % [code, message]
	_failures.push_back(failure)
	push_error(failure)

func _finish() -> void:
	if _failures.is_empty():
		print("[gdgs-v3-page-radix-execution-smoke] PASS")
		quit(0)
		return
	print(
		"[gdgs-v3-page-radix-execution-smoke] FAIL (%d failures)"
		% _failures.size()
	)
	for failure: String in _failures:
		print("  ", failure)
	quit(1)
