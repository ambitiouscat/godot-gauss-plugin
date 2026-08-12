extends SceneTree

const GaussianSourceDecoder = preload("res://addons/gdgs/importers/gaussian_source_decoder.gd")
const GaussianResourceBuilder = preload("res://addons/gdgs/importers/builders/gaussian_resource_builder.gd")
const GaussianSceneRegistryScript = preload("res://addons/gdgs/runtime/render/gaussian_scene_registry.gd")
const GaussianDiagnostics = preload("res://addons/gdgs/runtime/diagnostics/gaussian_diagnostics.gd")

class BenchmarkNode:
	extends Node3D
	var gaussian: Resource

func _initialize() -> void:
	call_deferred("_run")

func _run() -> void:
	var options := _parse_options(OS.get_cmdline_user_args())
	var source_path := String(options.get("source", ""))
	var output_path := String(options.get("output", ProjectSettings.globalize_path("res://tests/.artifacts/single-file-baseline.json")))
	if source_path.is_empty():
		_fail("Missing --source=<path>", output_path)
		return

	var source := FileAccess.open(source_path, FileAccess.READ)
	if source == null:
		_fail("Unable to open source: %s" % source_path, output_path)
		return
	var source_bytes: int = source.get_length()
	source = null

	GaussianDiagnostics.configure_for_tests(true)
	GaussianDiagnostics.reset("current-single-file-pipeline")
	var memory_before: int = OS.get_static_memory_usage()

	var decode_started_usec := Time.get_ticks_usec()
	var decode_result: Dictionary = GaussianSourceDecoder.decode(source_path)
	var decode_usec: int = Time.get_ticks_usec() - decode_started_usec
	var memory_after_decode: int = OS.get_static_memory_usage()
	if not decode_result.get("ok", false):
		_fail(String(decode_result.get("message", "Decode failed")), output_path)
		return

	var build_started_usec := Time.get_ticks_usec()
	var build_result: Dictionary = GaussianResourceBuilder.build(decode_result["canonical"])
	var build_usec: int = Time.get_ticks_usec() - build_started_usec
	decode_result.clear()
	var memory_after_build: int = OS.get_static_memory_usage()
	if not build_result.get("ok", false):
		_fail(String(build_result.get("message", "Build failed")), output_path)
		return

	var resource = build_result["resource"]
	build_result.clear()
	var node = BenchmarkNode.new()
	node.gaussian = resource
	root.add_child(node)
	var registry = GaussianSceneRegistryScript.new()

	var publication_started_usec := Time.get_ticks_usec()
	registry.register_splat_node(node)
	var publication_usec: int = Time.get_ticks_usec() - publication_started_usec
	var memory_after_publication: int = OS.get_static_memory_usage()
	var diagnostics_after_publication := GaussianDiagnostics.snapshot()

	var unload_started_usec := Time.get_ticks_usec()
	registry.unregister_splat_node(node)
	node.gaussian = null
	resource = null
	registry = null
	root.remove_child(node)
	node.free()
	var unload_usec: int = Time.get_ticks_usec() - unload_started_usec
	await process_frame
	var memory_after_unload: int = OS.get_static_memory_usage()
	var diagnostics_after_unload := GaussianDiagnostics.snapshot()

	var point_count: int = int(diagnostics_after_publication.get("last_built_point_count", 0))
	var report := {
		"schema": "gdgs-single-file-baseline-v1",
		"captured_at": Time.get_datetime_string_from_system(true),
		"godot_version": Engine.get_version_info(),
		"source": {
			"filename": source_path.get_file(),
			"bytes": source_bytes,
			"sha256": FileAccess.get_sha256(source_path),
			"point_count": point_count
		},
		"timings_usec": {
			"decode": decode_usec,
			"build": build_usec,
			"decode_and_build": decode_usec + build_usec,
			"publication_registry_merge": publication_usec,
			"unload_registry_release": unload_usec
		},
		"static_memory_bytes": {
			"before": memory_before,
			"after_decode": memory_after_decode,
			"after_build": memory_after_build,
			"after_publication": memory_after_publication,
			"after_unload_next_frame": memory_after_unload,
			"process_peak": OS.get_static_memory_peak_usage()
		},
		"current_payload_bytes": {
			"point_data_float": point_count * 240,
			"point_data_byte": point_count * 240,
			"xyz": point_count * 12,
			"serialized_total": point_count * 492,
			"registry_canonical_copy": point_count * 240
		},
		"gpu_model_1920x1080": _estimate_gpu_bytes(point_count, 1, Vector2i(1920, 1080)),
		"diagnostics_after_publication": diagnostics_after_publication,
		"diagnostics_after_unload": diagnostics_after_unload,
		"limitations": [
			"Publication measures the CPU registry merge; headless mode does not create a Vulkan render state.",
			"Godot static-memory counters and allocator retention are reported; they are not operating-system RSS.",
			"GPU bytes are calculated from the current GaussianGpuStateCache allocation formula."
		]
	}

	var error := _write_json(output_path, report)
	if error != OK:
		push_error("Unable to write baseline report (%d): %s" % [error, output_path])
		quit(1)
		return
	print("[gdgs-baseline] wrote %s" % output_path)
	print(JSON.stringify(report["timings_usec"]))
	quit(0)

func _parse_options(arguments: PackedStringArray) -> Dictionary:
	var result := {}
	for argument in arguments:
		if not argument.begins_with("--") or not argument.contains("="):
			continue
		var separator := argument.find("=")
		result[argument.substr(2, separator - 2)] = argument.substr(separator + 1)
	return result

func _estimate_gpu_bytes(point_count: int, instance_count: int, viewport: Vector2i) -> Dictionary:
	var sort_elements: int = point_count * 10
	var partitions: int = int(ceili(sort_elements / 4096.0))
	var tile_dims := (viewport + Vector2i(15, 15)) / 16
	var allocations := {
		"splats": point_count * 240,
		"culled_splats": point_count * 64,
		"grid_dimensions": 24,
		"histogram": 4 + (1 + 4 * 256 + partitions * 256) * 4,
		"sort_keys": sort_elements * 8,
		"sort_values": sort_elements * 8,
		"splat_instance_ids": point_count * 8,
		"instance_transforms": instance_count * 64,
		"uniforms": 32,
		"tile_bounds": tile_dims.x * tile_dims.y * 8,
		"tile_splat_pos": 16,
		"render_texture_rgba32f": viewport.x * viewport.y * 16,
		"depth_texture_r32f": viewport.x * viewport.y * 4
	}
	var total := 0
	for bytes: int in allocations.values():
		total += bytes
	allocations["total"] = total
	return allocations

func _write_json(path: String, value: Dictionary) -> Error:
	var output_directory := path.get_base_dir()
	var mkdir_error := DirAccess.make_dir_recursive_absolute(output_directory)
	if mkdir_error != OK:
		return mkdir_error
	var file := FileAccess.open(path, FileAccess.WRITE)
	if file == null:
		return FileAccess.get_open_error()
	file.store_string(JSON.stringify(value, "\t") + "\n")
	return OK

func _fail(message: String, output_path: String) -> void:
	push_error(message)
	_write_json(output_path, {
		"schema": "gdgs-single-file-baseline-v1",
		"error": message
	})
	quit(1)
