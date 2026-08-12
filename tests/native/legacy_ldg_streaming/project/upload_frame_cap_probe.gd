extends "res://probe.gd"

const UPLOAD_FRAME_CAP_BYTES := 1_048_576

var _render_operation_pending := false
var _render_operation_result: Dictionary = {}


func _ready() -> void:
	call_deferred("_run_upload_frame_cap")


func _run_upload_frame_cap() -> void:
	var failures: Array[String] = []
	var report := {
		"schema": "gdspatial-legacy-ldg-upload-frame-cap-v1",
		"source_uri": SOURCE_URI,
		"runtime_process_id": OS.get_process_id(),
		"runtime_run_id": OS.get_environment(
			"GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID"
		),
		"configured": {},
		"root_baseline": {},
		"streaming": {},
		"unload": {},
		"failures": failures,
		"passed": false,
	}
	if not _create_scene(failures):
		await _finish(report, failures)
		return
	var configured := await _configure_upload_limit()
	report["configured"] = configured
	if not bool(configured.get("accepted", false)):
		failures.push_back(
			"upload/frame boundary rejected: %s"
			% JSON.stringify(configured)
		)
		await _finish(report, failures)
		return

	_tileset = ClassDB.instantiate("GDSpatialTileset3D")
	_tileset.name = "LegacyLdgUploadFrameCapTileset"
	add_child(_tileset)
	_tileset.set("source_uri", SOURCE_URI)
	_tileset.set("georeference_path", NodePath("../Georeference"))
	if not bool(_tileset.call("request_load")):
		failures.push_back(
			"request_load rejected: %s"
			% JSON.stringify(_tileset.call("get_last_error"))
		)
		await _finish(report, failures)
		return
	var root_frames := 0
	while (
		root_frames < MAX_ROOT_FRAMES
		and not bool(_tileset.call("is_root_ready"))
		and int(_tileset.call("get_streaming_state")) != 4
	):
		await get_tree().process_frame
		root_frames += 1
	var root_stats: Dictionary = _tileset.call("get_streaming_stats")
	report["root_baseline"] = {
		"frames": root_frames,
		"stats": root_stats,
	}
	if (
		not bool(_tileset.call("is_root_ready"))
		or int(root_stats.get("content_io_started_count", -1)) != 0
		or int(root_stats.get("converter_invocation_count", -1)) != 0
	):
		failures.push_back("upload/frame probe violated lazy root loading")
	if not failures.is_empty() or not _register_view(failures):
		await _finish(report, failures)
		return

	var ready_frames := 0
	var stats: Dictionary = {}
	var manager = null
	var residency: Dictionary = {}
	while (
		ready_frames < MAX_READY_FRAMES
		and int(_tileset.call("get_streaming_state")) != 4
	):
		await get_tree().process_frame
		ready_frames += 1
		stats = _tileset.call("get_streaming_stats")
		manager = GaussianRenderManagerScript.get_instance()
		residency = (
			manager.get_residency_snapshot()
			if manager != null
			else {}
		)
		if (
			bool(_tileset.call("is_first_content_ready"))
			and _telemetry_ready(stats)
			and int(residency.get("ready_page_count", 0)) == 5
		):
			break
	manager = GaussianRenderManagerScript.get_instance()
	residency = (
		manager.get_residency_snapshot()
		if manager != null
		else {}
	)
	var native: Dictionary = residency.get("native_snapshot", {})
	report["streaming"] = {
		"frames": ready_frames,
		"stats": stats,
		"residency": residency,
	}
	if (
		not bool(_tileset.call("is_first_content_ready"))
		or not _telemetry_ready(stats)
		or int(residency.get("ready_page_count", 0)) != 5
	):
		failures.push_back(
			"upload/frame throttled selected set never settled"
		)
	if (
		int(stats.get("content_io_started_count", -1)) != 5
		or int(stats.get("converter_invocation_count", -1)) != 5
		or int(stats.get("budget_denials", -1)) != 0
	):
		failures.push_back("upload/frame run did not retain the frozen far set")
	if (
		int(native.get("configured_upload_bytes_per_frame", -1))
			!= UPLOAD_FRAME_CAP_BYTES
		or int(native.get("upload_peak_frame_submitted_bytes", -1))
			> UPLOAD_FRAME_CAP_BYTES
		or int(native.get("upload_peak_frame_submitted_bytes", -1)) <= 0
		or int(native.get("upload_frames_submitted", -1)) <= 5
	):
		failures.push_back(
			"native upload/frame accounting exceeded or bypassed the cap"
		)
	if (
		int(native.get("physical_attribute_upload_count", -1)) != 5
		or int(native.get("physical_attribute_upload_bytes", -1))
			!= int(stats.get("gpu_bytes", -2))
	):
		failures.push_back("physical uploads do not match five admitted pages")

	var unload_ok := bool(_tileset.call("unload"))
	var unload_frames := 0
	var drained_residency: Dictionary = {}
	while unload_frames < MAX_UNLOAD_FRAMES:
		await get_tree().process_frame
		unload_frames += 1
		drained_residency = (
			manager.get_residency_snapshot()
			if manager != null
			else {}
		)
		var current_native: Dictionary = (
			drained_residency.get("native_snapshot", {})
		)
		if (
			int(_tileset.call("get_streaming_state")) == 0
			and int(drained_residency.get("page_count", -1)) == 0
			and int(
				drained_residency.get(
					"retiring_page_count",
					-1
				)
			) == 0
			and int(current_native.get("page_count", -1)) == 0
			and int(
				current_native.get(
					"physical_retiring_page_count",
					-1
				)
			) == 0
			and int(
				current_native.get(
					"pending_completion_proofs",
					-1
				)
			) == 0
		):
			break
	var drained: Dictionary = _tileset.call("get_streaming_stats")
	drained_residency = (
		manager.get_residency_snapshot()
		if manager != null
		else {}
	)
	var drained_native: Dictionary = drained_residency.get(
		"native_snapshot",
		{}
	)
	report["unload"] = {
		"accepted": unload_ok,
		"frames": unload_frames,
		"state": int(_tileset.call("get_streaming_state")),
		"stats": drained,
		"residency": drained_residency,
	}
	if (
		not unload_ok
		or int(_tileset.call("get_streaming_state")) != 0
		or int(drained.get("cpu_bytes", -1)) != 0
		or int(drained.get("gpu_bytes", -1)) != 0
		or int(drained.get("staging_bytes", -1)) != 0
		or int(drained.get("transition_bytes", -1)) != 0
		or int(drained_native.get("page_count", -1)) != 0
		or int(
			drained_native.get(
				"physical_retiring_page_count",
				-1
			)
		) != 0
	):
		failures.push_back("upload/frame unload did not return to baseline")
	await _finish(report, failures)


func _configure_upload_limit() -> Dictionary:
	_render_operation_pending = true
	_render_operation_result = {}
	RenderingServer.call_on_render_thread(
		_configure_upload_limit_on_render_thread
	)
	var frames := 0
	while _render_operation_pending and frames < 600:
		await get_tree().process_frame
		frames += 1
	if _render_operation_pending:
		_render_operation_pending = false
		return {
			"accepted": false,
			"status": "RENDER_OPERATION_TIMEOUT",
		}
	return _render_operation_result.duplicate(true)


func _configure_upload_limit_on_render_thread() -> void:
	var result := {
		"accepted": false,
		"status": "NATIVE_RUNTIME_MISSING",
	}
	if Engine.has_singleton(&"GDSpatialGaussianRuntimeInternal"):
		var runtime = Engine.get_singleton(
			&"GDSpatialGaussianRuntimeInternal"
		)
		result = runtime.call(
			&"configure_upload_frame_limit_for_test",
			"GodotRenderingServer.main",
			UPLOAD_FRAME_CAP_BYTES
		)
	call_deferred("_complete_upload_limit", result)


func _complete_upload_limit(result: Dictionary) -> void:
	_render_operation_result = result.duplicate(true)
	_render_operation_pending = false
