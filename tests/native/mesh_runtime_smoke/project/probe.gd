extends Node3D

const MAX_LOAD_FRAMES := 900
const MAX_UNLOAD_FRAMES := 300
const BASELINE_KEYS := [
	"cpu_bytes",
	"gpu_bytes",
	"geometry_bytes",
	"index_bytes",
	"material_metadata_bytes",
	"decoded_texture_bytes",
	"staging_bytes",
	"transition_bytes",
	"shared_gpu_bytes",
	"pending_retirement_bytes",
	"resident_tiles",
	"loading_tiles",
]

var _camera: Camera3D
var _georeference: Node3D
var _view: Node
var _target := Vector3.ZERO


func _ready() -> void:
	call_deferred("_run")


func _run() -> void:
	var pack_path := OS.get_environment("GDSPATIAL_MESH_RUNTIME_PCK")
	if (
		not pack_path.is_empty()
		and not ProjectSettings.load_resource_pack(pack_path, true)
	):
		_finish(false, {"failure": "mount_pck", "path": pack_path})
		return
	if not _create_scene_binding():
		_finish(false, {"failure": "scene_binding"})
		return
	var source_uri := OS.get_environment("GDSPATIAL_MESH_RUNTIME_SOURCE")
	if source_uri.is_empty():
		source_uri = "res://fixtures/tileset-glb.json"
	var mode := OS.get_environment("GDSPATIAL_MESH_RUNTIME_MODE")
	if mode.is_empty():
		mode = "basic"
	var result: Dictionary
	match mode:
		"basic":
			result = await _load_once(source_uri)
		"rebase":
			result = await _run_rebase(source_uri)
		"fallback":
			result = await _run_fallback(source_uri)
		"cancellation":
			result = await _run_cancellation(source_uri)
		"failure":
			result = await _run_failed_dependency(source_uri)
		"cache":
			result = await _run_cache(source_uri)
		"churn":
			result = await _run_churn(source_uri)
		_:
			result = {"passed": false, "failure": "unknown_mode", "mode": mode}
	result["mode"] = mode
	_finish(bool(result.get("passed", false)), result)


func _create_scene_binding() -> bool:
	for required: String in [
		"GDSpatialGeoreference3D",
		"GDSpatialView3D",
		"GDSpatialTileset3D",
	]:
		if not ClassDB.class_exists(required):
			push_error("GDSPATIAL_MESH_RUNTIME_CLASS_MISSING: " + required)
			return false
	_target = _target_from_environment()
	_camera = Camera3D.new()
	_camera.name = "Camera"
	_camera.current = true
	_camera.position = _target + Vector3(5.0, 0.0, 0.0)
	add_child(_camera)
	_camera.look_at(_target, Vector3.UP)

	var environment := Environment.new()
	environment.background_mode = Environment.BG_COLOR
	environment.background_color = Color(0.12, 0.14, 0.18, 1.0)
	environment.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	environment.ambient_light_color = Color.WHITE
	environment.ambient_light_energy = 1.0
	var world_environment := WorldEnvironment.new()
	world_environment.environment = environment
	add_child(world_environment)

	_georeference = ClassDB.instantiate("GDSpatialGeoreference3D")
	_georeference.name = "Georeference"
	add_child(_georeference)
	_georeference.set("origin_longitude_degrees", 0.0)
	_georeference.set("origin_latitude_degrees", 0.0)
	_georeference.set("origin_ellipsoidal_height_m", 0.0)
	if not bool(_georeference.call("apply_origin")):
		push_error(
			"GDSPATIAL_MESH_RUNTIME_GEOREFERENCE_FAILED: "
			+ JSON.stringify(_georeference.call("get_last_error"))
		)
		return false

	_view = ClassDB.instantiate("GDSpatialView3D")
	_view.name = "View"
	add_child(_view)
	_view.set("camera_path", NodePath("../Camera"))
	if not bool(_view.call("register_view")):
		push_error(
			"GDSPATIAL_MESH_RUNTIME_VIEW_FAILED: "
			+ JSON.stringify(_view.call("get_last_error"))
		)
		return false
	return true


