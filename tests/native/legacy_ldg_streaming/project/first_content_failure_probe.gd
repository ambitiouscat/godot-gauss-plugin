extends "res://probe.gd"

const MAX_FAILURE_FRAMES := 1800
const MAX_FAILURE_DRAIN_FRAMES := 600
const FAILURE_DWELL_FRAMES := 60

var _render_operation_pending := false
var _render_operation_result: Dictionary = {}


func _ready() -> void:
	call_deferred("_run_first_content_failure")


func _run_first_content_failure() -> void:
	var failures: Array[String] = []
	var scenario := OS.get_environment(
		"GDSPATIAL_LEGACY_LDG_FAILURE_SCENARIO"
	)
	var report := {
		"schema": "gdspatial-legacy-ldg-first-content-failure-v1",
		"scenario": scenario,
		"source_uri": SOURCE_URI,
		"runtime_process_id": OS.get_process_id(),
		"runtime_run_id": OS.get_environment(
			"GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID"
		),
		"root_baseline": {},
		"failure": {},
		"unchanged_dwell": {},
		"unload": {},
		"failures": failures,
		"passed": false,
	}
	if scenario not in [
		"request",
		"decoded",
		"staging",
		"gpu",
		"transition",
		"page",
		"renderer_transition",
		"workspace",
	]:
		failures.push_back("unsupported failure scenario: " + scenario)
		await _finish(report, failures)
		return
	if not _create_scene(failures):
		await _finish(report, failures)
		return
	if scenario in ["page", "renderer_transition", "workspace"]:
		var configured := await _configure_renderer_boundary(scenario)
		report["renderer_budget"] = configured
		if not bool(configured.get("accepted", false)):
			failures.push_back(
				"renderer budget boundary rejected: %s"
				% JSON.stringify(configured)
			)
			await _finish(report, failures)
			return

	_tileset = ClassDB.instantiate("GDSpatialTileset3D")
	_tileset.name = "LegacyLdgFirstContentFailureTileset"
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
		"root_ready": bool(_tileset.call("is_root_ready")),
		"first_content_ready":
			bool(_tileset.call("is_first_content_ready")),
		"stats": root_stats,
	}
	if not bool(_tileset.call("is_root_ready")):
		failures.push_back("root metadata did not become ready")
	if bool(_tileset.call("is_first_content_ready")):
		failures.push_back("root metadata phase published content readiness")
	if Array(root_stats.get("approved_content", [])).size() != 39:
		failures.push_back("root metadata did not expose exactly 39 URIs")
	for key: String in [
		"content_io_started_count",
		"successful_content_io_count",
		"converter_invocation_count",
		"converter_success_count",
		"cpu_bytes",
		"gpu_bytes",
		"staging_bytes",
		"transition_bytes",
	]:
		if int(root_stats.get(key, -1)) != 0:
			failures.push_back(
				"root-only baseline is eager for %s: %s"
				% [key, root_stats.get(key)]
			)
	if not failures.is_empty() or not _register_view(failures):
		await _finish(report, failures)
		return

	var failure_frames := 0
	var failure_stats: Dictionary = {}
	while (
		failure_frames < MAX_FAILURE_FRAMES
		and int(_tileset.call("get_streaming_state")) != 4
	):
		await get_tree().process_frame
		failure_frames += 1
		failure_stats = _tileset.call("get_streaming_stats")
		if bool(
			failure_stats.get(
				"first_content_failure_active",
				false
			)
		):
			break
	var drain_frames := 0
	while (
		drain_frames < MAX_FAILURE_DRAIN_FRAMES
		and not _failure_quiescent(failure_stats)
	):
		await get_tree().process_frame
		drain_frames += 1
		failure_stats = _tileset.call("get_streaming_stats")
	if not _failure_quiescent(failure_stats):
		failures.push_back(
			"first-content failure did not drain issued work before unload"
		)
	var last_error: Dictionary = _tileset.call("get_last_error")
	var manager = GaussianRenderManagerScript.get_instance()
	var failure_residency: Dictionary = (
		manager.get_residency_snapshot()
		if manager != null
		else {}
	)
	report["failure"] = {
		"frames": failure_frames,
		"drain_frames": drain_frames,
		"state": int(_tileset.call("get_streaming_state")),
		"root_ready": bool(_tileset.call("is_root_ready")),
		"first_content_ready":
			bool(_tileset.call("is_first_content_ready")),
		"last_error": last_error,
		"stats": failure_stats,
		"manager_exists": manager != null,
		"residency": failure_residency,
	}
	if not bool(
		failure_stats.get("first_content_failure_active", false)
	):
		failures.push_back("first-content failure did not latch")
	if (
		String(
			failure_stats.get("first_content_failure_code", "")
		) != "BUDGET_EXCEEDED"
		or String(last_error.get("code", "")) != "BUDGET_EXCEEDED"
	):
		failures.push_back("first-content failure did not report BUDGET_EXCEEDED")
	if (
		int(_tileset.call("get_streaming_state")) != 2
		or not bool(_tileset.call("is_root_ready"))
		or bool(_tileset.call("is_first_content_ready"))
		or bool(failure_stats.get("root_render_ready", true))
	):
		failures.push_back(
			"failure corrupted root/streaming/readiness state"
		)
	if (
		int(failure_stats.get("resident_tiles", -1)) != 0
		or int(failure_stats.get("render_ready_publications", -1)) != 0
	):
		failures.push_back("denied first content became renderable")
	if scenario == "request":
		if (
			int(failure_stats.get("request_budget_denials", 0)) <= 0
			or int(failure_stats.get("content_io_started_count", -1)) != 0
			or int(failure_stats.get("converter_invocation_count", -1)) != 0
			or int(failure_stats.get("predecode_budget_claims", -1)) != 0
		):
			failures.push_back(
				"request admission denial crossed the source-I/O boundary"
			)
	elif scenario in ["decoded", "staging", "gpu", "transition"]:
		if (
			int(failure_stats.get("decode_budget_denials", 0)) <= 0
			or int(failure_stats.get("content_io_started_count", 0)) <= 0
			or int(failure_stats.get("converter_invocation_count", -1)) != 0
			or int(failure_stats.get("predecode_budget_claims", -1)) != 0
		):
			failures.push_back(
				"predecode denial did not stop before converter decode"
			)
	else:
		if (
			int(failure_stats.get("content_io_started_count", 0)) <= 0
			or int(failure_stats.get("converter_invocation_count", 0)) <= 0
			or int(failure_stats.get("predecode_budget_claims", 0)) <= 0
			or int(failure_stats.get("budget_denials", 0)) <= 0
		):
			failures.push_back(
				"renderer admission denial lacked decoded/budget evidence"
			)
	if manager != null:
		if (
			int(failure_residency.get("page_count", -1)) != 0
			or int(failure_residency.get("ready_page_count", -1)) != 0
		):
			failures.push_back("denied first content created renderer pages")
		if scenario in ["page", "renderer_transition", "workspace"]:
			var renderer_error: Dictionary = failure_residency.get(
				"last_error",
				{}
			)
			var renderer_detail: Dictionary = renderer_error.get(
				"detail",
				{}
			)
			var expected_detail_error: String = {
				"page": "PAGE_EXCEEDS_MAXIMUM",
				"renderer_transition": "BUDGET_EXCEEDED",
				"workspace":
					"GDGS_VIEW_WORKSPACE_EXCEEDS_APPROVED_LIMIT",
			}[scenario]
			if (
				String(renderer_error.get("error_id", ""))
					!= "GDGS_SELECTED_SET_ADMISSION_FAILED"
				or String(renderer_detail.get("error_id", ""))
					!= expected_detail_error
			):
				failures.push_back(
					"renderer scenario did not hit its independent budget: %s"
					% scenario
				)

	var before_dwell := _failure_signature(failure_stats)
	for _frame in range(FAILURE_DWELL_FRAMES):
		await get_tree().process_frame
	var dwell_stats: Dictionary = _tileset.call("get_streaming_stats")
	var after_dwell := _failure_signature(dwell_stats)
	report["unchanged_dwell"] = {
		"frames": FAILURE_DWELL_FRAMES,
		"before": before_dwell,
		"after": after_dwell,
	}
	if before_dwell != after_dwell:
		failures.push_back(
			"latched first-content failure continued scheduling work"
		)

	var unload_ok := bool(_tileset.call("unload"))
	var unload_frames := 0
	while (
		unload_frames < MAX_UNLOAD_FRAMES
		and int(_tileset.call("get_streaming_state")) != 0
	):
		await get_tree().process_frame
		unload_frames += 1
	var drained: Dictionary = _tileset.call("get_streaming_stats")
	report["unload"] = {
		"accepted": unload_ok,
		"frames": unload_frames,
		"state": int(_tileset.call("get_streaming_state")),
		"stats": drained,
	}
	if not unload_ok or int(_tileset.call("get_streaming_state")) != 0:
		failures.push_back("failure-path unload did not reach UNLOADED")
	for key: String in [
		"resident_tiles",
		"loading_tiles",
		"cpu_bytes",
		"gpu_bytes",
		"staging_bytes",
		"transition_bytes",
		"pending_retirement_bytes",
		"reserved_content_tickets",
		"bound_content_tickets",
	]:
		if int(drained.get(key, -1)) != 0:
			failures.push_back("failure-path unload did not drain " + key)
	await _finish(report, failures)


