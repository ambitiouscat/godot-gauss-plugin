extends SceneTree

const SCENE_PATH := "res://legacy-ldg-visual-test.tscn"
const STREAMING_STATE_FAILED := 4
const INITIAL_READY_TIMEOUT_MSEC := 30_000
const TIMEOUT_MSEC := 90_000
const MINIMUM_NEAR_DWELL_MSEC := 30_000
const REQUIRED_ACTIVE_SPLATS := 100_000
const REQUIRED_STABLE_SAMPLES := 10

var _scene: Node
var _streaming_failure: Dictionary = {}


func _initialize() -> void:
	call_deferred("_run")


func _run() -> void:
	var report := {
		"schema": "gdgs-v4-near-refinement-probe-v1",
		"scene": SCENE_PATH,
		"rendering_driver": (
			RenderingServer.get_current_rendering_driver_name()
		),
		"rendering_method": RenderingServer.get_current_rendering_method(),
		"timeout_msec": TIMEOUT_MSEC,
		"minimum_near_dwell_msec": MINIMUM_NEAR_DWELL_MSEC,
		"initial_ready_timeout_msec": INITIAL_READY_TIMEOUT_MSEC,
		"initial_ready_elapsed_msec": 0,
		"required_active_splats": REQUIRED_ACTIVE_SPLATS,
		"required_stable_samples": REQUIRED_STABLE_SAMPLES,
		"elapsed_msec": 0,
		"samples": 0,
		"profile_identity": "",
		"range_requests_started": 0,
		"range_requests_completed": 0,
		"range_requests_failed": 0,
		"range_stale_completions": 0,
		"active_chunks": 0,
		"active_splats": 0,
		"refinement_plans": 0,
		"swap_submissions": 0,
		"swap_commits": 0,
		"swap_rollbacks": 0,
		"pair_denials": 0,
		"budget_denials": 0,
		"streaming_state": -1,
		"last_error": {},
		"streaming_failure": {},
		"failure": "",
		"passed": false,
	}

	var packed := load(SCENE_PATH) as PackedScene
	if packed == null:
		await _finish(report, "scene_load_failed")
		return
	_scene = packed.instantiate()
	if _scene == null:
		await _finish(report, "scene_instantiate_failed")
		return
	root.add_child(_scene)
	await process_frame

	if (
		not _scene.has_method("_ensure_runtime")
		or not _scene.has_method("_on_load_pressed")
	):
		await _finish(report, "load_entrypoint_missing")
		return
	if not bool(_scene.call("_ensure_runtime")):
		await _finish(report, "runtime_creation_failed")
		return
	await process_frame

	var tileset: Object = _scene.get("_tileset")
	if tileset == null or not is_instance_valid(tileset):
		await _finish(report, "tileset_not_created")
		return
	if tileset.has_signal("streaming_failed"):
		tileset.connect("streaming_failed", _on_streaming_failed)
	_scene.call("_on_load_pressed")

	var initial_started_msec := Time.get_ticks_msec()
	while (
		Time.get_ticks_msec() - initial_started_msec
		< INITIAL_READY_TIMEOUT_MSEC
	):
		await process_frame
		var initial_stats: Dictionary = tileset.call("get_streaming_stats")
		_update_report(report, tileset, initial_stats)
		if (
			bool(tileset.call("is_root_ready"))
			and bool(tileset.call("is_first_content_ready"))
		):
			break
		if int(report["streaming_state"]) == STREAMING_STATE_FAILED:
			report["initial_ready_elapsed_msec"] = (
				Time.get_ticks_msec() - initial_started_msec
			)
			await _finish(report, "initial_streaming_state_failed")
			return
		if not _streaming_failure.is_empty():
			report["initial_ready_elapsed_msec"] = (
				Time.get_ticks_msec() - initial_started_msec
			)
			report["streaming_failure"] = _streaming_failure
			await _finish(report, "initial_streaming_failed_signal")
			return
	report["initial_ready_elapsed_msec"] = (
		Time.get_ticks_msec() - initial_started_msec
	)
	if (
		not bool(tileset.call("is_root_ready"))
		or not bool(tileset.call("is_first_content_ready"))
	):
		await _finish(report, "initial_content_timeout")
		return

	var near_event := InputEventKey.new()
	near_event.keycode = KEY_4
	near_event.pressed = true
	_scene.call("_input", near_event)

	var started_msec := Time.get_ticks_msec()
	var stable_samples := 0
	while Time.get_ticks_msec() - started_msec < TIMEOUT_MSEC:
		await process_frame
		var elapsed_msec := Time.get_ticks_msec() - started_msec
		var stats: Dictionary = tileset.call("get_streaming_stats")
		_update_report(report, tileset, stats)
		report["samples"] = int(report["samples"]) + 1
		var profile_ok := String(report["profile_identity"]).ends_with(".v4")
		var range_ok := int(report["range_requests_failed"]) == 0
		var commit_ok := int(report["swap_commits"]) > 0
		var splats_ok := int(report["active_splats"]) > REQUIRED_ACTIVE_SPLATS
		if (
			elapsed_msec >= MINIMUM_NEAR_DWELL_MSEC
			and profile_ok
			and range_ok
			and commit_ok
			and splats_ok
		):
			stable_samples += 1
			if stable_samples >= REQUIRED_STABLE_SAMPLES:
				report["elapsed_msec"] = elapsed_msec
				report["passed"] = true
				await _finish(report, "")
				return
		else:
			stable_samples = 0
		if int(report["streaming_state"]) == STREAMING_STATE_FAILED:
			report["elapsed_msec"] = Time.get_ticks_msec() - started_msec
			await _finish(report, "streaming_state_failed")
			return
		if not _streaming_failure.is_empty():
			report["elapsed_msec"] = Time.get_ticks_msec() - started_msec
			report["streaming_failure"] = _streaming_failure
			await _finish(report, "streaming_failed_signal")
			return

	report["elapsed_msec"] = Time.get_ticks_msec() - started_msec
	await _finish(report, "near_refinement_timeout")


