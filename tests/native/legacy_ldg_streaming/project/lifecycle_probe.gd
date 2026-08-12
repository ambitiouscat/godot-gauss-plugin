extends Node3D

const GaussianCompositorScript := preload(
	"res://addons/gdgs/runtime/compositor/gaussian_compositor_effect.gd"
)
const GaussianRenderManagerScript := preload(
	"res://addons/gdgs/runtime/render/gaussian_render_manager.gd"
)

const SOURCE_URI := "res://legacy_ldg_v1/tileSet.json"
const ITERATIONS := 100
const EXPECTED_PER_MODE := 20
const EXPECTED_SELECTED := 5
const MAX_ROOT_FRAMES := 600
const MAX_CONTENT_FRAMES := 3600
const MAX_UNLOAD_FRAMES := 1200
const MAX_BASELINE_FRAMES := 1200
const COMPLETION_DELAY_FRAMES := 30
const MODES: Array[String] = [
	"full_ready",
	"root_only",
	"root_pause_resume",
	"accessor_inflight_unload",
	"upload_completion_delayed_unload",
]
const CAMERA_POSITION := Vector3(
	-28.3318099975586,
	2084.750831604004,
	20176.739151000977
)
const CAMERA_TARGET := Vector3(
	-28.3318099975586,
	84.7508316040039,
	176.739151000977
)

var _camera: Camera3D
var _georeference: Node3D
var _view: Node
var _tileset: Node3D
var _effect: CompositorEffect
var _render_operation_pending := false
var _render_operation_result: Dictionary = {}
var _accessor_content_delay_ms := 0


func _ready() -> void:
	call_deferred("_run")


func _run() -> void:
	var failures: Array[String] = []
	_accessor_content_delay_ms = maxi(
		0,
		int(
			OS.get_environment(
				"GDSPATIAL_RES_TEST_CONTENT_DELAY_MS"
			)
		)
	)
	var report := {
		"schema": "gdspatial-legacy-ldg-lifecycle-matrix-v1",
		"source_uri": SOURCE_URI,
		"runtime_process_id": OS.get_process_id(),
		"runtime_run_id": OS.get_environment(
			"GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID"
		),
		"iterations": ITERATIONS,
		"completion_delay_frames": COMPLETION_DELAY_FRAMES,
		"accessor_content_delay_ms": _accessor_content_delay_ms,
		"rendering_driver":
			RenderingServer.get_current_rendering_driver_name(),
		"rendering_method":
			RenderingServer.get_current_rendering_method(),
		"mode_counts": {},
		"cycles": [],
		"final_residency": {},
		"failures": failures,
		"passed": false,
	}
	if not _create_scene(failures):
		await _finish(report, failures)
		return

	var mode_counts: Dictionary = {}
	var previous_generation := int(_tileset.call("get_generation"))
	for iteration in range(ITERATIONS):
		var mode := MODES[iteration % MODES.size()]
		mode_counts[mode] = int(mode_counts.get(mode, 0)) + 1
		var cycle: Dictionary = await _run_cycle(
			iteration,
			mode,
			previous_generation,
			failures
		)
		report["cycles"].push_back(cycle)
		previous_generation = int(_tileset.call("get_generation"))
		if not failures.is_empty():
			break
		print(
			"[gdspatial-legacy-ldg-lifecycle] cycle %d/%d %s PASS"
			% [iteration + 1, ITERATIONS, mode]
		)

	report["mode_counts"] = mode_counts
	for mode: String in MODES:
		if int(mode_counts.get(mode, 0)) != EXPECTED_PER_MODE:
			failures.push_back(
				"mode %s ran %d times, expected %d"
				% [
					mode,
					int(mode_counts.get(mode, 0)),
					EXPECTED_PER_MODE,
				]
			)

	if bool(_view.call("is_registered")):
		if not bool(_view.call("unregister_view")):
			failures.push_back("final view unregister failed")
		await get_tree().process_frame
	var final_baseline: Dictionary = await _wait_for_renderer_baseline()
	report["final_residency"] = final_baseline
	var final_baseline_error := _renderer_baseline_error(final_baseline)
	if not final_baseline_error.is_empty():
		failures.push_back(
			"final renderer baseline failed: %s"
			% JSON.stringify(final_baseline_error)
		)
	await _finish(report, failures)