func _target_from_environment() -> Vector3:
	var encoded := OS.get_environment("GDSPATIAL_MESH_RUNTIME_TARGET")
	var parts := encoded.split(",")
	if parts.size() != 3:
		return Vector3(0.0, 0.33, -0.33)
	return Vector3(float(parts[0]), float(parts[1]), float(parts[2]))


func _new_tileset(source_uri: String) -> Node3D:
	var tileset: Node3D = ClassDB.instantiate("GDSpatialTileset3D")
	tileset.name = "Tileset"
	add_child(tileset)
	tileset.set("source_uri", source_uri)
	tileset.set("georeference_path", NodePath("../Georeference"))
	if not bool(tileset.call("request_load")):
		tileset.queue_free()
		return null
	return tileset


func _wait_ready(tileset: Node3D) -> Dictionary:
	var frames := 0
	var admission_frame := -1
	var resident_frame := -1
	var retained_while_loading := false
	while frames < MAX_LOAD_FRAMES and not bool(
		tileset.call("is_first_content_ready")
	):
		await get_tree().process_frame
		frames += 1
		var stats: Dictionary = tileset.call("get_streaming_stats")
		if admission_frame < 0 and int(stats.get("cpu_bytes", 0)) > 0:
			admission_frame = frames
		if resident_frame < 0 and int(stats.get("resident_tiles", 0)) > 0:
			resident_frame = frames
		if (
			int(stats.get("loading_tiles", 0)) > 0
			and int(stats.get("resident_tiles", 0)) > 0
		):
			retained_while_loading = true
		if int(tileset.call("get_streaming_state")) == 4:
			return {
				"passed": false,
				"failure": "streaming_failed",
				"frames": frames,
				"stats": stats,
				"error": tileset.call("get_last_error"),
			}
	var stats: Dictionary = tileset.call("get_streaming_stats")
	return {
		"passed": bool(tileset.call("is_first_content_ready")),
		"frames": frames,
		"admission_frame": admission_frame,
		"resident_frame": resident_frame,
		"completion_gap_frames": resident_frame - admission_frame,
		"retained_while_loading": retained_while_loading,
		"stats": stats,
	}


func _unload_and_drain(tileset: Node3D) -> Dictionary:
	var started_us := Time.get_ticks_usec()
	var accepted := bool(tileset.call("unload"))
	var frames := 0
	var last_stats: Dictionary = tileset.call("get_streaming_stats")
	while frames < MAX_UNLOAD_FRAMES and int(
		tileset.call("get_streaming_state")
	) != 0:
		await get_tree().process_frame
		frames += 1
		last_stats = tileset.call("get_streaming_stats")
	var drained: Dictionary = tileset.call("get_streaming_stats")
	tileset.queue_free()
	await get_tree().process_frame
	await get_tree().process_frame
	var cleanup_elapsed_us := Time.get_ticks_usec() - started_us
	return {
		"passed": accepted and _is_baseline(drained),
		"accepted": accepted,
		"frames": frames,
		"cleanup_elapsed_us": cleanup_elapsed_us,
		"last_stats": last_stats,
		"drained": drained,
	}


func _is_baseline(stats: Dictionary) -> bool:
	for key: String in BASELINE_KEYS:
		if int(stats.get(key, -1)) != 0:
			return false
	return true


func _capture(path: String) -> Dictionary:
	if path.is_empty():
		return {"error": OK, "width": 0, "height": 0}
	var image := get_viewport().get_texture().get_image()
	return {
		"error": image.save_png(path),
		"width": image.get_width(),
		"height": image.get_height(),
	}