func _failure_signature(stats: Dictionary) -> Dictionary:
	return {
		"content_io_started_count":
			int(stats.get("content_io_started_count", -1)),
		"successful_content_io_count":
			int(stats.get("successful_content_io_count", -1)),
		"converter_invocation_count":
			int(stats.get("converter_invocation_count", -1)),
		"converter_success_count":
			int(stats.get("converter_success_count", -1)),
		"request_budget_denials":
			int(stats.get("request_budget_denials", -1)),
		"decode_budget_denials":
			int(stats.get("decode_budget_denials", -1)),
		"predecode_budget_claims":
			int(stats.get("predecode_budget_claims", -1)),
		"pending_predecode_budget_leases":
			int(stats.get("pending_predecode_budget_leases", -1)),
		"loading_tiles": int(stats.get("loading_tiles", -1)),
		"reserved_content_tickets":
			int(stats.get("reserved_content_tickets", -1)),
		"bound_content_tickets":
			int(stats.get("bound_content_tickets", -1)),
		"live_renderer_resources":
			int(stats.get("live_renderer_resources", -1)),
		"pending_render_retirements":
			int(stats.get("pending_render_retirements", -1)),
		"budget_denials": int(stats.get("budget_denials", -1)),
	}


func _failure_quiescent(stats: Dictionary) -> bool:
	if (
		int(stats.get("loading_tiles", -1)) != 0
		or int(stats.get("pending_predecode_budget_leases", -1)) != 0
		or int(stats.get("reserved_content_tickets", -1)) != 0
		or int(stats.get("bound_content_tickets", -1)) != 0
		or int(stats.get("live_renderer_resources", -1)) != 0
		or int(stats.get("pending_render_retirements", -1)) != 0
	):
		return false
	var manager = GaussianRenderManagerScript.get_instance()
	if manager == null:
		return true
	var residency: Dictionary = manager.get_residency_snapshot()
	return (
		int(residency.get("page_count", -1)) == 0
		and int(residency.get("ready_page_count", -1)) == 0
		and int(residency.get("retiring_page_count", -1)) == 0
	)


