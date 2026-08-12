extends "res://refinement_probe.gd"

const SCENARIO_ENV := "GDSPATIAL_LEGACY_LDG_BUDGET_CAP_SCENARIO"
const CORE_CAP_BYTES := 134_217_728
const UPLOAD_FRAME_CAP_BYTES := 1_048_576
const OVERLAP_CAP_PAIRS := 8_192
const WORKSPACE_CAP_BYTES := 236_906_524
const RENDERER_TRANSITION_CAP_BYTES := 403_058_236
const RENDERER_RESIDENT_CAP_BYTES := 268_435_456
const FAILURE_DWELL_FRAMES := 60

const SUCCESS_SCENARIOS: Array[String] = [
	"request_concurrency",
	"upload_frame",
	"overlap",
	"workspace",
	"renderer_transition",
]
const FAILURE_SCENARIOS: Array[String] = [
	"decoded_cpu",
	"physical_gpu",
	"staging",
	"core_transition",
	"renderer_resident",
]
const RENDERER_SCENARIOS: Array[String] = [
	"upload_frame",
	"overlap",
	"workspace",
	"renderer_transition",
	"renderer_resident",
]

var _budget_operation_pending := false
var _budget_operation_result: Dictionary = {}


func _ready() -> void:
	call_deferred("_run_budget_cap")


func _run_budget_cap() -> void:
	var failures: Array[String] = []
	var scenario := OS.get_environment(SCENARIO_ENV)
	var report := {
		"schema": "gdspatial-legacy-ldg-independent-budget-cap-v1",
		"scenario": scenario,
		"source_uri": SOURCE_URI,
		"runtime_process_id": OS.get_process_id(),
		"runtime_run_id": OS.get_environment(
			"GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID"
		),
		"rendering_driver":
			RenderingServer.get_current_rendering_driver_name(),
		"rendering_method":
			RenderingServer.get_current_rendering_method(),
		"renderer_configuration": {},
		"root_baseline": {},
		"far": {},
		"forced_cap": {},
		"observed": _empty_observed(),
		"unload": {},
		"failures": failures,
		"passed": false,
	}
	if (
		not SUCCESS_SCENARIOS.has(scenario)
		and not FAILURE_SCENARIOS.has(scenario)
	):
		failures.push_back("unknown independent budget scenario: " + scenario)
		await _finish(report, failures)
		return
	if not _create_scene(failures):
		await _finish(report, failures)
		return
	if RENDERER_SCENARIOS.has(scenario):
		var configured := await _configure_renderer_scenario(scenario)
		report["renderer_configuration"] = configured
		if not bool(configured.get("accepted", false)):
			failures.push_back(
				"renderer cap configuration rejected: %s"
				% JSON.stringify(configured)
			)
			await _finish(report, failures)
			return

	_tileset = ClassDB.instantiate("GDSpatialTileset3D")
	_tileset.name = "LegacyLdgIndependentBudgetCapTileset"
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
		"approved_content_count":
			Array(root_stats.get("approved_content", [])).size(),
		"content_io_started_count":
			int(root_stats.get("content_io_started_count", -1)),
		"converter_invocation_count":
			int(root_stats.get("converter_invocation_count", -1)),
	}
	if (
		not bool(_tileset.call("is_root_ready"))
		or bool(_tileset.call("is_first_content_ready"))
		or Array(root_stats.get("approved_content", [])).size() != 39
		or int(root_stats.get("content_io_started_count", -1)) != 0
		or int(root_stats.get("converter_invocation_count", -1)) != 0
	):
		failures.push_back(
			"independent cap run violated lazy root metadata readiness"
		)
	if not failures.is_empty() or not _register_view(failures):
		await _finish(report, failures)
		return
	_camera.global_position = Vector3(TRACE_KEYFRAMES[0]["position"])
	_camera.look_at(CAMERA_TARGET, Vector3.UP)
	_camera.force_update_transform()

	var observed: Dictionary = report["observed"]
	var far_result := await _wait_for_far(observed)
	var far_stats: Dictionary = far_result.get("stats", {})
	var far_residency := _manager_residency()
	var far_committed := _committed_sources(
		far_residency,
		Array(far_stats.get("content_events", []))
	)
	report["far"] = {
		"frames": int(far_result.get("frames", 0)),
		"settled": bool(far_result.get("settled", false)),
		"committed_sources": far_committed,
		"stats": _bounded_budget_stats(far_stats),
		"residency": _bounded_budget_residency(far_residency),
	}
	_validate_independent_configuration(
		scenario,
		far_stats,
		far_residency,
		failures
	)
	if (
		not bool(far_result.get("settled", false))
		or far_committed != FAR_URIS
	):
		failures.push_back(
			"far parent did not settle before the independent cap check"
		)
	if not failures.is_empty():
		await _unload_and_finish(report, failures)
		return

	if SUCCESS_SCENARIOS.has(scenario):
		_validate_success_scenario(
			scenario,
			far_stats,
			far_residency,
			observed,
			failures
		)
	else:
		var forced := await _force_refinement_cap(
			scenario,
			observed
		)
		report["forced_cap"] = forced
		_validate_failure_scenario(
			scenario,
			forced,
			observed,
			failures
		)
	report["observed"] = observed
	await _unload_and_finish(report, failures)