func _load_once(source_uri: String) -> Dictionary:
	var tileset := _new_tileset(source_uri)
	if tileset == null:
		return {"passed": false, "failure": "request_load"}
	var loaded := await _wait_ready(tileset)
	if not bool(loaded.get("passed", false)):
		tileset.queue_free()
		return loaded
	for _frame: int in range(8):
		await get_tree().process_frame
	var screenshot := _capture(
		OS.get_environment("GDSPATIAL_MESH_RUNTIME_SCREENSHOT")
	)
	var ready_stats: Dictionary = tileset.call("get_streaming_stats")
	var unloaded := await _unload_and_drain(tileset)
	var passed := (
		int(loaded.get("completion_gap_frames", -1)) >= 30
		and int(ready_stats.get("resident_tiles", 0)) >= 1
		and int(ready_stats.get("cpu_bytes", 0)) > 0
		and int(ready_stats.get("gpu_bytes", 0)) > 0
		and int(ready_stats.get("render_ready_publications", 0)) >= 1
		and int(ready_stats.get("loading_tiles", -1)) == 0
		and int(ready_stats.get("geometry_bytes", 0)) > 0
		and int(ready_stats.get("index_bytes", 0)) > 0
		and int(ready_stats.get("staging_bytes", 0)) > 0
		and int(ready_stats.get("transition_bytes", 0)) > 0
		and int(ready_stats.get("temporary_peak_bytes", 0)) > 0
		and int(ready_stats.get("total_worker_prepare_us", -1)) >= 0
		and int(ready_stats.get("total_main_prepare_us", -1)) >= 0
		and int(ready_stats.get("total_upload_completion_us", -1)) >= 0
		and int(screenshot.get("error", FAILED)) == OK
		and bool(unloaded.get("passed", false))
	)
	return {
		"passed": passed,
		"schema": "gdspatial-mesh-runtime-probe-v2",
		"source": source_uri,
		"load": loaded,
		"ready_stats": ready_stats,
		"unload": unloaded,
		"screenshot": screenshot,
	}


func _run_rebase(source_uri: String) -> Dictionary:
	var tileset := _new_tileset(source_uri)
	if tileset == null:
		return {"passed": false, "failure": "request_load"}
	var loaded := await _wait_ready(tileset)
	if not bool(loaded.get("passed", false)):
		tileset.queue_free()
		return loaded
	for _frame in range(8):
		await get_tree().process_frame
	var before_stats: Dictionary = tileset.call("get_streaming_stats")
	var prefix := OS.get_environment("GDSPATIAL_MESH_RUNTIME_SCREENSHOT")
	var before_image := _capture(prefix + ".before.png")
	var rebase_generation_before := int(
		_georeference.call("get_origin_rebase_generation")
	)
	if not bool(_georeference.call("rebase_origin", 10.0, 0.0, 0.0)):
		tileset.queue_free()
		return {"passed": false, "failure": "rebase"}
	_target -= Vector3(10.0, 0.0, 0.0)
	_camera.position -= Vector3(10.0, 0.0, 0.0)
	_camera.look_at(_target, Vector3.UP)
	for _frame in range(12):
		await get_tree().process_frame
	var after_stats: Dictionary = tileset.call("get_streaming_stats")
	var after_image := _capture(prefix + ".after.png")
	var rebase_generation_after := int(
		_georeference.call("get_origin_rebase_generation")
	)
	var unloaded := await _unload_and_drain(tileset)
	var passed := (
		rebase_generation_after == rebase_generation_before + 1
		and int(after_stats.get("resident_tiles", 0)) >= 1
		and int(after_stats.get("mesh_cache_builds", -1))
			== int(before_stats.get("mesh_cache_builds", -2))
		and int(after_stats.get("mesh_cache_hits", -1))
			== int(before_stats.get("mesh_cache_hits", -2))
		and int(after_stats.get("total_worker_prepare_us", -1))
			== int(before_stats.get("total_worker_prepare_us", -2))
		and int(after_stats.get("total_main_prepare_us", -1))
			== int(before_stats.get("total_main_prepare_us", -2))
		and int(after_stats.get("total_upload_completion_us", -1))
			== int(before_stats.get("total_upload_completion_us", -2))
		and int(before_image.get("error", FAILED)) == OK
		and int(after_image.get("error", FAILED)) == OK
		and bool(unloaded.get("passed", false))
	)
	return {
		"passed": passed,
		"schema": "gdspatial-mesh-rebase-probe-v1",
		"source": source_uri,
		"generation_before": rebase_generation_before,
		"generation_after": rebase_generation_after,
		"before_stats": before_stats,
		"after_stats": after_stats,
		"before_image": before_image,
		"after_image": after_image,
		"unload": unloaded,
	}