func _configure_renderer_boundary(scenario: String) -> Dictionary:
	if scenario == "workspace":
		return await _run_render_test_operation(
			"configure_workspace_budget",
			[256]
		)
	var values := (
		[
			1_073_741_824,
			134_217_728,
			256,
			256,
			256,
			268_435_456,
			1,
		]
		if scenario == "page"
		else [
			1_073_741_824,
			256,
			134_217_728,
			67_108_864,
			134_217_728,
			268_435_456,
			1,
		]
	)
	return await _run_render_test_operation(
		"configure_renderer_budget",
		values
	)


func _run_render_test_operation(
	operation: String,
	values: Array
) -> Dictionary:
	if _render_operation_pending:
		return {
			"accepted": false,
			"status": "RENDER_OPERATION_ALREADY_PENDING",
		}
	_render_operation_pending = true
	_render_operation_result = {}
	RenderingServer.call_on_render_thread(
		_execute_render_test_operation.bind(operation, values)
	)
	var wait_frames := 0
	while _render_operation_pending and wait_frames < 600:
		await get_tree().process_frame
		wait_frames += 1
	if _render_operation_pending:
		_render_operation_pending = false
		return {
			"accepted": false,
			"status": "RENDER_OPERATION_TIMEOUT",
		}
	return _render_operation_result.duplicate(true)


func _execute_render_test_operation(
	operation: String,
	values: Array
) -> void:
	var result := {
		"accepted": false,
		"status": "NATIVE_RUNTIME_MISSING",
	}
	if Engine.has_singleton(&"GDSpatialGaussianRuntimeInternal"):
		var runtime = Engine.get_singleton(
			&"GDSpatialGaussianRuntimeInternal"
		)
		if operation == "configure_renderer_budget":
			result = runtime.call(
				&"configure_budget_boundary_for_test",
				"GodotRenderingServer.main",
				int(values[0]),
				int(values[1]),
				int(values[2]),
				int(values[3]),
				int(values[4]),
				int(values[5]),
				int(values[6])
			)
		elif operation == "configure_workspace_budget":
			result = runtime.call(
				&"configure_view_workspace_limit_for_test",
				"GodotRenderingServer.main",
				int(values[0])
			)
	call_deferred("_complete_render_test_operation", result)


func _complete_render_test_operation(result: Dictionary) -> void:
	_render_operation_result = result.duplicate(true)
	_render_operation_pending = false
