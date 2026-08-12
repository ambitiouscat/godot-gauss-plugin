extends SceneTree

const GaussianNodeScript := preload("res://addons/gdgs/runtime/nodes/gaussian_splat_node.gd")
const GaussianCompositorScript := preload("res://addons/gdgs/runtime/compositor/gaussian_compositor_effect.gd")
const GaussianRenderManagerScript := preload("res://addons/gdgs/runtime/render/gaussian_render_manager.gd")

const LOAD_TIMEOUT_USEC := 30_000_000
const SAMPLE_TIMEOUT_USEC := 150_000_000
const GPU_TIMING_ATTEMPTS := 2
const DEFAULT_SOURCE := "res://tests/.artifacts/gpu-fixtures/real_source.ply"
const EXTREME_SOURCE := "res://tests/.artifacts/gpu-fixtures/generated_extreme_covariance.ply"
const NEAR_SOURCE := "res://tests/.artifacts/gpu-fixtures/generated_near_plane.ply"

var _failures: Array[String] = []
var _owned_viewports: Array[SubViewport] = []
var _gaussian_node: Node

func _initialize() -> void:
	call_deferred("_run")

func _run() -> void:
	var options := _parse_options(OS.get_cmdline_user_args())
	var scenario := String(options.get("scenario", "normal"))
	var output_path := String(options.get(
		"output",
		ProjectSettings.globalize_path("res://tests/.artifacts/gpu-safety/%s.json" % scenario)
	))
	var requested_size := _parse_size(String(options.get("size", "1920x1080")))
	if requested_size == Vector2i.ZERO:
		_fail("GDGS_GPU_PROBE_SIZE_INVALID", "Invalid --size argument")
		await _finish(scenario, output_path, {})
		return

	root.size = Vector2i(640, 360)
	var source_path := String(options.get("source", DEFAULT_SOURCE))
	if scenario == "extreme_covariance":
		var fixture_error := _write_generated_fixture(EXTREME_SOURCE, false)
		if fixture_error != OK:
			_fail("GDGS_GPU_PROBE_FIXTURE_WRITE_FAILED", "Unable to write extreme-covariance fixture: %s" % error_string(fixture_error))
			await _finish(scenario, output_path, {})
			return
		source_path = EXTREME_SOURCE
	elif scenario == "near_plane":
		var fixture_error := _write_generated_fixture(NEAR_SOURCE, true)
		if fixture_error != OK:
			_fail("GDGS_GPU_PROBE_FIXTURE_WRITE_FAILED", "Unable to write near-plane fixture: %s" % error_string(fixture_error))
			await _finish(scenario, output_path, {})
			return
		source_path = NEAR_SOURCE

	var primary := _create_render_view(requested_size, source_path, scenario, true)
	var primary_viewport: SubViewport = primary["viewport"]
	_gaussian_node = primary["gaussian"]
	await _wait_frames(4)

	var load_error: Error = _gaussian_node.request_load()
	if load_error != OK:
		_fail("GDGS_GPU_PROBE_LOAD_REJECTED", "Load request failed: %s" % error_string(load_error))
		await _finish(scenario, output_path, {})
		return
	if not await _wait_for_load(_gaussian_node):
		await _finish(scenario, output_path, {})
		return

	var manager = GaussianRenderManagerScript.get_instance()
	if manager == null:
		_fail("GDGS_GPU_PROBE_MANAGER_MISSING", "Gaussian render manager was not created")
		await _finish(scenario, output_path, {})
		return

	if scenario == "exhaustion":
		var budget_error: Error = manager.set_projection_workspace_budget_bytes(8 * 1024 * 1024)
		if budget_error != OK:
			_fail("GDGS_GPU_PROBE_BUDGET_REJECTED", "Unable to set the deliberate-exhaustion budget")

	await _wait_frames(24)
	var telemetry_samples: Array[Dictionary] = []
	if scenario == "resize_recreate":
		for resize_target: Vector2i in [Vector2i(1280, 720), Vector2i(2560, 1440), requested_size]:
			primary_viewport.size = resize_target
			await _wait_frames(12)
			var resize_sample := await _collect_telemetry(manager, resize_target)
			_validate_telemetry(resize_sample, scenario, resize_target)
			telemetry_samples.push_back(resize_sample)
	elif scenario == "multiple_viewports":
		var secondary_size := _parse_size(String(options.get("secondary_size", "1280x720")))
		_create_render_view(secondary_size, source_path, scenario, false)
		await _wait_frames(18)
		for viewport_size: Vector2i in [requested_size, secondary_size]:
			var viewport_sample := await _collect_telemetry(manager, viewport_size)
			_validate_telemetry(viewport_sample, scenario, viewport_size)
			telemetry_samples.push_back(viewport_sample)
	else:
		var sample := await _collect_telemetry(manager, requested_size)
		_validate_telemetry(sample, scenario, requested_size)
		telemetry_samples.push_back(sample)

	var timing_sample_count := maxi(int(options.get("timing_samples", "1")), 1)
	var timing_samples: Array[Dictionary] = []
	for _sample_index in timing_sample_count:
		var timing_sample := await _collect_gpu_timing(manager)
		if timing_sample.is_empty():
			_fail("GDGS_GPU_PROBE_TIMING_MISSING", "GPU timing did not complete")
			break
		if not bool(timing_sample.get("valid", false)):
			_fail(String(timing_sample.get("error_id", "GDGS_GPU_PROBE_TIMING_INVALID")), "GPU timing sample is invalid")
			break
		timing_samples.push_back(timing_sample)
	var timing: Dictionary = timing_samples.back() if not timing_samples.is_empty() else {}

	var image_evidence := await _capture_image_evidence(primary_viewport, scenario)
	if image_evidence.is_empty():
		_fail("GDGS_GPU_PROBE_IMAGE_MISSING", "Unable to capture image evidence")
	elif float(image_evidence.get("max_delta", INF)) > 0.01:
		_fail("GDGS_GPU_PROBE_IMAGE_UNSTABLE", "Repeated fixed-camera frames exceed the 0.01 image tolerance")

	var evidence := {
		"schema": "gdgs-gpu-safety-probe-v1",
		"scenario": scenario,
		"rendering_driver": RenderingServer.get_current_rendering_driver_name(),
		"rendering_method": RenderingServer.get_current_rendering_method(),
		"requested_size": requested_size,
		"source": {
			"path": source_path,
			"bytes": FileAccess.get_file_as_bytes(source_path).size(),
			"sha256": FileAccess.get_sha256(source_path)
		},
		"telemetry_samples": telemetry_samples,
		"gpu_timing": timing,
		"gpu_timing_samples": timing_samples,
		"gpu_timing_summary": _summarize_gpu_timings(timing_samples),
		"image_evidence": image_evidence
	}
	await _finish(scenario, output_path, evidence)