func _run_cycle(
	iteration: int,
	mode: String,
	previous_generation: int,
	failures: Array[String]
) -> Dictionary:
	var cycle := {
		"iteration": iteration,
		"mode": mode,
		"load_generation": 0,
		"unload_generation": 0,
		"root_frames": 0,
		"content_frames": 0,
		"unload_frames": 0,
		"root_content_io": 0,
		"pre_unload": {},
		"stop_maximum_ready_publications": 0,
		"stale_publication_delta": 0,
		"renderer_baseline": {},
	}
	if bool(_view.call("is_registered")):
		if not bool(_view.call("unregister_view")):
			failures.push_back(
				"cycle %d could not unregister the view" % iteration
			)
		await get_tree().process_frame

	if int(_tileset.call("get_streaming_state")) != 0:
		failures.push_back(
			"cycle %d did not begin at UNLOADED" % iteration
		)
		return cycle
	var cycle_accessor_delay := (
		_accessor_content_delay_ms
		if mode == "accessor_inflight_unload"
		else 0
	)
	OS.set_environment(
		"GDSPATIAL_RES_TEST_CONTENT_DELAY_MS",
		str(cycle_accessor_delay)
	)
	cycle["accessor_content_delay_ms"] = cycle_accessor_delay
	if not bool(_tileset.call("request_load")):
		failures.push_back(
			"cycle %d request_load rejected: %s"
			% [
				iteration,
				JSON.stringify(_tileset.call("get_last_error")),
			]
		)
		return cycle

	var load_generation := int(_tileset.call("get_generation"))
	cycle["load_generation"] = load_generation
	if load_generation <= previous_generation:
		failures.push_back(
			"cycle %d load generation did not advance" % iteration
		)

	var root_frames := 0
	while (
		root_frames < MAX_ROOT_FRAMES
		and not bool(_tileset.call("is_root_ready"))
		and int(_tileset.call("get_streaming_state")) != 4
	):
		await get_tree().process_frame
		root_frames += 1
	cycle["root_frames"] = root_frames
	var root_stats: Dictionary = _tileset.call("get_streaming_stats")
	cycle["root_content_io"] = int(
		root_stats.get("content_io_started_count", -1)
	)
	if not bool(_tileset.call("is_root_ready")):
		failures.push_back(
			"cycle %d root failed: %s"
			% [
				iteration,
				JSON.stringify(_tileset.call("get_last_error")),
			]
		)
	else:
		_validate_root_baseline(iteration, root_stats, failures)

	if failures.is_empty():
		match mode:
			"full_ready":
				await _exercise_full_ready(
					iteration,
					cycle,
					failures
				)
			"root_only":
				pass
			"root_pause_resume":
				await _exercise_pause_resume(
					iteration,
					failures
				)
			"accessor_inflight_unload":
				await _exercise_accessor_inflight(
					iteration,
					cycle,
					failures
				)
			"upload_completion_delayed_unload":
				await _exercise_delayed_upload(
					iteration,
					cycle,
					failures
				)
			_:
				failures.push_back(
					"cycle %d has unknown mode %s"
					% [iteration, mode]
				)

	var pre_unload: Dictionary = _tileset.call("get_streaming_stats")
	cycle["pre_unload"] = _compact_stats(pre_unload)
	var publications_before := int(
		pre_unload.get("render_ready_publications", 0)
	)
	var unload_accepted := bool(_tileset.call("unload"))
	var unload_generation := int(_tileset.call("get_generation"))
	cycle["unload_generation"] = unload_generation
	if not unload_accepted:
		failures.push_back(
			"cycle %d unload rejected: %s"
			% [
				iteration,
				JSON.stringify(_tileset.call("get_last_error")),
			]
		)
	if unload_generation != load_generation + 1:
		failures.push_back(
			"cycle %d unload generation %d did not follow load %d"
			% [iteration, unload_generation, load_generation]
		)

	var unload_frames := 0
	var maximum_stop_publications := publications_before
	while (
		unload_frames < MAX_UNLOAD_FRAMES
		and int(_tileset.call("get_streaming_state")) != 0
	):
		if mode == "upload_completion_delayed_unload":
			var pump_result: Dictionary = await _render_test_operation(
				"pump_completion_delay",
				0
			)
			if not bool(pump_result.get("accepted", false)):
				failures.push_back(
					"cycle %d delay pump failed: %s"
					% [iteration, JSON.stringify(pump_result)]
				)
				break
		else:
			await get_tree().process_frame
		unload_frames += 1
		var stopping_stats: Dictionary = (
			_tileset.call("get_streaming_stats")
		)
		maximum_stop_publications = maxi(
			maximum_stop_publications,
			int(
				stopping_stats.get(
					"render_ready_publications",
					0
				)
			)
		)
	cycle["unload_frames"] = unload_frames
	cycle["stop_maximum_ready_publications"] = (
		maximum_stop_publications
	)
	cycle["stale_publication_delta"] = (
		maximum_stop_publications - publications_before
	)
	if int(_tileset.call("get_streaming_state")) != 0:
		failures.push_back(
			"cycle %d did not drain to UNLOADED" % iteration
		)
	if (
		mode == "accessor_inflight_unload"
		or mode == "upload_completion_delayed_unload"
	) and maximum_stop_publications != publications_before:
		failures.push_back(
			"cycle %d stale generation published %d new content item(s)"
			% [
				iteration,
				maximum_stop_publications - publications_before,
			]
		)

	var drained: Dictionary = _tileset.call("get_streaming_stats")
	var public_error := _public_unload_baseline_error(drained)
	if not public_error.is_empty():
		failures.push_back(
			"cycle %d public unload baseline failed: %s"
			% [iteration, JSON.stringify(public_error)]
		)

	if mode == "upload_completion_delayed_unload":
		var delayed_drain_frames := 0
		var delayed_native := _native_snapshot()
		while (
			delayed_drain_frames < MAX_BASELINE_FRAMES
			and (
				int(
					delayed_native.get(
						"test_held_completion_proofs",
						0
					)
				) != 0
				or int(
					delayed_native.get(
						"pending_completion_proofs",
						0
					)
				) != 0
			)
		):
			var late_pump: Dictionary = await _render_test_operation(
				"pump_completion_delay",
				0
			)
			if not bool(late_pump.get("accepted", false)):
				failures.push_back(
					"cycle %d late completion drain failed: %s"
					% [iteration, JSON.stringify(late_pump)]
				)
				break
			delayed_drain_frames += 1
			delayed_native = _native_snapshot()
		cycle["late_completion_drain_frames"] = (
			delayed_drain_frames
		)
		if (
			int(
				delayed_native.get(
					"test_held_completion_proofs",
					0
				)
			) != 0
			or int(
				delayed_native.get(
					"pending_completion_proofs",
					0
				)
			) != 0
		):
			failures.push_back(
				"cycle %d late completion did not drain: %s"
				% [iteration, JSON.stringify(delayed_native)]
			)
		var reset_result: Dictionary = await _render_test_operation(
			"configure_completion_delay",
			0
		)
		if not bool(reset_result.get("accepted", false)):
			failures.push_back(
				"cycle %d could not reset completion delay: %s"
				% [iteration, JSON.stringify(reset_result)]
			)

	if bool(_view.call("is_registered")):
		if not bool(_view.call("unregister_view")):
			failures.push_back(
				"cycle %d post-unload view unregister failed"
				% iteration
			)
		await get_tree().process_frame

	var renderer_baseline: Dictionary = (
		await _wait_for_renderer_baseline()
	)
	cycle["renderer_baseline"] = _compact_residency(
		renderer_baseline
	)
	var renderer_error := _renderer_baseline_error(
		renderer_baseline
	)
	if not renderer_error.is_empty():
		failures.push_back(
			"cycle %d renderer baseline failed: %s"
			% [iteration, JSON.stringify(renderer_error)]
		)
	return cycle