func _run_fallback(source_uri: String) -> Dictionary:
	ProjectSettings.set_setting(
		"gdspatial/testing/mesh_first_completion_delay_frames",
		0
	)
	ProjectSettings.set_setting(
		"gdspatial/testing/mesh_completion_delay_frames",
		32
	)
	var tileset := _new_tileset(source_uri)
	if tileset == null:
		return {"passed": false, "failure": "request_load"}
	var parent := await _wait_ready(tileset)
	if not bool(parent.get("passed", false)):
		tileset.queue_free()
		return parent
	var parent_stats: Dictionary = tileset.call("get_streaming_stats")
	_target = Vector3(103.0, 2.0, -0.5)
	_camera.position = _target + Vector3(5.0, 0.0, 0.0)
	_camera.look_at(_target, Vector3.UP)
	var retained_frames := 0
	var child_ready := false
	var final_stats: Dictionary = parent_stats
	for _frame in range(MAX_LOAD_FRAMES):
		await get_tree().process_frame
		final_stats = tileset.call("get_streaming_stats")
		if (
			int(final_stats.get("loading_tiles", 0)) > 0
			and int(final_stats.get("resident_tiles", 0)) >= 1
		):
			retained_frames += 1
		if (
			int(final_stats.get("render_ready_publications", 0)) >= 2
			and int(final_stats.get("loading_tiles", 0)) == 0
		):
			child_ready = true
			break
	var unloaded := await _unload_and_drain(tileset)
	var replace_mode := source_uri.contains("fallback-replace")
	var delayed_fallback_passed := (
		(
			replace_mode
			and int(parent.get("completion_gap_frames", -1)) >= 30
			and int(final_stats.get("resident_tiles", 0)) == 1
		)
		or (not replace_mode and retained_frames >= 30)
	)
	return {
		"passed": (
			int(parent_stats.get("resident_tiles", 0)) >= 1
			and delayed_fallback_passed
			and child_ready
			and int(final_stats.get("render_ready_publications", 0)) >= 2
			and int(final_stats.get("loading_tiles", -1)) == 0
			and bool(unloaded.get("passed", false))
		),
		"schema": "gdspatial-mesh-fallback-probe-v1",
		"source": source_uri,
		"parent": parent,
		"parent_stats": parent_stats,
		"retained_frames": retained_frames,
		"replace_mode": replace_mode,
		"delayed_fallback_passed": delayed_fallback_passed,
		"child_ready": child_ready,
		"final_stats": final_stats,
		"unload": unloaded,
	}