func _create_render_view(size: Vector2i, source_path: String, scenario: String, include_gaussian: bool) -> Dictionary:
	var viewport := SubViewport.new()
	viewport.name = "GpuSafetyViewport%d" % (_owned_viewports.size() + 1)
	viewport.size = size
	viewport.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	viewport.world_3d = World3D.new()
	root.add_child(viewport)
	_owned_viewports.push_back(viewport)

	var scene_root := Node3D.new()
	viewport.add_child(scene_root)

	var environment := Environment.new()
	environment.background_mode = Environment.BG_COLOR
	environment.background_color = Color(0.035, 0.045, 0.06, 1.0)
	var effect = GaussianCompositorScript.new()
	var effects: Array[CompositorEffect] = [effect]
	var compositor := Compositor.new()
	compositor.compositor_effects = effects
	var world_environment := WorldEnvironment.new()
	world_environment.environment = environment
	world_environment.compositor = compositor
	scene_root.add_child(world_environment)

	var camera := Camera3D.new()
	camera.current = true
	camera.near = 0.05
	camera.far = 10_000.0
	if scenario == "extreme_covariance" or scenario == "near_plane":
		camera.position = Vector3.ZERO
		camera.rotation = Vector3.ZERO
	else:
		camera.position = Vector3(-38.1558, -276.4515, 103.1599)
		camera.rotation_degrees = Vector3(46.6882, 8.5152, 0.0)
	scene_root.add_child(camera)

	var gaussian: Node = null
	if include_gaussian:
		gaussian = GaussianNodeScript.new()
		gaussian.name = "GpuSafetyGaussian"
		gaussian.source_path = source_path
		scene_root.add_child(gaussian)
	return {
		"viewport": viewport,
		"scene_root": scene_root,
		"camera": camera,
		"gaussian": gaussian
	}

