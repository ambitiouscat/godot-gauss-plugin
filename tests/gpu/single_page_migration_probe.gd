extends SceneTree

# DG-5B Task 2.3 migration comparison probe: renders one standalone
# fixture through the legacy merge renderer and the single-page renderer
# behind the mutually exclusive switch, then compares point count, bounds
# and fixed-camera output, and finally proves that a second distinct
# resource fails closed in single-page mode while the legacy renderer
# still accepts it.

const GaussianNodeScript := preload("res://addons/gdgs/runtime/nodes/gaussian_splat_node.gd")
const GaussianCompositorScript := preload("res://addons/gdgs/runtime/compositor/gaussian_compositor_effect.gd")
const GaussianRenderManagerScript := preload("res://addons/gdgs/runtime/render/gaussian_render_manager.gd")

const LOAD_TIMEOUT_USEC := 30_000_000
const IMAGE_TOLERANCE := 0.01
const DEFAULT_SOURCE := "res://tests/.artifacts/gpu-fixtures/real_source.ply"
const SECOND_SOURCE := "res://tests/.artifacts/gpu-fixtures/generated_second_page.ply"

var _failures: Array[String] = []
var _viewport: SubViewport
var _gaussian_node: Node
var _shared_node: Node
var _second_node: Node

func _initialize() -> void:
	call_deferred("_run")