func _run_cancellation(source_uri: String) -> Dictionary:
	ProjectSettings.set_setting(
		"gdspatial/testing/mesh_completion_delay_frames",
		120
	)
	var immediate := _new_tileset(source_uri)
	if immediate == null:
		return {"passed": false, "failure": "immediate_request"}
	var immediate_unload := await _unload_and_drain(immediate)
	var during := _new_tileset(source_uri)
	if during == null:
		return {"passed": false, "failure": "during_request"}
	var during_stats: Dictionary = {}
	for _frame in range(MAX_LOAD_FRAMES):
		await get_tree().process_frame
		during_stats = during.call("get_streaming_stats")
		if (
			int(during_stats.get("cpu_bytes", 0)) > 0
			and int(during_stats.get("resident_tiles", 0)) == 0
		):
			break
	var during_unload := await _unload_and_drain(during)

	var destroyed := _new_tileset(source_uri)
	if destroyed == null:
		return {"passed": false, "failure": "destroy_request"}
	var destroy_prepared := false
	for _frame in range(MAX_LOAD_FRAMES):
		await get_tree().process_frame
		var stats: Dictionary = destroyed.call("get_streaming_stats")
		if (
			int(stats.get("cpu_bytes", 0)) > 0
			and int(stats.get("resident_tiles", 0)) == 0
		):
			destroy_prepared = true
			break
	destroyed.queue_free()
	for _frame in range(160):
		await get_tree().process_frame

	ProjectSettings.set_setting(
		"gdspatial/testing/mesh_completion_delay_frames",
		0
	)
	var successor := _new_tileset(source_uri)
	if successor == null:
		return {"passed": false, "failure": "successor_request"}
	var successor_loaded := await _wait_ready(successor)
	var successor_unload := await _unload_and_drain(successor)
	return {
		"passed": (
			bool(immediate_unload.get("passed", false))
			and int(during_stats.get("cpu_bytes", 0)) > 0
			and int(during_stats.get("resident_tiles", -1)) == 0
			and bool(during_unload.get("passed", false))
			and destroy_prepared
			and bool(successor_loaded.get("passed", false))
			and bool(successor_unload.get("passed", false))
		),
		"schema": "gdspatial-mesh-cancellation-probe-v1",
		"source": source_uri,
		"immediate_unload": immediate_unload,
		"during_stats": during_stats,
		"during_unload": during_unload,
		"destroy_prepared": destroy_prepared,
		"successor": successor_loaded,
		"successor_unload": successor_unload,
	}


func _run_failed_dependency(source_uri: String) -> Dictionary:
	ProjectSettings.set_setting(
		"gdspatial/testing/mesh_completion_delay_frames",
		0
	)
	var tileset := _new_tileset(source_uri)
	if tileset == null:
		return {"passed": false, "failure": "request_load"}
	var observed: Dictionary = {}
	var failed := false
	for _frame in range(MAX_LOAD_FRAMES):
		await get_tree().process_frame
		observed = tileset.call("get_streaming_stats")
		if int(observed.get("failed_tiles", 0)) > 0:
			failed = true
			break
	var unloaded := await _unload_and_drain(tileset)
	return {
		"passed": (
			failed
			and int(observed.get("resident_tiles", -1)) == 0
			and int(observed.get("render_ready_publications", -1)) == 0
			and bool(unloaded.get("passed", false))
		),
		"schema": "gdspatial-mesh-failed-dependency-probe-v1",
		"source": source_uri,
		"observed": observed,
		"unload": unloaded,
	}


func _run_cache(source_uri: String) -> Dictionary:
	ProjectSettings.set_setting(
		"gdspatial/testing/mesh_completion_delay_frames",
		0
	)
	var first := _new_tileset(source_uri)
	var second := _new_tileset(source_uri)
	if first == null or second == null:
		return {"passed": false, "failure": "request_load"}
	var first_loaded := await _wait_ready(first)
	var second_loaded := await _wait_ready(second)
	var first_stats: Dictionary = first.call("get_streaming_stats")
	var second_stats: Dictionary = second.call("get_streaming_stats")
	var builds_before_final_release := int(
		second_stats.get("mesh_cache_builds", 0)
	)
	var hits_before_final_release := int(
		second_stats.get("mesh_cache_hits", 0)
	)
	var first_unload := await _unload_and_drain(first)
	var second_alive: Dictionary = second.call("get_streaming_stats")
	var second_unload := await _unload_and_drain(second)

	var third := _new_tileset(source_uri)
	if third == null:
		return {"passed": false, "failure": "third_request"}
	var third_loaded := await _wait_ready(third)
	var third_stats: Dictionary = third.call("get_streaming_stats")
	var third_unload := await _unload_and_drain(third)
	return {
		"passed": (
			bool(first_loaded.get("passed", false))
			and bool(second_loaded.get("passed", false))
			and hits_before_final_release >= 1
			and int(second_stats.get("shared_gpu_bytes", 0)) > 0
			and bool(first_unload.get("passed", false))
			and int(second_alive.get("resident_tiles", 0)) >= 1
			and bool(second_unload.get("passed", false))
			and bool(third_loaded.get("passed", false))
			and int(third_stats.get("mesh_cache_builds", 0))
				> builds_before_final_release
			and bool(third_unload.get("passed", false))
		),
		"schema": "gdspatial-mesh-cache-probe-v1",
		"source": source_uri,
		"first_stats": first_stats,
		"second_stats": second_stats,
		"second_after_first_release": second_alive,
		"third_stats": third_stats,
		"first_unload": first_unload,
		"second_unload": second_unload,
		"third_unload": third_unload,
	}