func _collect_telemetry(manager: Node, target_size: Vector2i) -> Dictionary:
	var previous: Dictionary = manager.get_latest_projection_telemetry()
	var previous_capture := int(previous.get("captured_usec", 0))
	manager.request_projection_telemetry_sample(target_size, true, true)
	var deadline := Time.get_ticks_usec() + SAMPLE_TIMEOUT_USEC
	while Time.get_ticks_usec() < deadline:
		await process_frame
		var sample: Dictionary = manager.get_latest_projection_telemetry()
		if int(sample.get("captured_usec", 0)) > previous_capture:
			return sample
	_fail("GDGS_GPU_PROBE_TELEMETRY_TIMEOUT", "Telemetry timed out for %dx%d" % [target_size.x, target_size.y])
	return {}

func _collect_gpu_timing(manager: Node) -> Dictionary:
	var last_sample: Dictionary = {}
	for _attempt in GPU_TIMING_ATTEMPTS:
		var request_error: Error = manager.request_projection_gpu_timing_sample()
		if request_error != OK:
			_fail("GDGS_GPU_PROBE_TIMING_REJECTED", "GPU timing request failed: %s" % error_string(request_error))
			return {}
		var deadline := Time.get_ticks_usec() + SAMPLE_TIMEOUT_USEC
		while Time.get_ticks_usec() < deadline:
			await process_frame
			var sample: Dictionary = manager.get_latest_projection_gpu_timing()
			if sample.is_empty():
				continue
			last_sample = sample
			if bool(sample.get("valid", false)) or String(sample.get("error_id", "")) != "GDGS_GPU_TIMING_TIMEOUT":
				return sample
			break
	return last_sample

func _summarize_gpu_timings(samples: Array[Dictionary]) -> Dictionary:
	if samples.is_empty():
		return {}
	var phases := [
		"projection_and_admission",
		"radix_sort",
		"boundaries",
		"gaussian_raster",
		"pre_composite_gap",
		"composite",
		"total"
	]
	var summary := {"sample_count": samples.size(), "phases": {}}
	for phase: String in phases:
		var values: Array[float] = []
		var total := 0.0
		for sample: Dictionary in samples:
			var value := float(sample.get("gpu_usec", {}).get(phase, 0.0))
			values.push_back(value)
			total += value
		values.sort()
		var p50_index := clampi(int(ceili(0.50 * float(values.size() - 1))), 0, values.size() - 1)
		var p95_index := clampi(int(ceili(0.95 * float(values.size() - 1))), 0, values.size() - 1)
		summary["phases"][phase] = {
			"min": values.front(),
			"p50": values[p50_index],
			"p95": values[p95_index],
			"max": values.back(),
			"mean": total / float(values.size())
		}
	return summary

func _capture_image_evidence(viewport: SubViewport, scenario: String) -> Dictionary:
	await RenderingServer.frame_post_draw
	var first := viewport.get_texture().get_image()
	if first == null or first.is_empty():
		return {}
	first.resize(960, 540, Image.INTERPOLATE_LANCZOS)
	await _wait_frames(3)
	await RenderingServer.frame_post_draw
	var second := viewport.get_texture().get_image()
	if second == null or second.is_empty():
		return {}
	second.resize(960, 540, Image.INTERPOLATE_LANCZOS)
	var metrics := first.compute_image_metrics(second, true)
	var image_path := ProjectSettings.globalize_path("res://tests/.artifacts/gpu-safety/%s.png" % scenario)
	DirAccess.make_dir_recursive_absolute(image_path.get_base_dir())
	var save_error := second.save_png(image_path)
	return {
		"width": second.get_width(),
		"height": second.get_height(),
		"sha256": FileAccess.get_sha256(image_path) if save_error == OK else "",
		"path": image_path,
		"save_error": save_error,
		"max_delta": float(metrics.get("max", INF)),
		"mean_delta": float(metrics.get("mean", INF)),
		"root_mean_squared": float(metrics.get("root_mean_squared", INF)),
		"peak_snr": float(metrics.get("peak_snr", 0.0))
	}