func _run() -> void:
	var options := _parse_options(OS.get_cmdline_user_args())
	var output_path := String(options.get(
		"output",
		ProjectSettings.globalize_path("res://tests/.artifacts/gpu-safety/single_page_migration.json")
	))
	var requested_size := _parse_size(String(options.get("size", "1920x1080")))
	if requested_size == Vector2i.ZERO:
		_fail("GDGS_MIGRATION_SIZE_INVALID", "Invalid --size argument")
		await _finish(output_path, {})
		return

	root.size = Vector2i(640, 360)
	var source_path := String(options.get("source", DEFAULT_SOURCE))
	var fixture_error := _write_second_fixture(SECOND_SOURCE)
	if fixture_error != OK:
		_fail("GDGS_MIGRATION_FIXTURE_WRITE_FAILED", "Unable to write second fixture: %s" % error_string(fixture_error))
		await _finish(output_path, {})
		return

	_create_rig(requested_size, source_path)
	await _wait_frames(4)

	var load_error: Error = _gaussian_node.request_load()
	if load_error != OK:
		_fail("GDGS_MIGRATION_LOAD_REJECTED", "Load request failed: %s" % error_string(load_error))
		await _finish(output_path, {})
		return
	if not await _wait_for_load(_gaussian_node):
		await _finish(output_path, {})
		return

	var manager = GaussianRenderManagerScript.get_instance()
	if manager == null:
		_fail("GDGS_MIGRATION_MANAGER_MISSING", "Gaussian render manager was not created")
		await _finish(output_path, {})
		return

	if manager.get_renderer_mode() != "legacy_merge":
		_fail("GDGS_MIGRATION_DEFAULT_MODE", "Default renderer mode is not legacy_merge")
	if manager.set_renderer_mode("bogus_mode") != ERR_INVALID_PARAMETER:
		_fail("GDGS_MIGRATION_SWITCH_VALIDATION", "Unknown renderer mode was not rejected")

	# Phase A: legacy merge renderer, fixed camera.
	await _wait_frames(24)
	var legacy_capture := await _capture_phase(manager, "legacy_merge")

	# Phase B: single-page renderer behind the exclusive switch.
	if manager.set_renderer_mode("single_page") != OK:
		_fail("GDGS_MIGRATION_SWITCH_REJECTED", "Switch to single_page failed")
	if manager.get_renderer_mode() != "single_page":
		_fail("GDGS_MIGRATION_MODE_NOT_APPLIED", "Renderer mode did not change")
	await _wait_frames(24)
	var page_capture := await _capture_phase(manager, "single_page")

	var legacy_image: Image = legacy_capture.get("image")
	var page_image: Image = page_capture.get("image")
	if legacy_image != null and page_image != null and not legacy_image.is_empty() and not page_image.is_empty():
		legacy_image.resize(960, 540, Image.INTERPOLATE_LANCZOS)
		page_image.resize(960, 540, Image.INTERPOLATE_LANCZOS)
		page_capture["image_metrics_vs_legacy"] = legacy_image.compute_image_metrics(page_image, true)

	# Comparison: point count, bounds and fixed-camera output.
	if int(legacy_capture.get("point_count", -1)) <= 0:
		_fail("GDGS_MIGRATION_LEGACY_EMPTY", "Legacy renderer produced no points")
	if int(legacy_capture.get("point_count", -1)) != int(page_capture.get("point_count", -2)):
		_fail("GDGS_MIGRATION_POINT_COUNT", "Point count mismatch: legacy=%d page=%d" % [
			int(legacy_capture.get("point_count", -1)),
			int(page_capture.get("point_count", -2))
		])
	if int(page_capture.get("page_count", 0)) != 1:
		_fail("GDGS_MIGRATION_PAGE_COUNT", "Single-page mode must own exactly one page")
	if String(legacy_capture.get("aabb", "")) != String(page_capture.get("aabb", "")):
		_fail("GDGS_MIGRATION_BOUNDS", "Bounds mismatch between renderers")
	var image_metrics: Dictionary = page_capture.get("image_metrics_vs_legacy", {})
	if image_metrics.is_empty():
		_fail("GDGS_MIGRATION_IMAGE_MISSING", "Unable to compare fixed-camera output")
	elif float(image_metrics.get("max", INF)) > IMAGE_TOLERANCE:
		_fail("GDGS_MIGRATION_IMAGE_MISMATCH", "Fixed-camera output mismatch: max delta %.5f" % float(image_metrics.get("max", INF)))

	# Phase B2: add a second instance of the same immutable page. Instance
	# references/workspace may rebuild, but the resident attribute page must
	# not upload again or double its physical bytes.
	var residency_before: Dictionary = manager.get_residency_snapshot()
	_shared_node = GaussianNodeScript.new()
	_shared_node.name = "MigrationSharedGaussian"
	_shared_node.source_path = source_path
	_shared_node.position = Vector3(1.0, 0.0, 0.0)
	_viewport.get_child(0).add_child(_shared_node)
	await _wait_frames(2)
	var shared_load_error: Error = _shared_node.request_load()
	if shared_load_error != OK:
		_fail("GDGS_MIGRATION_SHARED_LOAD_REJECTED", "Shared-page load request failed: %s" % error_string(shared_load_error))
	elif await _wait_for_load(_shared_node):
		await _wait_frames(12)
		var residency_after: Dictionary = manager.get_residency_snapshot()
		page_capture["shared_page_residency_before"] = residency_before
		page_capture["shared_page_residency_after"] = residency_after
		if manager.get_page_registry().get_page_count() != 1:
			_fail("GDGS_MIGRATION_SHARED_PAGE_COUNT", "Two instances of one resource created more than one resident page")
		if int(residency_after.get("attribute_upload_total_count", -1)) != int(residency_before.get("attribute_upload_total_count", -2)):
			_fail("GDGS_MIGRATION_SHARED_REUPLOAD", "Adding a same-resource instance re-uploaded immutable attributes")
		if int(residency_after.get("resident_bytes", -1)) != int(residency_before.get("resident_bytes", -2)):
			_fail("GDGS_MIGRATION_SHARED_BYTES", "Adding a same-resource instance changed physical resident attribute bytes")
	if _shared_node != null and is_instance_valid(_shared_node):
		_shared_node.unload()
		_shared_node.queue_free()
		_shared_node = null
	await _wait_frames(4)

	# Phase C: a second distinct resource must fail closed in single-page mode.
	_second_node = GaussianNodeScript.new()
	_second_node.name = "MigrationSecondGaussian"
	_second_node.source_path = SECOND_SOURCE
	_viewport.get_child(0).add_child(_second_node)
	await _wait_frames(2)
	var second_load_error: Error = _second_node.request_load()
	if second_load_error != OK:
		_fail("GDGS_MIGRATION_SECOND_LOAD_REJECTED", "Second load request failed: %s" % error_string(second_load_error))
	if await _wait_for_load(_second_node):
		await _wait_frames(12)
		var mode_error: Dictionary = manager.get_renderer_mode_error()
		if String(mode_error.get("error_id", "")) != "GDGS_SINGLE_PAGE_MULTI_RESOURCE":
			_fail("GDGS_MIGRATION_FAIL_CLOSED_MISSING", "Second resource did not raise the single-page mode error")
		if manager.get_page_registry().has_gpu_data():
			_fail("GDGS_MIGRATION_FAIL_CLOSED_RENDER", "Single-page mode kept rendering multiple resources")

	# Phase D: the legacy renderer accepts the same two resources, proving the
	# rejection is a property of the single-page mode, not of the fixture.
	if manager.set_renderer_mode("legacy_merge") != OK:
		_fail("GDGS_MIGRATION_SWITCH_BACK", "Switch back to legacy_merge failed")
	await _wait_frames(24)
	if not manager.get_renderer_mode_error().is_empty():
		_fail("GDGS_MIGRATION_LEGACY_MODE_ERROR", "Legacy mode reported a mode error")
	var legacy_pair_count: int = manager.get_scene_registry().get_point_count()
	var expected_pair_count := int(legacy_capture.get("point_count", 0)) + int(_resource_point_count(_second_node))
	if legacy_pair_count != expected_pair_count:
		_fail("GDGS_MIGRATION_LEGACY_PAIR_COUNT", "Legacy renderer did not accept both resources: %d != %d" % [legacy_pair_count, expected_pair_count])

	var evidence := {
		"schema": "gdgs-single-page-migration-probe-v1",
		"rendering_driver": RenderingServer.get_current_rendering_driver_name(),
		"rendering_method": RenderingServer.get_current_rendering_method(),
		"requested_size": requested_size,
		"source": {
			"path": source_path,
			"bytes": FileAccess.get_file_as_bytes(source_path).size(),
			"sha256": FileAccess.get_sha256(source_path)
		},
		"legacy_capture": legacy_capture,
		"single_page_capture": page_capture,
		"image_tolerance": IMAGE_TOLERANCE,
		"multi_resource_fail_closed": true,
		"legacy_accepts_both_resources": true
	}
	await _finish(output_path, evidence)