func _exercise_full_ready(
	iteration: int,
	cycle: Dictionary,
	failures: Array[String]
) -> void:
	if not _ensure_view_registered(iteration, failures):
		return
	var frames := 0
	var stats: Dictionary = {}
	while frames < MAX_CONTENT_FRAMES:
		await get_tree().process_frame
		frames += 1
		stats = _tileset.call("get_streaming_stats")
		if _settled_ready(stats):
			break
	cycle["content_frames"] = frames
	if not _settled_ready(stats):
		failures.push_back(
			"cycle %d full-ready content did not settle: %s"
			% [iteration, JSON.stringify(_compact_stats(stats))]
		)
		return
	await _exercise_pause_resume(iteration, failures)


func _exercise_accessor_inflight(
	iteration: int,
	cycle: Dictionary,
	failures: Array[String]
) -> void:
	if not _ensure_view_registered(iteration, failures):
		return
	# SceneTree.process_frame resumes before node _process callbacks. Waiting
	# for pre-draw instead observes the same frame after GDSpatialTileset3D
	# has asked Cesium for content but before the next main-thread async pump
	# can publish the local worker result.
	await RenderingServer.frame_pre_draw
	var stats: Dictionary = _tileset.call("get_streaming_stats")
	cycle["content_frames"] = 1
	if (
		Array(stats.get("requested_g", [])).is_empty()
		or int(
			stats.get("successful_content_io_count", 0)
		) != 0
		or int(
			stats.get("converter_invocation_count", 0)
		) != 0
	):
		failures.push_back(
			"cycle %d did not observe an accessor request in flight: %s"
			% [iteration, JSON.stringify(_compact_stats(stats))]
		)
	if int(stats.get("content_io_started_count", 0)) >= 39:
		failures.push_back(
			"cycle %d accessor cancellation reached the full closure"
			% iteration
		)


