extends SceneTree

const GaussianDiagnostics = preload("res://addons/gdgs/runtime/diagnostics/gaussian_diagnostics.gd")
const GaussianRenderManagerScript = preload("res://addons/gdgs/runtime/render/gaussian_render_manager.gd")
const GaussianSplatNodeScript = preload("res://addons/gdgs/runtime/nodes/gaussian_splat_node.gd")

const EXPECTED_SCENE_NODE_COUNT := 39
const LOAD_TIMEOUT_MSEC := 120000

func _initialize() -> void:
	call_deferred("_run")

func _run() -> void:
	var options := _parse_options(OS.get_cmdline_user_args())
	var source_path := String(options.get("source", ""))
	var scene_path := String(options.get("scene", "res://lazy_scene.tscn"))
	var output_path := String(options.get("output", ProjectSettings.globalize_path("res://gauss-test-runtime.json")))
	var failures: Array[String] = []
	var report := {
		"schema": "gdgs-gauss-test-acceptance-v1",
		"captured_at": Time.get_datetime_string_from_system(true),
		"godot_version": Engine.get_version_info(),
		"ok": false,
		"source": {},
		"lazy_scene": {},
		"runtime_lifecycle": {},
		"failures": failures,
		"limitations": [
			"Headless mode records Godot static-memory counters rather than operating-system RSS.",
			"GPU memory is calculated from the current allocation formula because headless mode creates no compositor render state."
		]
	}

	if source_path.is_empty() or not FileAccess.file_exists(source_path):
		failures.push_back("Representative project-local source is missing: %s" % source_path)
	else:
		var source_file := FileAccess.open(source_path, FileAccess.READ)
		report["source"] = {
			"path": source_path,
			"bytes": source_file.get_length() if source_file != null else 0,
			"sha256": FileAccess.get_sha256(source_path)
		}
		source_file = null

	GaussianDiagnostics.configure_for_tests(true)
	GaussianDiagnostics.reset("gauss-test-acceptance")
	report["lazy_scene"] = await _verify_lazy_scene(scene_path, failures)
	if failures.is_empty():
		report["runtime_lifecycle"] = await _verify_runtime_lifecycle(source_path, failures)
	report["failures"] = failures
	report["ok"] = failures.is_empty()

	var write_error := _write_json(output_path, report)
	if write_error != OK:
		push_error("Unable to write gauss-test acceptance report (%d): %s" % [write_error, output_path])
		quit(1)
		return
	print("[gdgs-acceptance] %s (%d failure(s))" % ["PASS" if failures.is_empty() else "FAIL", failures.size()])
	quit(0 if failures.is_empty() else 1)

func _verify_lazy_scene(scene_path: String, failures: Array[String]) -> Dictionary:
	var decoder_before := int(GaussianDiagnostics.snapshot().get("decoder_invocations", 0))
	var builder_before := int(GaussianDiagnostics.snapshot().get("builder_invocations", 0))
	var packed_scene: Resource = load(scene_path)
	if not packed_scene is PackedScene:
		failures.push_back("Unable to load generated 39-source lazy scene")
		return {}
	var scene_root: Node = (packed_scene as PackedScene).instantiate()
	root.add_child(scene_root)
	await process_frame
	await process_frame

	var gaussian_nodes: Array[Node] = []
	_collect_gaussian_nodes(scene_root, gaussian_nodes)
	var unloaded_count := 0
	var lightweight_count := 0
	for node in gaussian_nodes:
		if int(node.get("load_state")) == GaussianSplatNodeScript.LoadState.UNLOADED:
			unloaded_count += 1
		if node.call("get_active_gaussian") == null:
			lightweight_count += 1
	var diagnostics := GaussianDiagnostics.snapshot()
	var decoder_delta := int(diagnostics.get("decoder_invocations", 0)) - decoder_before
	var builder_delta := int(diagnostics.get("builder_invocations", 0)) - builder_before
	if gaussian_nodes.size() != EXPECTED_SCENE_NODE_COUNT:
		failures.push_back("Lazy scene instantiated %d Gaussian nodes; expected %d" % [gaussian_nodes.size(), EXPECTED_SCENE_NODE_COUNT])
	if unloaded_count != EXPECTED_SCENE_NODE_COUNT or lightweight_count != EXPECTED_SCENE_NODE_COUNT:
		failures.push_back("Opening the lazy scene retained or activated Gaussian payload data")
	if decoder_delta != 0 or builder_delta != 0:
		failures.push_back("Opening the lazy scene invoked %d decoder(s) and %d builder(s)" % [decoder_delta, builder_delta])
	if int(diagnostics.get("registered_nodes", 0)) != 0 or int(diagnostics.get("retained_payload_bytes", 0)) != 0:
		failures.push_back("Opening the lazy scene registered render data before an explicit request")

	root.remove_child(scene_root)
	scene_root.free()
	packed_scene = null
	await process_frame
	return {
		"scene_path": scene_path,
		"source_path_node_count": gaussian_nodes.size(),
		"unloaded_node_count": unloaded_count,
		"nodes_without_payload_count": lightweight_count,
		"decoder_invocations": decoder_delta,
		"builder_invocations": builder_delta,
		"retained_payload_bytes": int(diagnostics.get("retained_payload_bytes", 0)),
		"registered_nodes": int(diagnostics.get("registered_nodes", 0))
	}