func _wait_for_far(observed: Dictionary) -> Dictionary:
	var stats: Dictionary = {}
	for frame in range(1, MAX_READY_FRAMES + 1):
		await get_tree().process_frame
		stats = _tileset.call("get_streaming_stats")
		_capture_observed(observed, stats, _manager_residency())
		if _trace_keyframe_settled(stats, FAR_URIS, 5):
			return {
				"settled": true,
				"frames": frame,
				"stats": stats,
			}
	return {
		"settled": false,
		"frames": MAX_READY_FRAMES,
		"stats": stats,
	}


func _force_refinement_cap(
	scenario: String,
	observed: Dictionary
) -> Dictionary:
	_camera.global_position = Vector3(TRACE_KEYFRAMES[1]["position"])
	_camera.look_at(CAMERA_TARGET, Vector3.UP)
	_camera.force_update_transform()
	var stats: Dictionary = {}
	var residency: Dictionary = {}
	var quiescent := false
	var frames := 0
	for frame in range(1, MAX_REFINEMENT_FRAMES + 1):
		await get_tree().process_frame
		frames = frame
		stats = _tileset.call("get_streaming_stats")
		residency = _manager_residency()
		_capture_observed(observed, stats, residency)
		var committed := _committed_sources(
			residency,
			Array(stats.get("content_events", []))
		)
		var committed_page_count := committed.size()
		quiescent = (
			int(stats.get("budget_denials", 0)) > 0
			and int(stats.get("loading_tiles", -1)) == 0
			and int(stats.get("pending_predecode_budget_leases", -1)) == 0
			and int(stats.get("reserved_content_tickets", -1)) == 0
			and committed == FAR_URIS
			and int(residency.get("page_count", -1)) == committed_page_count
			and int(stats.get("bound_content_tickets", -1))
				== committed_page_count
			and not bool(
				Dictionary(
					residency.get("transition", {})
				).get("active", true)
			)
		)
		if quiescent:
			break
	var before_dwell := _immutable_attempt_counters(stats)
	var error_before_dwell: Dictionary = _tileset.call("get_last_error")
	var parent_frames := 0
	for _frame in range(FAILURE_DWELL_FRAMES):
		await get_tree().process_frame
		stats = _tileset.call("get_streaming_stats")
		residency = _manager_residency()
		_capture_observed(observed, stats, residency)
		if (
			_committed_sources(
				residency,
				Array(stats.get("content_events", []))
			) == FAR_URIS
		):
			parent_frames += 1
	var after_dwell := _immutable_attempt_counters(stats)
	var error_after_dwell: Dictionary = _tileset.call("get_last_error")
	return {
		"scenario": scenario,
		"frames": frames,
		"quiescent": quiescent,
		"parent_retained_frames": parent_frames,
		"required_parent_frames": FAILURE_DWELL_FRAMES,
		"counters_before_dwell": before_dwell,
		"counters_after_dwell": after_dwell,
		"counters_stable": before_dwell == after_dwell,
		"error_before_dwell": error_before_dwell,
		"error_after_dwell": error_after_dwell,
		"error_stable": error_before_dwell == error_after_dwell,
		"stats": _bounded_budget_stats(stats),
		"residency": _bounded_budget_residency(residency),
		"last_error": _tileset.call("get_last_error"),
	}


