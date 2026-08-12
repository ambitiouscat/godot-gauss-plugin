extends SceneTree

const SHADERS := [
	"res://addons/gdgs/runtime/render/shaders/compute/gsplat_paged_projection_compact.glsl",
	"res://addons/gdgs/runtime/render/shaders/compute/gsplat_page_prefix_block_sums.glsl",
	"res://addons/gdgs/runtime/render/shaders/compute/gsplat_page_emit.glsl",
	"res://addons/gdgs/runtime/render/shaders/compute/gsplat_page_compact_ranges.glsl",
	"res://addons/gdgs/runtime/render/shaders/compute/gsplat_page_tile_kway.glsl",
	"res://addons/gdgs/runtime/render/shaders/compute/radix_sort_page_upsweep.glsl",
	"res://addons/gdgs/runtime/render/shaders/compute/radix_sort_page_downsweep.glsl",
	"res://addons/gdgs/runtime/render/shaders/compute/gsplat_occlusion_macro_grid_query.glsl"
]

func _initialize() -> void:
	call_deferred("_run")

func _run() -> void:
	var device: RenderingDevice = (
		RenderingServer.create_local_rendering_device()
	)
	if device == null:
		push_error("GDGS_V3_SHADER_DEVICE_MISSING")
		quit(1)
		return
	var failed := false
	for path: String in SHADERS:
		var source_text := FileAccess.get_file_as_string(path)
		if source_text.is_empty():
			push_error("GDGS_V3_SHADER_MISSING: %s" % path)
			failed = true
			continue
		var source := RDShaderSource.new()
		source.source_compute = source_text.replace(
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
			push_error("GDGS_V3_SHADER_COMPILE %s: %s" % [
				path,
				compile_error
			])
			failed = true
			continue
		var shader := device.shader_create_from_spirv(
			spirv,
			path.get_file()
		)
		var pipeline := device.compute_pipeline_create(shader)
		if not shader.is_valid() or not pipeline.is_valid():
			push_error("GDGS_V3_SHADER_PIPELINE: %s" % path)
			failed = true
		if pipeline.is_valid():
			device.free_rid(pipeline)
		if shader.is_valid():
			device.free_rid(shader)
	device.free()
	if failed:
		quit(1)
		return
	print("[gdgs-v3-shader-smoke] PASS (%d shaders)" % SHADERS.size())
	quit(0)