func _run_churn(source_uri: String) -> Dictionary:
	ProjectSettings.set_setting(
		"gdspatial/testing/mesh_completion_delay_frames",
		0
	)
	var iterations := int(
		OS.get_environment("GDSPATIAL_MESH_RUNTIME_ITERATIONS")
	)
	if iterations <= 0:
		iterations = 100
	var maxima := {
		"cpu_bytes": 0,
		"gpu_bytes": 0,
		"staging_bytes": 0,
		"pending_retirement_bytes": 0,
		"load_frames": 0,
		"unload_frames": 0,
		"worker_prepare_us": 0,
		"main_prepare_us": 0,
		"upload_completion_us": 0,
		"cleanup_us": 0,
	}
	for iteration in range(iterations):
		var tileset := _new_tileset(source_uri)
		if tileset == null:
			return {
				"passed": false,
				"failure": "request_load",
				"iteration": iteration,
			}
		var loaded := await _wait_ready(tileset)
		if not bool(loaded.get("passed", false)):
			tileset.queue_free()
			loaded["iteration"] = iteration
			return loaded
		var stats: Dictionary = tileset.call("get_streaming_stats")
		for key: String in [
			"cpu_bytes",
			"gpu_bytes",
			"staging_bytes",
			"pending_retirement_bytes",
		]:
			maxima[key] = maxi(int(maxima[key]), int(stats.get(key, 0)))
		maxima["load_frames"] = maxi(
			int(maxima["load_frames"]), int(loaded.get("frames", 0))
		)
		maxima["worker_prepare_us"] = maxi(
			int(maxima["worker_prepare_us"]),
			int(stats.get("max_worker_prepare_us", 0))
		)
		maxima["main_prepare_us"] = maxi(
			int(maxima["main_prepare_us"]),
			int(stats.get("max_main_prepare_us", 0))
		)
		maxima["upload_completion_us"] = maxi(
			int(maxima["upload_completion_us"]),
			int(stats.get("max_upload_completion_us", 0))
		)
		var unloaded := await _unload_and_drain(tileset)
		if not bool(unloaded.get("passed", false)):
			return {
				"passed": false,
				"failure": "unload",
				"iteration": iteration,
				"unload": unloaded,
			}
		maxima["unload_frames"] = maxi(
			int(maxima["unload_frames"]),
			int(unloaded.get("frames", 0))
		)
		maxima["cleanup_us"] = maxi(
			int(maxima["cleanup_us"]),
			int(unloaded.get("cleanup_elapsed_us", 0))
		)
	return {
		"passed": true,
		"schema": "gdspatial-mesh-churn-probe-v1",
		"source": source_uri,
		"iterations": iterations,
		"maxima": maxima,
	}


func _finish(passed: bool, result: Dictionary) -> void:
	print("[gdspatial-mesh-runtime] JSON " + JSON.stringify(result))
	if passed:
		print("[gdspatial-mesh-runtime] PASS")
		get_tree().quit(0)
	else:
		push_error("[gdspatial-mesh-runtime] FAIL " + JSON.stringify(result))
		get_tree().quit(1)