func _validate_success_scenario(
	scenario: String,
	stats: Dictionary,
	residency: Dictionary,
	observed: Dictionary,
	failures: Array[String]
) -> void:
	if (
		int(stats.get("content_io_started_count", -1)) != 5
		or int(stats.get("converter_invocation_count", -1)) != 5
		or int(stats.get("duplicate_content_request_count", -1)) != 0
		or int(stats.get("budget_denials", -1)) != 0
	):
		failures.push_back(
			"successful cap scenario did not preserve the five-content FAR set"
		)
	if scenario == "request_concurrency":
		if (
			int(stats.get("configured_simultaneous_tile_loads", -1)) != 2
			or int(observed.get("request_concurrency_peak", -1)) != 2
		):
			failures.push_back(
				"request concurrency did not reach and respect the cap of two"
			)
	elif scenario == "upload_frame":
		var native: Dictionary = residency.get("native_snapshot", {})
		if (
			int(native.get("configured_upload_bytes_per_frame", -1))
				!= UPLOAD_FRAME_CAP_BYTES
			or int(observed.get("upload_frame_peak_bytes", -1)) <= 0
			or int(observed.get("upload_frame_peak_bytes", -1))
				> UPLOAD_FRAME_CAP_BYTES
			or int(native.get("upload_frames_submitted", -1)) <= 5
			or int(observed.get("renderer_staging_peak_bytes", -1))
				> int(native.get("configured_staging_bytes", -2))
		):
			failures.push_back(
				"upload/frame or staging peak exceeded its configured cap"
			)
	elif scenario == "overlap":
		var telemetry: Dictionary = residency.get("latest_telemetry", {})
		var native: Dictionary = residency.get("native_snapshot", {})
		if (
			int(native.get("configured_overlap_pairs_per_view", -1))
				!= OVERLAP_CAP_PAIRS
			or int(telemetry.get("requested_pairs", -1)) <= 0
			or int(telemetry.get("requested_pairs", -1))
				> OVERLAP_CAP_PAIRS
			or int(telemetry.get("admitted_pairs", -1))
				!= int(telemetry.get("requested_pairs", -2))
			or int(telemetry.get("emitted_pairs", -1))
				!= int(telemetry.get("requested_pairs", -2))
		):
			failures.push_back(
				"overlap admission did not remain whole and within its cap"
			)
	elif scenario == "workspace":
		var native: Dictionary = residency.get("native_snapshot", {})
		var workspace := _committed_workspace_bytes(residency)
		if (
			int(native.get("configured_sort_workspace_bytes_per_view", -1))
				!= WORKSPACE_CAP_BYTES
			or workspace <= 0
			or workspace > WORKSPACE_CAP_BYTES
		):
			failures.push_back(
				"per-view workspace exceeded its independent cap"
			)
	elif scenario == "renderer_transition":
		var native: Dictionary = residency.get("native_snapshot", {})
		if (
			int(
				native.get(
					"configured_transition_reserve_limit_bytes",
					-1
				)
			) != RENDERER_TRANSITION_CAP_BYTES
			or int(observed.get("renderer_transition_peak_bytes", -1))
				<= 0
			or int(observed.get("renderer_transition_peak_bytes", -1))
				> RENDERER_TRANSITION_CAP_BYTES
		):
			failures.push_back(
				"renderer transition peak exceeded its independent reserve"
			)


func _validate_failure_scenario(
	scenario: String,
	forced: Dictionary,
	observed: Dictionary,
	failures: Array[String]
) -> void:
	var stats: Dictionary = forced.get("stats", {})
	if (
		not bool(forced.get("quiescent", false))
		or int(forced.get("parent_retained_frames", -1))
			!= FAILURE_DWELL_FRAMES
		or not bool(forced.get("counters_stable", false))
		or int(stats.get("budget_denials", 0)) <= 0
		or int(stats.get("content_io_started_count", 39)) >= 39
		or int(stats.get("converter_invocation_count", 39)) >= 39
	):
		failures.push_back(
			"forced cap did not fail boundedly with a stable FAR ancestor"
		)
	if scenario == "decoded_cpu":
		_expect_peak_at_most(
			"decoded CPU",
			int(observed.get("core_decoded_cpu_peak_bytes", -1)),
			CORE_CAP_BYTES,
			failures
		)
	elif scenario == "physical_gpu":
		_expect_peak_at_most(
			"physical GPU",
			int(observed.get("core_physical_gpu_peak_bytes", -1)),
			CORE_CAP_BYTES,
			failures
		)
	elif scenario == "staging":
		_expect_peak_at_most(
			"Core staging",
			int(observed.get("core_staging_peak_bytes", -1)),
			CORE_CAP_BYTES,
			failures
		)
	elif scenario == "core_transition":
		_expect_peak_at_most(
			"Core transition",
			int(observed.get("core_transition_peak_bytes", -1)),
			CORE_CAP_BYTES,
			failures
		)
	elif scenario == "renderer_resident":
		_expect_peak_at_most(
			"renderer resident",
			int(observed.get("renderer_active_peak_bytes", -1)),
			RENDERER_RESIDENT_CAP_BYTES,
			failures
		)
		var native: Dictionary = (
			Dictionary(forced.get("residency", {}))
				.get("native", {})
		)
		if int(native.get("budget_rejection_count", 0)) <= 0:
			failures.push_back(
				"renderer resident scenario did not reach arena admission"
			)