func _update_report(
	report: Dictionary,
	tileset: Object,
	stats: Dictionary
) -> void:
	var profile: Dictionary = stats.get("gaussian_streaming_profile", {})
	report["profile_identity"] = String(profile.get("profile_identity", ""))
	report["range_requests_started"] = int(
		stats.get("hierarchical_range_requests_started", 0)
	)
	report["range_requests_completed"] = int(
		stats.get("hierarchical_range_requests_completed", 0)
	)
	report["range_requests_failed"] = int(
		stats.get("hierarchical_range_requests_failed", 0)
	)
	report["range_stale_completions"] = int(
		stats.get("hierarchical_range_stale_completions", 0)
	)
	report["active_chunks"] = int(stats.get("hierarchical_active_chunks", 0))
	report["active_splats"] = int(stats.get("hierarchical_active_splats", 0))
	report["refinement_plans"] = int(
		stats.get("hierarchical_refinement_plans", 0)
	)
	report["swap_submissions"] = int(
		stats.get("hierarchical_swap_submissions", 0)
	)
	report["swap_commits"] = int(stats.get("hierarchical_swap_commits", 0))
	report["swap_rollbacks"] = int(
		stats.get("hierarchical_swap_rollbacks", 0)
	)
	report["pair_denials"] = int(stats.get("hierarchical_pair_denials", 0))
	report["budget_denials"] = int(
		stats.get("hierarchical_refinement_budget_denials", 0)
	)
	report["streaming_state"] = int(tileset.call("get_streaming_state"))
	report["last_error"] = Dictionary(tileset.call("get_last_error"))


func _on_streaming_failed(error: Dictionary) -> void:
	_streaming_failure = error.duplicate(true)


func _finish(report: Dictionary, failure: String) -> void:
	if not failure.is_empty():
		report["failure"] = failure
		report["passed"] = false
	var output_path := _output_path()
	var output := FileAccess.open(output_path, FileAccess.WRITE)
	if output == null:
		push_error("Unable to open v4 probe report: %s" % output_path)
		quit(1)
		return
	output.store_string(JSON.stringify(report, "  "))
	output.close()
	print("GDGS_V4_NEAR_REFINEMENT_REPORT %s" % JSON.stringify(report))
	if is_instance_valid(_scene):
		_scene.queue_free()
	await process_frame
	quit(0 if bool(report["passed"]) else 1)


func _output_path() -> String:
	for argument in OS.get_cmdline_user_args():
		if argument.begins_with("--output="):
			return argument.trim_prefix("--output=")
	return "user://v4_near_refinement_probe.json"