func _exercise_delayed_upload(
	iteration: int,
	cycle: Dictionary,
	failures: Array[String]
) -> void:
	var configured: Dictionary = await _render_test_operation(
		"configure_completion_delay",
		COMPLETION_DELAY_FRAMES
	)
	if not bool(configured.get("accepted", false)):
		failures.push_back(
			"cycle %d could not configure completion delay: %s"
			% [iteration, JSON.stringify(configured)]
		)
		return
	if not _ensure_view_registered(iteration, failures):
		return
	var frames := 0
	var stats: Dictionary = {}
	var native: Dictionary = {}
	while frames < MAX_CONTENT_FRAMES:
		await get_tree().process_frame
		frames += 1
		stats = _tileset.call("get_streaming_stats")
		native = _native_snapshot()
		if int(native.get("test_held_completion_proofs", 0)) > 0:
			break
	cycle["content_frames"] = frames
	if int(native.get("test_held_completion_proofs", 0)) <= 0:
		failures.push_back(
			"cycle %d did not hold a delayed GPU completion: %s"
			% [iteration, JSON.stringify(native)]
		)
	if (
		bool(_tileset.call("is_first_content_ready"))
		or int(stats.get("render_ready_publications", 0)) != 0
	):
		failures.push_back(
			"cycle %d published content before delayed completion"
			% iteration
		)


func _exercise_pause_resume(
	iteration: int,
	failures: Array[String]
) -> void:
	if not bool(_tileset.call("pause_streaming")):
		failures.push_back(
			"cycle %d pause rejected: %s"
			% [
				iteration,
				JSON.stringify(_tileset.call("get_last_error")),
			]
		)
		return
	await get_tree().process_frame
	await get_tree().process_frame
	if not bool(_tileset.call("is_streaming_paused")):
		failures.push_back(
			"cycle %d did not enter paused state" % iteration
		)
	if not bool(_tileset.call("resume_streaming")):
		failures.push_back(
			"cycle %d resume rejected: %s"
			% [
				iteration,
				JSON.stringify(_tileset.call("get_last_error")),
			]
		)
		return
	await get_tree().process_frame
	await get_tree().process_frame
	if bool(_tileset.call("is_streaming_paused")):
		failures.push_back(
			"cycle %d remained paused after resume" % iteration
		)