func _create_rig(size: Vector2i, source_path: String) -> void:
	_viewport = SubViewport.new()
	_viewport.name = "MigrationViewport"
	_viewport.size = size
	_viewport.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	_viewport.world_3d = World3D.new()
	root.add_child(_viewport)

	var scene_root := Node3D.new()
	_viewport.add_child(scene_root)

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
	camera.position = Vector3(-38.1558, -276.4515, 103.1599)
	camera.rotation_degrees = Vector3(46.6882, 8.5152, 0.0)
	scene_root.add_child(camera)

	_gaussian_node = GaussianNodeScript.new()
	_gaussian_node.name = "MigrationGaussian"
	_gaussian_node.source_path = source_path
	scene_root.add_child(_gaussian_node)

func _capture_phase(manager: Node, phase: String) -> Dictionary:
	await RenderingServer.frame_post_draw
	var image := _viewport.get_texture().get_image()
	if image == null or image.is_empty():
		_fail("GDGS_MIGRATION_CAPTURE_EMPTY", "Viewport capture failed for %s" % phase)
		return {}
	var registry_point_count := 0
	var page_count := 0
	if phase == "legacy_merge":
		registry_point_count = manager.get_scene_registry().get_point_count()
	else:
		registry_point_count = manager.get_page_registry().get_point_count()
		page_count = manager.get_page_registry().get_page_count()
	var image_path := ProjectSettings.globalize_path("res://tests/.artifacts/gpu-safety/single_page_%s.png" % phase)
	DirAccess.make_dir_recursive_absolute(image_path.get_base_dir())
	var save_error := image.save_png(image_path)
	return {
		"phase": phase,
		"renderer_mode": manager.get_renderer_mode(),
		"point_count": registry_point_count,
		"page_count": page_count,
		"aabb": _resource_aabb(),
		"image_path": image_path,
		"image_sha256": FileAccess.get_sha256(image_path) if save_error == OK else "",
		"image_save_error": save_error,
		"image": image
	}

func _resource_aabb() -> String:
	var active: Variant = _gaussian_node.call("get_active_gaussian")
	if not (active is Resource):
		return ""
	var aabb: AABB = active.get("aabb")
	return "%s|%s" % [aabb.position, aabb.size]

func _resource_point_count(node: Node) -> int:
	var active: Variant = node.call("get_active_gaussian")
	if not (active is Resource):
		return 0
	return int(active.get("point_count"))

func _wait_for_load(gaussian: Node) -> bool:
	var deadline := Time.get_ticks_usec() + LOAD_TIMEOUT_USEC
	while Time.get_ticks_usec() < deadline:
		await process_frame
		if int(gaussian.load_state) == 3:
			return true
		if int(gaussian.load_state) == 4:
			_fail(String(gaussian.last_error_id), String(gaussian.last_error))
			return false
	_fail("GDGS_MIGRATION_LOAD_TIMEOUT", "Gaussian source did not finish loading")
	return false

func _wait_frames(count: int) -> void:
	for _index in count:
		await process_frame

func _write_second_fixture(path: String) -> Error:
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
		"comment generated by gdgs single-page migration probe",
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
		var z := -8.0 - float(index % 4) * 0.05
		for value: float in [x, y, z, 0.35, 0.05, -0.15, 4.0, 1.2, 1.2, 1.2, 1.0, 0.0, 0.0, 0.0]:
			file.store_float(value)
	return OK

func _finish(output_path: String, evidence: Dictionary) -> void:
	if _gaussian_node != null and is_instance_valid(_gaussian_node):
		_gaussian_node.unload()
	if _shared_node != null and is_instance_valid(_shared_node):
		_shared_node.unload()
	if _second_node != null and is_instance_valid(_second_node):
		_second_node.unload()
	await _wait_frames(3)
	var report := evidence.duplicate(true)
	report["ok"] = _failures.is_empty()
	report["failures"] = _failures
	report["captured_at"] = Time.get_datetime_string_from_system(true)
	report["godot_version"] = Engine.get_version_info()
	report.erase("image")
	for phase_key: String in ["legacy_capture", "single_page_capture"]:
		if report.has(phase_key) and report[phase_key] is Dictionary:
			report[phase_key].erase("image")
	var write_error := _write_json(output_path, _json_ready(report))
	if write_error != OK:
		push_error("[gdgs-migration-probe] unable to write report: %s" % error_string(write_error))
		quit(1)
		return
	print("[gdgs-migration-probe] %s single_page_migration" % ("PASS" if _failures.is_empty() else "FAIL"))
	if not _failures.is_empty():
		for failure: String in _failures:
			push_error("[gdgs-migration-probe] %s" % failure)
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