func _validate_telemetry(sample: Dictionary, scenario: String, target_size: Vector2i) -> void:
	if sample.is_empty():
		return
	if not bool(sample.get("bounds_valid", false)):
		_fail("GDGS_GPU_PROBE_BOUNDS_INVALID", "emitted/admitted/capacity bounds failed")
	if not bool(sample.get("accounting_valid", false)):
		_fail("GDGS_GPU_PROBE_ACCOUNTING_INVALID", "requested/admitted/dropped accounting failed")
	if bool(sample.get("writer_invariant_failed", false)):
		_fail("GDGS_GPU_PROBE_WRITER_INVARIANT", "GPU writer invariant failed")
	if bool(sample.get("key_range_failed", false)):
		_fail("GDGS_GPU_PROBE_KEY_RANGE", "GPU key-range guard failed")
	var sort_validation: Dictionary = sample.get("sort_validation", {})
	if not bool(sort_validation.get("valid", false)):
		_fail("GDGS_GPU_PROBE_SORT_INVALID", "GPU key/value/boundary readback failed")
	if scenario == "exhaustion":
		if not bool(sample.get("overflow", false)) or int(sample.get("dropped_pairs", 0)) <= 0:
			_fail("GDGS_GPU_PROBE_EXHAUSTION_MISSING", "Deliberate exhaustion did not report deterministic drops")
	elif bool(sample.get("overflow", false)):
		_fail("GDGS_GPU_PROBE_UNEXPECTED_EXHAUSTION", "Scenario unexpectedly exhausted the pair budget")
	if scenario == "extreme_covariance":
		var ranges: Dictionary = sample.get("range_diagnostics", {})
		if int(ranges.get("max_requested_pairs_per_splat", 0)) <= 10:
			_fail("GDGS_GPU_PROBE_EXTREME_NOT_REACHED", "Generated fixture did not exceed ten bins per splat")
	if scenario == "8k" or scenario == "ultrawide":
		var grid: Vector2i = sample.get("grid", Vector2i.ZERO)
		if int(grid.x) * int(grid.y) <= 65_536:
			_fail("GDGS_GPU_PROBE_GRID_TOO_SMALL", "Viewport did not exercise more than 65,536 bins")
		if int(sort_validation.get("last_bin", -1)) <= 65_535:
			_fail("GDGS_GPU_PROBE_HIGH_BIN_MISSING", "Rendered content did not exercise a bin ID above 65,535")
	var expected_grid := Vector2i(
		int(ceili(target_size.x / 16.0)),
		int(ceili(target_size.y / 16.0))
	)
	if sample.get("grid", Vector2i.ZERO) != expected_grid:
		_fail("GDGS_GPU_PROBE_GRID_MISMATCH", "Expected grid %s but captured %s" % [expected_grid, sample.get("grid", Vector2i.ZERO)])

func _wait_for_load(gaussian: Node) -> bool:
	var deadline := Time.get_ticks_usec() + LOAD_TIMEOUT_USEC
	while Time.get_ticks_usec() < deadline:
		await process_frame
		if int(gaussian.load_state) == 3:
			return true
		if int(gaussian.load_state) == 4:
			_fail(String(gaussian.last_error_id), String(gaussian.last_error))
			return false
	_fail("GDGS_GPU_PROBE_LOAD_TIMEOUT", "Gaussian source did not finish loading")
	return false

func _wait_frames(count: int) -> void:
	for _index in count:
		await process_frame