func _validate_root_baseline(
	iteration: int,
	stats: Dictionary,
	failures: Array[String]
) -> void:
	if Array(stats.get("approved_content", [])).size() != 39:
		failures.push_back(
			"cycle %d root did not expose 39 approved URIs"
			% iteration
		)
	if int(stats.get("root_request_count", 0)) != 1:
		failures.push_back(
			"cycle %d root request count was not one" % iteration
		)
	for key: String in [
		"selected_tiles",
		"resident_tiles",
		"loading_tiles",
		"content_io_started_count",
		"successful_content_io_count",
		"converter_invocation_count",
		"render_ready_publications",
		"cpu_bytes",
		"gpu_bytes",
		"staging_bytes",
		"transition_bytes",
		"live_renderer_resources",
		"reserved_content_tickets",
		"bound_content_tickets",
	]:
		if int(stats.get(key, -1)) != 0:
			failures.push_back(
				"cycle %d root baseline %s was %s"
				% [iteration, key, stats.get(key)]
			)
	for key: String in [
		"selected_g",
		"prefetch_g",
		"eligible_g",
		"requested_g",
		"decoded_g",
		"ready_g",
		"resident_g",
		"retiring_g",
		"content_events",
	]:
		if not Array(stats.get(key, [])).is_empty():
			failures.push_back(
				"cycle %d root baseline %s was not empty"
				% [iteration, key]
			)


func _settled_ready(stats: Dictionary) -> bool:
	if (
		not bool(_tileset.call("is_first_content_ready"))
		or Array(stats.get("selected_g", [])).size()
			!= EXPECTED_SELECTED
		or Array(stats.get("eligible_g", [])).size()
			!= EXPECTED_SELECTED
		or Array(stats.get("decoded_g", [])).size()
			!= EXPECTED_SELECTED
		or Array(stats.get("ready_g", [])).size()
			!= EXPECTED_SELECTED
		or Array(stats.get("resident_g", [])).size()
			!= EXPECTED_SELECTED
		or not Array(stats.get("requested_g", [])).is_empty()
		or int(stats.get("render_ready_publications", 0))
			!= EXPECTED_SELECTED
		or int(stats.get("content_io_started_count", 0))
			!= EXPECTED_SELECTED
		or int(stats.get("converter_invocation_count", 0))
			!= EXPECTED_SELECTED
		or int(stats.get("live_renderer_resources", 0))
			!= EXPECTED_SELECTED
		or int(stats.get("bound_content_tickets", 0))
			!= EXPECTED_SELECTED
	):
		return false
	return true


func _public_unload_baseline_error(stats: Dictionary) -> Dictionary:
	var nonzero: Dictionary = {}
	for key: String in [
		"selected_tiles",
		"resident_tiles",
		"loading_tiles",
		"failed_tiles",
		"work_suppressed_completions",
		"reserved_content_tickets",
		"bound_content_tickets",
		"terminal_content_tickets",
		"live_renderer_resources",
		"pending_render_retirements",
		"cpu_bytes",
		"gpu_bytes",
		"staging_bytes",
		"transition_bytes",
		"pending_retirement_bytes",
	]:
		if int(stats.get(key, -1)) != 0:
			nonzero[key] = stats.get(key)
	for key: String in [
		"cesium_tileset_live",
		"composite_prepare_owner_live",
		"destruction_pending",
	]:
		if bool(stats.get(key, true)):
			nonzero[key] = stats.get(key)
	if not bool(stats.get("work_safe_to_release", false)):
		nonzero["work_safe_to_release"] = false
	if not bool(stats.get("feature_safe_to_release", false)):
		nonzero["feature_safe_to_release"] = false
	return nonzero


func _wait_for_renderer_baseline() -> Dictionary:
	var snapshot: Dictionary = {}
	for _frame in range(MAX_BASELINE_FRAMES):
		await get_tree().process_frame
		snapshot = _residency_snapshot()
		if _renderer_baseline_error(snapshot).is_empty():
			return snapshot
	return snapshot