func _verify_runtime_lifecycle(source_path: String, failures: Array[String]) -> Dictionary:
	var manager = GaussianRenderManagerScript.new()
	manager.name = "_GdgsGaussianRenderManager"
	root.add_child(manager)
	await process_frame
	var loader: Node = manager.get_asset_loader()
	var registry = manager.get_scene_registry()

	var first = GaussianSplatNodeScript.new()
	var second = GaussianSplatNodeScript.new()
	first.source_path = source_path
	second.source_path = source_path
	root.add_child(first)
	root.add_child(second)
	await process_frame
	var memory_before := OS.get_static_memory_usage()

	var cancel_started_usec := Time.get_ticks_usec()
	var cancel_request_error: int = first.request_load()
	var cancel_started := await _wait_until(func() -> bool:
		return first.load_state == GaussianSplatNodeScript.LoadState.LOADING or first.progress > 0.0
	, 10000)
	first.cancel_load()
	var cancel_drained := await _wait_until(func() -> bool:
		return int(loader.debug_snapshot().get("jobs", 0)) == 0
	, 30000)
	var cancel_latency_usec := Time.get_ticks_usec() - cancel_started_usec
	if cancel_request_error != OK or not cancel_started or not cancel_drained:
		failures.push_back("Representative cancellation did not start and drain deterministically")
	if first.load_state != GaussianSplatNodeScript.LoadState.UNLOADED or first.get_active_gaussian() != null:
		failures.push_back("Cancelled node published a stale resource")

	var diagnostics_before_retry := GaussianDiagnostics.snapshot()
	var progress_first: Array = []
	var progress_second: Array = []
	first.load_progress.connect(func(value: float) -> void: progress_first.push_back(value))
	second.load_progress.connect(func(value: float) -> void: progress_second.push_back(value))
	var retry_started_usec := Time.get_ticks_usec()
	var first_error: int = first.request_load()
	var second_error: int = second.request_load()
	var frame_intervals_usec: Array[int] = []
	var previous_frame_usec := Time.get_ticks_usec()
	var deadline := Time.get_ticks_msec() + LOAD_TIMEOUT_MSEC
	while Time.get_ticks_msec() < deadline:
		if first.load_state == GaussianSplatNodeScript.LoadState.LOADED and second.load_state == GaussianSplatNodeScript.LoadState.LOADED:
			break
		if first.load_state == GaussianSplatNodeScript.LoadState.FAILED or second.load_state == GaussianSplatNodeScript.LoadState.FAILED:
			break
		await process_frame
		var now_usec := Time.get_ticks_usec()
		frame_intervals_usec.push_back(maxi(now_usec - previous_frame_usec, 0))
		previous_frame_usec = now_usec
	var load_elapsed_usec := Time.get_ticks_usec() - retry_started_usec
	var both_loaded: bool = first.load_state == GaussianSplatNodeScript.LoadState.LOADED and second.load_state == GaussianSplatNodeScript.LoadState.LOADED
	var diagnostics_loaded := GaussianDiagnostics.snapshot()
	var decode_delta := int(diagnostics_loaded.get("decoder_invocations", 0)) - int(diagnostics_before_retry.get("decoder_invocations", 0))
	var builder_delta := int(diagnostics_loaded.get("builder_invocations", 0)) - int(diagnostics_before_retry.get("builder_invocations", 0))
	if first_error != OK or second_error != OK or not both_loaded:
		failures.push_back("Shared retry did not reach LOADED for both clients: first=%s second=%s" % [first.last_error, second.last_error])
	if both_loaded and first.loaded_gaussian != second.loaded_gaussian:
		failures.push_back("Concurrent requests did not share one immutable GaussianResource")
	if decode_delta != 1 or builder_delta != 1:
		failures.push_back("Shared retry invoked %d decoder(s) and %d builder(s); expected one each" % [decode_delta, builder_delta])
	if not _is_monotonic(progress_first) or not _is_monotonic(progress_second):
		failures.push_back("Shared retry progress was empty, out of range, or non-monotonic")

	var point_count := 0
	var canonical_bytes := 0
	if both_loaded:
		point_count = int(first.loaded_gaussian.point_count)
		canonical_bytes = int(first.loaded_gaussian.point_data_byte.size())
		if point_count <= 0 or canonical_bytes != point_count * 240:
			failures.push_back("Published resource does not contain exactly one canonical 240-byte record array")
		if not first.loaded_gaussian.point_data_float.is_empty() or not first.loaded_gaussian.xyz.is_empty():
			failures.push_back("Published resource retained a duplicate full-size legacy array")
	if registry.get_registered_node_count() != 2:
		failures.push_back("Two loaded clients were not registered exactly once each")
	var loaded_snapshot: Dictionary = loader.debug_snapshot()
	if int(loaded_snapshot.get("cache_entries", 0)) != 1 or int(loaded_snapshot.get("leases", 0)) != 2:
		failures.push_back("Shared load did not own one cache entry and two leases")
	var memory_after_load := OS.get_static_memory_usage()

	first.unload()
	var after_first_unload: Dictionary = loader.debug_snapshot()
	if int(after_first_unload.get("cache_entries", 0)) != 1 or int(after_first_unload.get("leases", 0)) != 1:
		failures.push_back("First unload prematurely evicted a shared cache entry")
	second.unload()
	await process_frame
	await process_frame
	var final_loader: Dictionary = loader.debug_snapshot()
	var diagnostics_unloaded := GaussianDiagnostics.snapshot()
	if int(final_loader.get("jobs", 0)) != 0 or int(final_loader.get("leases", 0)) != 0 or int(final_loader.get("cache_entries", 0)) != 0:
		failures.push_back("Final unload retained loader jobs, leases, or cache entries")
	if registry.get_registered_node_count() != 0 or int(diagnostics_unloaded.get("retained_payload_bytes", 0)) != 0:
		failures.push_back("Final unload retained registry nodes or canonical payload bytes")
	var memory_after_unload := OS.get_static_memory_usage()

	var responsiveness := _summarize_intervals(frame_intervals_usec)
	var report := {
		"cancel_request_error": cancel_request_error,
		"cancel_started": cancel_started,
		"cancel_drained": cancel_drained,
		"cancel_latency_usec": cancel_latency_usec,
		"retry_request_errors": [first_error, second_error],
		"shared_retry_elapsed_usec": load_elapsed_usec,
		"shared_retry_decoder_invocations": decode_delta,
		"shared_retry_builder_invocations": builder_delta,
		"shared_resource_identity": both_loaded and first.loaded_gaussian == second.loaded_gaussian,
		"point_count": point_count,
		"canonical_payload_bytes": canonical_bytes,
		"legacy_payload_model_bytes": point_count * 492,
		"registry_retained_payload_bytes_loaded": int(diagnostics_loaded.get("retained_payload_bytes", 0)),
		"loader_loaded_snapshot": loaded_snapshot,
		"loader_after_first_unload": after_first_unload,
		"loader_after_final_unload": final_loader,
		"main_thread_frame_intervals_usec": responsiveness,
		"static_memory_bytes": {
			"before_request": memory_before,
			"after_shared_load": memory_after_load,
			"after_final_unload": memory_after_unload,
			"process_peak": OS.get_static_memory_peak_usage()
		},
		"gpu_model_1920x1080_one_instance": _estimate_gpu_bytes(point_count, 1, Vector2i(1920, 1080)),
		"diagnostics_after_load": diagnostics_loaded,
		"diagnostics_after_unload": diagnostics_unloaded
	}

	root.remove_child(first)
	root.remove_child(second)
	first.free()
	second.free()
	manager.shutdown()
	root.remove_child(manager)
	manager.free()
	return report