func _expect_peak_at_most(
	label: String,
	observed_peak: int,
	configured_cap: int,
	failures: Array[String]
) -> void:
	if observed_peak <= 0 or observed_peak > configured_cap:
		failures.push_back(
			"%s peak %d exceeded or failed to reach cap %d"
			% [label, observed_peak, configured_cap]
		)


func _validate_independent_configuration(
	scenario: String,
	stats: Dictionary,
	residency: Dictionary,
	failures: Array[String]
) -> void:
	var expected_core := {
		"configured_device_gpu_bytes": 2_147_483_648,
		"configured_device_staging_bytes": 536_870_912,
		"configured_world_decoded_bytes": 2_147_483_648,
		"configured_world_transition_bytes": 536_870_912,
		"configured_view_workspace_bytes": 268_435_456,
		"configured_cesium_cached_bytes": 268_435_456,
		"configured_simultaneous_tile_loads": 8,
	}
	if scenario == "request_concurrency":
		expected_core["configured_simultaneous_tile_loads"] = 2
	elif scenario == "decoded_cpu":
		expected_core["configured_world_decoded_bytes"] = CORE_CAP_BYTES
	elif scenario == "physical_gpu":
		expected_core["configured_device_gpu_bytes"] = CORE_CAP_BYTES
	elif scenario == "staging":
		expected_core["configured_device_staging_bytes"] = CORE_CAP_BYTES
	elif scenario == "core_transition":
		expected_core["configured_world_transition_bytes"] = CORE_CAP_BYTES
	for key: String in expected_core:
		if int(stats.get(key, -1)) != int(expected_core[key]):
			failures.push_back(
				"independence mismatch %s=%s expected %s"
				% [key, stats.get(key), expected_core[key]]
			)
	var native: Dictionary = residency.get("native_snapshot", {})
	if native.is_empty():
		failures.push_back("renderer native snapshot is missing")
		return
	var expected_renderer := {
		"configured_total_device_budget_bytes": 6_442_450_944,
		"configured_resident_bytes": 3_221_225_472,
		"configured_staging_bytes": 268_435_456,
		"configured_upload_bytes_per_frame": 67_108_864,
		"configured_transition_reserve_limit_bytes": 1_073_741_824,
		"configured_sort_workspace_bytes_per_view": 536_870_912,
		"configured_overlap_pairs_per_view": 8_388_608,
	}
	if scenario == "upload_frame":
		expected_renderer["configured_upload_bytes_per_frame"] = (
			UPLOAD_FRAME_CAP_BYTES
		)
	elif scenario == "overlap":
		expected_renderer["configured_overlap_pairs_per_view"] = (
			OVERLAP_CAP_PAIRS
		)
	elif scenario == "workspace":
		expected_renderer[
			"configured_sort_workspace_bytes_per_view"
		] = WORKSPACE_CAP_BYTES
	elif scenario == "renderer_transition":
		expected_renderer[
			"configured_transition_reserve_limit_bytes"
		] = RENDERER_TRANSITION_CAP_BYTES
	elif scenario == "renderer_resident":
		expected_renderer["configured_resident_bytes"] = (
			RENDERER_RESIDENT_CAP_BYTES
		)
	for key: String in expected_renderer:
		if int(native.get(key, -1)) != int(expected_renderer[key]):
			failures.push_back(
				"renderer independence mismatch %s=%s expected %s"
				% [key, native.get(key), expected_renderer[key]]
			)