func _write_generated_fixture(path: String, near_plane: bool) -> Error:
	var absolute_path := ProjectSettings.globalize_path(path)
	var mkdir_error := DirAccess.make_dir_recursive_absolute(absolute_path.get_base_dir())
	if mkdir_error != OK:
		return mkdir_error
	var file := FileAccess.open(absolute_path, FileAccess.WRITE)
	if file == null:
		return FileAccess.get_open_error()
	file.big_endian = false
	var point_count := 64
	file.store_string("\n".join(PackedStringArray([
		"ply",
		"format binary_little_endian 1.0",
		"comment generated by gdgs GPU-SAFETY probe",
		"element vertex %d" % point_count,
		"property float x",
		"property float y",
		"property float z",
		"property float f_dc_0",
		"property float f_dc_1",
		"property float f_dc_2",
		"property float opacity",
		"property float scale_0",
		"property float scale_1",
		"property float scale_2",
		"property float rot_0",
		"property float rot_1",
		"property float rot_2",
		"property float rot_3",
		"end_header"
	])) + "\n")
	for index in point_count:
		var x := (float(index % 8) - 3.5) * 0.12
		var y := (float(index / 8) - 3.5) * 0.12
		var z := -0.051 - float(index % 4) * 0.005 if near_plane else -8.0 - float(index % 4) * 0.05
		var scale := -3.0 if near_plane else 1.2
		for value: float in [x, y, z, 0.35, 0.05, -0.15, 4.0, scale, scale, scale, 1.0, 0.0, 0.0, 0.0]:
			file.store_float(value)
	return OK

func _finish(scenario: String, output_path: String, evidence: Dictionary) -> void:
	if _gaussian_node != null and is_instance_valid(_gaussian_node):
		_gaussian_node.unload()
	await _wait_frames(3)
	var report := evidence.duplicate(true)
	report["scenario"] = scenario
	report["ok"] = _failures.is_empty()
	report["failures"] = _failures
	report["captured_at"] = Time.get_datetime_string_from_system(true)
	report["godot_version"] = Engine.get_version_info()
	var write_error := _write_json(output_path, _json_ready(report))
	if write_error != OK:
		push_error("[gdgs-gpu-probe] unable to write report: %s" % error_string(write_error))
		quit(1)
		return
	print("[gdgs-gpu-probe] %s %s" % ["PASS" if _failures.is_empty() else "FAIL", scenario])
	if not _failures.is_empty():
		for failure: String in _failures:
			push_error("[gdgs-gpu-probe] %s" % failure)
	quit(0 if _failures.is_empty() else 1)

func _write_json(path: String, value: Variant) -> Error:
	var absolute_path := path
	if path.begins_with("res://") or path.begins_with("user://"):
		absolute_path = ProjectSettings.globalize_path(path)
	var mkdir_error := DirAccess.make_dir_recursive_absolute(absolute_path.get_base_dir())
	if mkdir_error != OK:
		return mkdir_error
	var file := FileAccess.open(absolute_path, FileAccess.WRITE)
	if file == null:
		return FileAccess.get_open_error()
	file.store_string(JSON.stringify(value, "\t") + "\n")
	return OK

func _json_ready(value: Variant) -> Variant:
	if value is Dictionary:
		var result := {}
		for key: Variant in value:
			result[String(key)] = _json_ready(value[key])
		return result
	if value is Array:
		var result: Array = []
		for item: Variant in value:
			result.push_back(_json_ready(item))
		return result
	if value is Vector2i:
		return [value.x, value.y]
	if value is Vector2:
		return [value.x, value.y]
	if value is Vector3:
		return [value.x, value.y, value.z]
	return value

func _parse_options(arguments: PackedStringArray) -> Dictionary:
	var result := {}
	for argument: String in arguments:
		if not argument.begins_with("--") or not argument.contains("="):
			continue
		var separator := argument.find("=")
		result[argument.substr(2, separator - 2)] = argument.substr(separator + 1)
	return result

func _parse_size(value: String) -> Vector2i:
	var parts := value.to_lower().split("x")
	if parts.size() != 2 or not parts[0].is_valid_int() or not parts[1].is_valid_int():
		return Vector2i.ZERO
	var width := int(parts[0])
	var height := int(parts[1])
	if width <= 0 or height <= 0:
		return Vector2i.ZERO
	return Vector2i(width, height)

func _fail(error_id: String, message: String) -> void:
	_failures.push_back("%s: %s" % [error_id, message])