func _collect_gaussian_nodes(node: Node, output: Array[Node]) -> void:
	if node.has_method("get_active_gaussian") and _has_property(node, &"source_path"):
		output.push_back(node)
	for child in node.get_children():
		_collect_gaussian_nodes(child, output)

func _has_property(object: Object, property_name: StringName) -> bool:
	for property in object.get_property_list():
		if StringName(property.get("name", &"")) == property_name:
			return true
	return false

func _wait_until(predicate: Callable, timeout_msec: int) -> bool:
	var deadline := Time.get_ticks_msec() + timeout_msec
	while Time.get_ticks_msec() < deadline:
		if bool(predicate.call()):
			return true
		await process_frame
	return bool(predicate.call())

func _is_monotonic(samples: Array) -> bool:
	if samples.is_empty():
		return false
	var previous := 0.0
	for sample in samples:
		var value := float(sample)
		if value < previous or value < 0.0 or value > 1.0:
			return false
		previous = value
	return is_equal_approx(previous, 1.0)

func _summarize_intervals(samples: Array[int]) -> Dictionary:
	if samples.is_empty():
		return {"sample_count": 0, "p50": 0, "p95": 0, "p99": 0, "max": 0}
	var sorted := samples.duplicate()
	sorted.sort()
	return {
		"sample_count": sorted.size(),
		"p50": _percentile(sorted, 0.50),
		"p95": _percentile(sorted, 0.95),
		"p99": _percentile(sorted, 0.99),
		"max": int(sorted[-1])
	}

func _percentile(sorted: Array[int], percentile: float) -> int:
	var index := clampi(int(ceili(percentile * sorted.size())) - 1, 0, sorted.size() - 1)
	return int(sorted[index])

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

func _parse_options(arguments: PackedStringArray) -> Dictionary:
	var result := {}
	for argument in arguments:
		if not argument.begins_with("--") or not argument.contains("="):
			continue
		var separator := argument.find("=")
		result[argument.substr(2, separator - 2)] = argument.substr(separator + 1)
	return result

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