func _renderer_baseline_error(residency: Dictionary) -> Dictionary:
	if residency.is_empty():
		return {}
	var nonzero: Dictionary = {}
	for key: String in [
		"page_count",
		"ready_page_count",
		"uploading_page_count",
		"retiring_page_count",
		"resident_bytes",
		"resident_class_bytes",
	]:
		if int(residency.get(key, -1)) != 0:
			nonzero[key] = residency.get(key)
	var native := Dictionary(residency.get("native_snapshot", {}))
	for key: String in [
		"page_count",
		"physical_resident_page_count",
		"physical_resident_bytes",
		"physical_retiring_page_count",
		"physical_retiring_bytes",
		"pending_upload_slice_count",
		"pending_completion_proofs",
		"pending_readiness",
		"upload_binding_count",
		"staging_committed_bytes",
		"queued_publications",
		"queued_retirements",
		"active_transition_count",
		"test_held_completion_proofs",
	]:
		if int(native.get(key, -1)) != 0:
			nonzero["native." + key] = native.get(key)
	if not bool(native.get("terminal_zero", false)):
		nonzero["native.terminal_zero"] = false
	return nonzero


func _compact_stats(stats: Dictionary) -> Dictionary:
	return {
		"generation": int(stats.get("generation", 0)),
		"feature_generation":
			int(stats.get("feature_tileset_generation", 0)),
		"selected": Array(stats.get("selected_g", [])).size(),
		"requested": Array(stats.get("requested_g", [])).size(),
		"decoded": Array(stats.get("decoded_g", [])).size(),
		"ready": Array(stats.get("ready_g", [])).size(),
		"resident": Array(stats.get("resident_g", [])).size(),
		"retiring": Array(stats.get("retiring_g", [])).size(),
		"content_io": int(stats.get("content_io_started_count", 0)),
		"converter_invocations":
			int(stats.get("converter_invocation_count", 0)),
		"ready_publications":
			int(stats.get("render_ready_publications", 0)),
		"active_work": int(stats.get("loading_tiles", 0)),
		"reserved_tickets":
			int(stats.get("reserved_content_tickets", 0)),
		"bound_tickets": int(stats.get("bound_content_tickets", 0)),
		"terminal_tickets":
			int(stats.get("terminal_content_tickets", 0)),
		"live_resources":
			int(stats.get("live_renderer_resources", 0)),
		"cpu_bytes": int(stats.get("cpu_bytes", 0)),
		"gpu_bytes": int(stats.get("gpu_bytes", 0)),
		"staging_bytes": int(stats.get("staging_bytes", 0)),
		"transition_bytes": int(stats.get("transition_bytes", 0)),
	}


func _compact_residency(residency: Dictionary) -> Dictionary:
	if residency.is_empty():
		return {}
	var native := Dictionary(residency.get("native_snapshot", {}))
	return {
		"page_count": int(residency.get("page_count", 0)),
		"retiring_page_count":
			int(residency.get("retiring_page_count", 0)),
		"native_page_count": int(native.get("page_count", 0)),
		"native_retiring_page_count":
			int(native.get("physical_retiring_page_count", 0)),
		"pending_completion_proofs":
			int(native.get("pending_completion_proofs", 0)),
		"held_completion_proofs":
			int(native.get("test_held_completion_proofs", 0)),
		"staging_bytes":
			int(native.get("staging_committed_bytes", 0)),
		"terminal_zero": bool(native.get("terminal_zero", false)),
		"stale_completion_callbacks":
			int(native.get("stale_completion_callbacks", 0)),
	}


func _residency_snapshot() -> Dictionary:
	var manager = GaussianRenderManagerScript.get_instance()
	return (
		manager.get_residency_snapshot()
		if manager != null
		else {}
	)


func _native_snapshot() -> Dictionary:
	var residency := _residency_snapshot()
	return Dictionary(residency.get("native_snapshot", {}))


func _ensure_view_registered(
	iteration: int,
	failures: Array[String]
) -> bool:
	if bool(_view.call("is_registered")):
		return true
	if bool(_view.call("register_view")):
		return true
	failures.push_back(
		"cycle %d view registration failed: %s"
		% [
			iteration,
			JSON.stringify(_view.call("get_last_error")),
		]
	)
	return false