func _capture_observed(
	observed: Dictionary,
	stats: Dictionary,
	residency: Dictionary
) -> void:
	for key: String in [
		"request_concurrency_peak",
		"core_physical_gpu_peak_bytes",
		"core_staging_peak_bytes",
		"core_decoded_cpu_peak_bytes",
		"core_transition_peak_bytes",
	]:
		observed[key] = maxi(
			int(observed.get(key, 0)),
			int(stats.get(key, 0))
		)
	var native: Dictionary = residency.get("native_snapshot", {})
	observed["renderer_active_peak_bytes"] = maxi(
		int(observed.get("renderer_active_peak_bytes", 0)),
		int(native.get("active_bytes", 0))
	)
	observed["renderer_staging_peak_bytes"] = maxi(
		int(observed.get("renderer_staging_peak_bytes", 0)),
		int(native.get("staging_peak_bytes", 0))
	)
	observed["upload_frame_peak_bytes"] = maxi(
		int(observed.get("upload_frame_peak_bytes", 0)),
		int(native.get("upload_peak_frame_submitted_bytes", 0))
	)
	observed["renderer_transition_peak_bytes"] = maxi(
		int(observed.get("renderer_transition_peak_bytes", 0)),
		_transition_peak_bytes(residency)
	)
	observed["staging_high_water_lease_count_peak"] = maxi(
		int(observed.get("staging_high_water_lease_count_peak", 0)),
		int(stats.get("staging_high_water_lease_count", 0))
	)
	observed["staging_high_water_lease_segment_count_peak"] = maxi(
		int(
			observed.get(
				"staging_high_water_lease_segment_count_peak",
				0
			)
		),
		int(stats.get("staging_high_water_lease_segment_count", 0))
	)
	observed["transition_selected_set_lease_count_peak"] = maxi(
		int(
			observed.get(
				"transition_selected_set_lease_count_peak",
				0
			)
		),
		int(stats.get("transition_selected_set_lease_count", 0))
	)
	observed["workspace_peak_bytes"] = maxi(
		int(observed.get("workspace_peak_bytes", 0)),
		_committed_workspace_bytes(residency)
	)
	var telemetry: Dictionary = residency.get("latest_telemetry", {})
	observed["overlap_requested_peak"] = maxi(
		int(observed.get("overlap_requested_peak", 0)),
		int(telemetry.get("requested_pairs", 0))
	)


func _transition_peak_bytes(residency: Dictionary) -> int:
	var peak := 0
	var transition: Dictionary = residency.get("transition", {})
	for transition_value: Variant in [
		transition.get("current", {}),
		transition.get("last", {}),
	]:
		var entry := Dictionary(transition_value)
		for phase: String in [
			"reservation",
			"pre_switch",
			"frame_boundary",
			"retirement",
			"cancellation",
		]:
			var ledger: Dictionary = Dictionary(
				entry.get(phase, {})
			).get("ledger", {})
			peak = maxi(
				peak,
				int(ledger.get("peak_transition_delta_bytes", 0))
			)
	return peak


func _committed_workspace_bytes(residency: Dictionary) -> int:
	var maximum := 0
	for value: Variant in Array(residency.get("committed_views", [])):
		maximum = maxi(
			maximum,
			int(Dictionary(value).get("accounted_workspace_bytes", 0))
		)
	return maximum


func _empty_observed() -> Dictionary:
	return {
		"request_concurrency_peak": 0,
		"core_physical_gpu_peak_bytes": 0,
		"core_staging_peak_bytes": 0,
		"core_decoded_cpu_peak_bytes": 0,
		"core_transition_peak_bytes": 0,
		"renderer_active_peak_bytes": 0,
		"renderer_staging_peak_bytes": 0,
		"upload_frame_peak_bytes": 0,
		"renderer_transition_peak_bytes": 0,
		"staging_high_water_lease_count_peak": 0,
		"staging_high_water_lease_segment_count_peak": 0,
		"transition_selected_set_lease_count_peak": 0,
		"workspace_peak_bytes": 0,
		"overlap_requested_peak": 0,
	}


func _immutable_attempt_counters(stats: Dictionary) -> Dictionary:
	return {
		"content_io_started_count":
			int(stats.get("content_io_started_count", -1)),
		"successful_content_io_count":
			int(stats.get("successful_content_io_count", -1)),
		"converter_invocation_count":
			int(stats.get("converter_invocation_count", -1)),
		"converter_success_count":
			int(stats.get("converter_success_count", -1)),
		"predecode_budget_claims":
			int(stats.get("predecode_budget_claims", -1)),
		"duplicate_content_request_count":
			int(stats.get("duplicate_content_request_count", -1)),
	}


func _bounded_budget_stats(stats: Dictionary) -> Dictionary:
	var result := _settlement_diagnostics(stats)
	for key: String in [
		"cpu_bytes",
		"gpu_bytes",
		"staging_bytes",
		"transition_bytes",
		"pending_retirement_bytes",
		"request_budget_denials",
		"decode_budget_denials",
		"manager_selected_set_failures",
		"request_concurrency_current",
		"request_concurrency_peak",
		"core_physical_gpu_peak_bytes",
		"core_staging_peak_bytes",
		"core_decoded_cpu_peak_bytes",
		"core_transition_peak_bytes",
		"configured_device_gpu_bytes",
		"configured_device_staging_bytes",
		"configured_world_decoded_bytes",
		"configured_world_transition_bytes",
		"configured_view_workspace_bytes",
		"configured_cesium_cached_bytes",
		"configured_simultaneous_tile_loads",
		"reserved_content_tickets",
		"bound_content_tickets",
		"pending_predecode_budget_leases",
		"staging_high_water_lease_count",
		"staging_high_water_lease_segment_count",
		"transition_selected_set_lease_count",
		"transition_selected_set_generation",
	]:
		result[key] = int(stats.get(key, -1))
	return result


func _bounded_budget_residency(residency: Dictionary) -> Dictionary:
	var result := _bounded_residency(residency)
	var native: Dictionary = residency.get("native_snapshot", {})
	var bounded_native: Dictionary = result.get("native", {})
	for key: String in [
		"active_bytes",
		"physical_resident_bytes",
		"physical_retiring_bytes",
		"budget_rejection_count",
		"staging_committed_bytes",
		"staging_peak_bytes",
		"upload_frames_submitted",
		"upload_peak_frame_submitted_bytes",
		"configured_total_device_budget_bytes",
		"configured_resident_bytes",
		"configured_staging_bytes",
		"configured_upload_bytes_per_frame",
		"configured_transition_reserve_limit_bytes",
		"configured_sort_workspace_bytes_per_view",
		"configured_overlap_pairs_per_view",
	]:
		bounded_native[key] = int(native.get(key, -1))
	result["native"] = bounded_native
	result["committed_workspace_bytes"] = (
		_committed_workspace_bytes(residency)
	)
	return result


func _configure_renderer_scenario(scenario: String) -> Dictionary:
	if _budget_operation_pending:
		return {
			"accepted": false,
			"status": "BUDGET_OPERATION_ALREADY_PENDING",
		}
	_budget_operation_pending = true
	_budget_operation_result = {}
	RenderingServer.call_on_render_thread(
		_execute_budget_cap_configuration.bind(scenario)
	)
	var frames := 0
	while _budget_operation_pending and frames < 600:
		await get_tree().process_frame
		frames += 1
	if _budget_operation_pending:
		_budget_operation_pending = false
		return {
			"accepted": false,
			"status": "BUDGET_OPERATION_TIMEOUT",
		}
	return _budget_operation_result.duplicate(true)


func _execute_budget_cap_configuration(scenario: String) -> void:
	var result := {
		"accepted": false,
		"status": "NATIVE_RUNTIME_MISSING",
	}
	if Engine.has_singleton(&"GDSpatialGaussianRuntimeInternal"):
		var runtime = Engine.get_singleton(
			&"GDSpatialGaussianRuntimeInternal"
		)
		if scenario == "upload_frame":
			result = runtime.call(
				&"configure_upload_frame_limit_for_test",
				"GodotRenderingServer.main",
				UPLOAD_FRAME_CAP_BYTES
			)
		elif scenario == "overlap":
			result = runtime.call(
				&"configure_overlap_limit_for_test",
				"GodotRenderingServer.main",
				OVERLAP_CAP_PAIRS
			)
		elif scenario == "workspace":
			result = runtime.call(
				&"configure_view_workspace_limit_for_test",
				"GodotRenderingServer.main",
				WORKSPACE_CAP_BYTES
			)
		elif scenario == "renderer_transition":
			result = runtime.call(
				&"configure_budget_boundary_for_test",
				"GodotRenderingServer.main",
				6_442_450_944,
				RENDERER_TRANSITION_CAP_BYTES,
				3_221_225_472,
				268_435_456,
				536_870_912,
				536_870_912,
				2
			)
		elif scenario == "renderer_resident":
			result = runtime.call(
				&"configure_budget_boundary_for_test",
				"GodotRenderingServer.main",
				6_442_450_944,
				1_073_741_824,
				RENDERER_RESIDENT_CAP_BYTES,
				268_435_456,
				536_870_912,
				536_870_912,
				2
			)
	call_deferred("_complete_budget_cap_configuration", result)


func _complete_budget_cap_configuration(result: Dictionary) -> void:
	_budget_operation_result = result.duplicate(true)
	_budget_operation_pending = false