func _render_test_operation(
	operation: String,
	frames: int
) -> Dictionary:
	if _render_operation_pending:
		return {
			"accepted": false,
			"status": "RENDER_OPERATION_ALREADY_PENDING",
		}
	_render_operation_pending = true
	_render_operation_result = {}
	RenderingServer.call_on_render_thread(
		_run_render_test_operation.bind(operation, frames)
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


func _run_render_test_operation(
	operation: String,
	frames: int
) -> void:
	var result := {
		"accepted": false,
		"status": "NATIVE_RUNTIME_MISSING",
	}
	if Engine.has_singleton(&"GDSpatialGaussianRuntimeInternal"):
		var runtime = Engine.get_singleton(
			&"GDSpatialGaussianRuntimeInternal"
		)
		if operation == "configure_completion_delay":
			result = runtime.call(
				&"configure_completion_delay_for_test",
				frames
			)
		elif operation == "pump_completion_delay":
			result = runtime.call(
				&"pump_completion_delay_for_test"
			)
		else:
			result = {
				"accepted": false,
				"status": "UNKNOWN_RENDER_OPERATION",
			}
	call_deferred("_complete_render_test_operation", result)


func _complete_render_test_operation(result: Dictionary) -> void:
	_render_operation_result = result.duplicate(true)
	_render_operation_pending = false


func _create_scene(failures: Array[String]) -> bool:
	for required: String in [
		"GDSpatialGeoreference3D",
		"GDSpatialView3D",
		"GDSpatialTileset3D",
	]:
		if not ClassDB.class_exists(required):
			failures.push_back("missing ClassDB type: " + required)
			return false

	var environment := Environment.new()
	environment.background_mode = Environment.BG_COLOR
	environment.background_color = Color(0.035, 0.045, 0.06, 1.0)
	_effect = GaussianCompositorScript.new()
	var compositor := Compositor.new()
	compositor.compositor_effects = [_effect]
	var world_environment := WorldEnvironment.new()
	world_environment.environment = environment
	world_environment.compositor = compositor
	add_child(world_environment)

	_camera = Camera3D.new()
	_camera.name = "Camera"
	_camera.current = true
	_camera.fov = 60.0
	_camera.near = 0.1
	_camera.far = 100_000.0
	_camera.position = CAMERA_POSITION
	add_child(_camera)
	_camera.look_at(CAMERA_TARGET, Vector3.UP)

	_georeference = ClassDB.instantiate("GDSpatialGeoreference3D")
	_georeference.name = "Georeference"
	add_child(_georeference)
	_georeference.set(
		"origin_longitude_degrees",
		116.18418608646236
	)
	_georeference.set(
		"origin_latitude_degrees",
		40.232498008481
	)
	_georeference.set("origin_ellipsoidal_height_m", 0.0)
	if not bool(_georeference.call("apply_origin")):
		failures.push_back(
			"georeference setup failed: %s"
			% JSON.stringify(_georeference.call("get_last_error"))
		)
		return false

	_view = ClassDB.instantiate("GDSpatialView3D")
	_view.name = "View"
	add_child(_view)
	_view.set("camera_path", NodePath("../Camera"))

	_tileset = ClassDB.instantiate("GDSpatialTileset3D")
	_tileset.name = "LegacyLdgTileset"
	add_child(_tileset)
	_tileset.set("source_uri", SOURCE_URI)
	_tileset.set(
		"georeference_path",
		NodePath("../Georeference")
	)
	return true


func _finish(
	report: Dictionary,
	failures: Array[String]
) -> void:
	report["failures"] = failures
	report["passed"] = failures.is_empty()
	var output_path := OS.get_environment(
		"GDSPATIAL_LEGACY_LDG_RUNTIME_REPORT"
	)
	if output_path.is_empty():
		output_path = ProjectSettings.globalize_path(
			"res://legacy-ldg-lifecycle-report.json"
		)
	var file := FileAccess.open(output_path, FileAccess.WRITE)
	if file == null:
		push_error(
			"GDSPATIAL_LDG_REPORT_WRITE_FAILED: %s"
			% FileAccess.get_open_error()
		)
		get_tree().quit(1)
		return
	file.store_string(JSON.stringify(report, "\t") + "\n")
	file.close()
	print(
		"[gdspatial-legacy-ldg-runtime] %s (%d failure(s))"
		% [
			"PASS" if failures.is_empty() else "FAIL",
			failures.size(),
		]
	)
	get_tree().quit(0 if failures.is_empty() else 1)
