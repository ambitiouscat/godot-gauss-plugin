extends "res://trace_probe.gd"

# This probe deliberately records the observables exposed by the selected
# streaming profile while making any remaining v3 gaps explicit.  It is a
# single process, single viewport trace over the frozen 39-content fixture; it
# does not add a second selection/request owner.
const TRACE_SCHEMA := "gdspatial-responsive-gaussian-runtime-trace-v1"
const MAXIMUM_SCREEN_SPACE_ERROR_ENV := (
	"GDSPATIAL_TEST_GAUSSIAN_STREAMING_MAXIMUM_SCREEN_SPACE_ERROR"
)
const DEFAULT_MAXIMUM_SCREEN_SPACE_ERROR := 16.0
const MANUAL_V3_INTERACTIVE_MAXIMUM_SCREEN_SPACE_ERROR := 1024.0
const MANUAL_V3_QUALITY_SETTLE_DELAY_SECONDS := 0.25
const MANUAL_V3_RENDER_SCALE := 1.0
const MANUAL_V3_MAXIMUM_SIMULTANEOUS_TILE_LOADS := 16
const TRACE_EXPECTATION_MODE_ENV := (
	"GDSPATIAL_TEST_RESPONSIVE_TRACE_EXPECTATION_MODE"
)
const COLLECT_PAIR_DISTRIBUTION_ENV := (
	"GDSPATIAL_TEST_RESPONSIVE_TRACE_COLLECT_PAIR_DISTRIBUTION"
)
const CAPTURE_FOREGROUND_REAR_ENV := (
	"GDSPATIAL_TEST_RESPONSIVE_TRACE_CAPTURE_FOREGROUND_REAR"
)
const FOREGROUND_REAR_FIRST_ENV := (
	"GDSPATIAL_TEST_RESPONSIVE_TRACE_FOREGROUND_REAR_FIRST"
)
const FOREGROUND_REAR_SECOND_ENV := (
	"GDSPATIAL_TEST_RESPONSIVE_TRACE_FOREGROUND_REAR_SECOND"
)
const PagedCapacity := preload(
	"res://addons/gdgs/runtime/render/gaussian_paged_projection_capacity.gd"
)
const OBSERVATION_STABLE_FRAMES := 30
const ORBIT_FRAMES := 180
const ORBIT_WARMUP_FRAMES := 30
const SETTLE_MIN_FRAMES := 120
const MAX_PHASE_FRAMES := 1800
const ORBIT_YAW_RADIANS := 0.18
const ORBIT_VERTICAL_METERS := 90.0
const ORBIT_TRANSLATION_METERS := 140.0
const FOREGROUND_REAR_STABLE_FRAMES := 8
const FOREGROUND_REAR_MAX_WAIT_FRAMES := 600
const FOREGROUND_REAR_POSITION := Vector3(
	-28.3318099975586,
	224.4490203857422,
	268.390664215088
)

const UNAVAILABLE_V3_TELEMETRY: Array[String] = [
	"render_frontier_g_uri_set",
	"displayed_pages_g_uri_set",
	"per_frame_presented_camera_age_or_visual_age",
	"interactive_settled_quality_state_and_hysteresis",
	"effective_sse_and_internal_render_scale",
	"base_enhancement_readiness_split",
	"first_base_coarse_cover_settled_quality_metrics",
	"per_frame_upload_phase_timings_queue_age_and_starvation",
	"capacity_decision_reason_codes",
	"warm_trace_identity_and_visual_image_metrics",
]

var _viewport: Viewport
var _pair_distribution_pending := false
var _pair_distribution_result: Dictionary = {}


func _ready() -> void:
	call_deferred("_run_responsive_trace")


func _run_responsive_trace() -> void:
	var failures: Array[String] = []
	var profile_mode := OS.get_environment(
		"GDSPATIAL_TEST_GAUSSIAN_STREAMING_PROFILE_MODE"
	)
	if profile_mode.is_empty():
		profile_mode = "manual"
	var maximum_screen_space_error := _read_maximum_screen_space_error(
		failures
	)
	var trace_expectation_mode := OS.get_environment(
		TRACE_EXPECTATION_MODE_ENV
	).strip_edges().to_lower()
	if trace_expectation_mode.is_empty():
		trace_expectation_mode = "frozen"
	if trace_expectation_mode not in ["frozen", "observe"]:
		failures.push_back(
			"responsive trace expectation mode must be frozen or observe"
		)
	var observation_only := trace_expectation_mode == "observe"
	var collect_pair_distribution := (
		OS.get_environment(COLLECT_PAIR_DISTRIBUTION_ENV).strip_edges()
		== "1"
	)
	var capture_foreground_rear := (
		OS.get_environment(CAPTURE_FOREGROUND_REAR_ENV).strip_edges()
		== "1"
	)
	var unavailable_v3_telemetry: Array[String] = (
		UNAVAILABLE_V3_TELEMETRY.duplicate()
	)
	if profile_mode == "manual_v3":
		unavailable_v3_telemetry.erase(
			"render_frontier_g_uri_set"
		)
		unavailable_v3_telemetry.erase(
			"displayed_pages_g_uri_set"
		)
		unavailable_v3_telemetry.erase(
			"per_frame_presented_camera_age_or_visual_age"
		)
		unavailable_v3_telemetry.erase(
			"interactive_settled_quality_state_and_hysteresis"
		)
		unavailable_v3_telemetry.erase(
			"effective_sse_and_internal_render_scale"
		)
	# This trace intentionally skips the MID keyframe on its first forward
	# refinement.  Derive the expected I/O from the URI sets rather than
	# copying TRACE_KEYFRAMES[2]'s 35-count far→mid→near path.
	var direct_far_to_near_cumulative_io := (
		FAR_URIS.size() + NEAR_URIS.size()
	)
	var phase_order: Array[String] = [
		"far_settle",
		"far_orbit",
		"near_settle",
		"near_orbit_translation",
		"settle",
	]
	if capture_foreground_rear:
		phase_order.push_back("foreground_rear_settle")
	phase_order.append_array([
		"reverse_mid_settle",
		"reverse_far_settle",
	])
	var report := {
		"schema": TRACE_SCHEMA,
		"source_uri": SOURCE_URI,
		"content_count": 39,
		"runtime_process_id": OS.get_process_id(),
		"runtime_run_id": OS.get_environment(
			"GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID"
		),
		"cold_partition": OS.get_environment(
			"GDSPATIAL_LEGACY_LDG_COLD_PARTITION"
		),
		"rendering_driver": RenderingServer.get_current_rendering_driver_name(),
		"rendering_method": RenderingServer.get_current_rendering_method(),
		"gaussian_streaming_profile_mode": profile_mode,
		"maximum_screen_space_error": maximum_screen_space_error,
		"trace_expectation_mode": trace_expectation_mode,
		"input_configuration": {
			"gaussian_streaming_profile_mode": profile_mode,
			"maximum_screen_space_error": maximum_screen_space_error,
			"maximum_screen_space_error_source": MAXIMUM_SCREEN_SPACE_ERROR_ENV,
			"trace_expectation_mode": trace_expectation_mode,
			"trace_expectation_mode_source": TRACE_EXPECTATION_MODE_ENV,
			"collect_pair_distribution": collect_pair_distribution,
			"collect_pair_distribution_source": COLLECT_PAIR_DISTRIBUTION_ENV,
			"capture_foreground_rear": capture_foreground_rear,
			"capture_foreground_rear_source": CAPTURE_FOREGROUND_REAR_ENV,
		},
		"profile_maximum_screen_space_error": -1.0,
		"viewport_size": Vector2i.ZERO,
		"trace_contract": {
			"phase_order": phase_order,
			"orbit_frames": ORBIT_FRAMES,
			"orbit_warmup_frames": ORBIT_WARMUP_FRAMES,
			"settle_minimum_frames": SETTLE_MIN_FRAMES,
			"max_phase_frames": MAX_PHASE_FRAMES,
			"expectation_mode": trace_expectation_mode,
			"observation_stable_frames": OBSERVATION_STABLE_FRAMES,
			"selection_authority": "Cesium GDSpatialView3D telemetry",
			"near_settle_retiring_asserted": false,
			"retiring_assertion_policy": (
				"exact only when the predecessor keyframe is explicit; "
				+ "record-only for direct far-to-near jump"
			),
			"manual_v2_hole_tolerance": {
				"forbid_holes": false,
				"publication_policy": "PARENT_COVERED_GROUPS",
				"policy_value_source": (
					"ClassDB.class_get_integer_constant"
				),
			},
			"direct_far_to_near_io_policy": {
				"source_expression": "FAR_URIS.size()+NEAR_URIS.size()",
				"expected_cumulative_io": direct_far_to_near_cumulative_io,
				"reused_for_near_settle": true,
				"reused_for_settle": true,
				"skipped_keyframe": "forward_mid",
			},
			"displayed_set_source": (
				"renderer_residency.committed_views/page_table"
				+ "; latest_telemetry.displayed_page_uris when complete"
			),
		},
		"available_telemetry": [
			"selected_g_prefetch_g_eligible_g_requested_g",
			"decoded_g_ready_g_resident_g_retiring_g",
			"content_io_decode_event_counters",
			"renderer_residency_committed_views_and_page_table",
			"viewport_wall_process_cpu_render_cpu_render_gpu_timing",
			"request_budget_and_device_residency_counters",
		],
		"unavailable_v3_telemetry": unavailable_v3_telemetry,
		"root_baseline": {},
		"phases": [],
		"near_pair_distribution": null,
		"foreground_rear_capture": null,
		"unload": {},
		"failures": failures,
		"passed": false,
	}
	if not failures.is_empty():
		await _finish(report, failures)
		return

	DisplayServer.window_set_vsync_mode(DisplayServer.VSYNC_DISABLED)
	Engine.max_fps = 0
	_viewport = get_viewport()
	if _viewport != null:
		report["viewport_size"] = Vector2i(
			_viewport.get_visible_rect().size
		)
		var viewport_rid := _viewport.get_viewport_rid()
		if viewport_rid.is_valid():
			RenderingServer.viewport_set_measure_render_time(
				viewport_rid,
				true
			)

	if not _create_scene(failures):
		await _finish(report, failures)
		return

	_tileset = ClassDB.instantiate("GDSpatialTileset3D")
	if _tileset == null:
		failures.push_back("GDSpatialTileset3D could not be instantiated")
		await _finish(report, failures)
		return
	_tileset.name = "LegacyLdgResponsiveTraceTileset"
	add_child(_tileset)
	_tileset.set("source_uri", SOURCE_URI)
	_tileset.set("georeference_path", NodePath("../Georeference"))
	if not _assign_profile(
		profile_mode,
		maximum_screen_space_error,
		failures
	):
		await _unload_and_finish_report(report, failures)
		return
	if not bool(_tileset.call("request_load")):
		failures.push_back(
			"responsive trace request_load rejected: %s"
			% JSON.stringify(_tileset.call("get_last_error"))
		)
		await _unload_and_finish_report(report, failures)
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
	var resolved_profile: Dictionary = Dictionary(
		root_stats.get("gaussian_streaming_profile", {})
	).duplicate(true)
	var resolved_quality := Dictionary(resolved_profile.get("quality", {}))
	var profile_maximum_screen_space_error := float(
		resolved_quality.get("maximum_screen_space_error", -1.0)
	)
	report["profile_maximum_screen_space_error"] = (
		profile_maximum_screen_space_error
	)
	report["root_baseline"] = {
		"frames": root_frames,
		"root_ready": bool(_tileset.call("is_root_ready")),
		"first_content_ready": bool(
			_tileset.call("is_first_content_ready")
		),
		"stats": _compact_stats(root_stats),
		"profile": resolved_profile,
	}
	if profile_mode in ["manual", "manual_v2", "manual_v3"] and (
		not is_finite(profile_maximum_screen_space_error)
		or profile_maximum_screen_space_error
			!= maximum_screen_space_error
	):
		failures.push_back(
			(
				"responsive trace resolved profile maximum_screen_space_error "
				+ "did not match input %.17g (observed %.17g)"
			)
			% [maximum_screen_space_error, profile_maximum_screen_space_error]
		)
	if not bool(_tileset.call("is_root_ready")):
		failures.push_back("responsive trace root did not become ready")
	if Array(root_stats.get("approved_content", [])).size() != 39:
		failures.push_back("responsive trace root closure is not exactly 39 URIs")
	for key: String in [
		"content_io_started_count",
		"successful_content_io_count",
		"converter_invocation_count",
		"converter_success_count",
	]:
		if int(root_stats.get(key, -1)) != 0:
			failures.push_back("root baseline eagerly touched " + key)
	if String(root_stats.get("source_raw_cache_mode", "")) != (
		"none_project_res_process_local"
	):
		failures.push_back("responsive trace root owns an unexpected raw cache")
	if not String(
		root_stats.get("source_security_partition_id", "")
	).begins_with("project-res-v1:res://"):
		failures.push_back("responsive trace source security partition is invalid")
	if not failures.is_empty():
		await _unload_and_finish_report(report, failures)
		return
	if not _register_view(failures):
		await _unload_and_finish_report(report, failures)
		return

	var phases: Array = report["phases"]
	var far_definition: Dictionary = TRACE_KEYFRAMES[0]
	phases.push_back(
		await _run_settle_phase(
			"far_settle",
			far_definition,
			failures,
			true,
			observation_only
		)
	)
	phases.push_back(
		await _run_orbit_phase(
			"far_orbit",
			Vector3(far_definition["position"]),
			false
		)
	)
	var near_definition: Dictionary = TRACE_KEYFRAMES[2].duplicate(true)
	near_definition["cumulative_io"] = direct_far_to_near_cumulative_io
	near_definition["io_policy"] = "direct_far_plus_near"
	phases.push_back(
		await _run_settle_phase(
			"near_settle",
			near_definition,
			failures,
			false,
			observation_only
		)
	)
	phases.push_back(
		await _run_orbit_phase(
			"near_orbit_translation",
			Vector3(near_definition["position"]),
			true
		)
	)
	var settle_definition: Dictionary = near_definition.duplicate(true)
	settle_definition["id"] = "settle"
	settle_definition["retiring"] = []
	phases.push_back(
		await _run_settle_phase(
			"settle",
			settle_definition,
			failures,
			true,
			observation_only
		)
	)
	if collect_pair_distribution:
		report["near_pair_distribution"] = (
			await _collect_page_tile_pair_distribution(failures)
		)
	if capture_foreground_rear:
		var foreground_rear_definition := {
			"id": "foreground_rear_close",
			"position": FOREGROUND_REAR_POSITION,
			"selected": [],
			"retiring": [],
			"cumulative_io": direct_far_to_near_cumulative_io,
			"io_policy": "record_only_fixed_close_pose",
		}
		phases.push_back(
			await _run_settle_phase(
				"foreground_rear_settle",
				foreground_rear_definition,
				failures,
				false,
				true
			)
		)
		report["foreground_rear_capture"] = (
			await _capture_foreground_rear(failures)
		)
	var reverse_mid_definition: Dictionary = TRACE_KEYFRAMES[3]
	phases.push_back(
		await _run_settle_phase(
			"reverse_mid_settle",
			reverse_mid_definition,
			failures,
			true,
			observation_only
		)
	)
	var reverse_far_definition: Dictionary = TRACE_KEYFRAMES[4]
	phases.push_back(
		await _run_settle_phase(
			"reverse_far_settle",
			reverse_far_definition,
			failures,
			true,
			observation_only
		)
	)
	report["phases"] = phases
	if int(_tileset.call("get_streaming_state")) == 4:
		failures.push_back("responsive trace tileset entered FAILED")
	await _unload_and_finish_report(report, failures)


func _capture_foreground_rear(failures: Array[String]) -> Dictionary:
	var readiness := await _wait_foreground_rear_readiness()
	if not bool(readiness.get("accepted", false)):
		failures.push_back(
			"foreground/rear fixed pose did not reach current displayed evidence"
		)
		return readiness
	var first_path := OS.get_environment(FOREGROUND_REAR_FIRST_ENV)
	var second_path := OS.get_environment(FOREGROUND_REAR_SECOND_ENV)
	if first_path.is_empty() or second_path.is_empty():
		failures.push_back("foreground/rear capture paths are missing")
		return {
			"accepted": false,
			"error_id": "CAPTURE_PATH_MISSING",
			"readiness": readiness,
		}
	await RenderingServer.frame_post_draw
	var first_image := _viewport.get_texture().get_image()
	var first_error := (
		first_image.save_png(first_path)
		if not first_image.is_empty()
		else ERR_UNAVAILABLE
	)
	for _frame: int in range(2):
		await get_tree().process_frame
	await RenderingServer.frame_post_draw
	var second_image := _viewport.get_texture().get_image()
	var second_error := (
		second_image.save_png(second_path)
		if not second_image.is_empty()
		else ERR_UNAVAILABLE
	)
	var dimensions_match := (
		not first_image.is_empty()
		and not second_image.is_empty()
		and first_image.get_size() == second_image.get_size()
		and first_image.get_format() == second_image.get_format()
	)
	var difference := (
		_image_byte_difference(first_image, second_image)
		if dimensions_match
		else {
			"comparable": false,
			"different_bytes": null,
			"maximum_byte_delta": null,
		}
	)
	var accepted := (
		first_error == OK
		and second_error == OK
		and dimensions_match
	)
	if not accepted:
		failures.push_back(
			"foreground/rear fixed-pose image capture failed"
		)
	return {
		"accepted": accepted,
		"schema": "gdspatial-gaussian-foreground-rear-capture-v1",
		"test_only_blocking_readback": true,
		"camera": {
			"position": _vec3_array(_camera.global_position),
			"target": _vec3_array(CAMERA_TARGET),
			"projection": int(_camera.projection),
			"fov_degrees": _camera.fov,
			"near_m": _camera.near,
			"far_m": _camera.far,
		},
		"viewport": [
			int(_viewport.get_visible_rect().size.x),
			int(_viewport.get_visible_rect().size.y),
		],
		"readiness": readiness,
		"first": {
			"path": first_path,
			"save_error": first_error,
			"width": first_image.get_width(),
			"height": first_image.get_height(),
			"format": int(first_image.get_format()),
			"sha256": (
				FileAccess.get_sha256(first_path)
				if first_error == OK
				else ""
			),
		},
		"second": {
			"path": second_path,
			"save_error": second_error,
			"width": second_image.get_width(),
			"height": second_image.get_height(),
			"format": int(second_image.get_format()),
			"sha256": (
				FileAccess.get_sha256(second_path)
				if second_error == OK
				else ""
			),
		},
		"difference": difference,
	}


func _wait_foreground_rear_readiness() -> Dictionary:
	var stable_frames := 0
	var last_stats: Dictionary = {}
	var last_residency: Dictionary = {}
	for frame: int in range(1, FOREGROUND_REAR_MAX_WAIT_FRAMES + 1):
		await get_tree().process_frame
		last_stats = _tileset.call("get_streaming_stats")
		last_residency = _capture_residency_snapshot()
		var telemetry := Dictionary(
			last_residency.get("latest_telemetry", {})
		)
		var render_frontier: Variant = telemetry.get(
			"render_frontier_uris",
			null
		)
		var displayed_pages: Variant = telemetry.get(
			"displayed_page_uris",
			null
		)
		var current := (
			render_frontier is Array
			and displayed_pages is Array
			and not (render_frontier as Array).is_empty()
			and not (displayed_pages as Array).is_empty()
			and int(telemetry.get("frontier_payload_epoch", 0)) > 0
			and int(telemetry.get(
				"displayed_frontier_payload_epoch",
				-1
			)) == int(telemetry.get("frontier_payload_epoch", 0))
			and int(telemetry.get("presented_camera_age_frames", -1)) == 0
			and String(telemetry.get("quality_state", "")) == "SETTLED"
			and int(telemetry.get("pending_completion_count", -1)) == 0
		)
		stable_frames = stable_frames + 1 if current else 0
		if stable_frames >= FOREGROUND_REAR_STABLE_FRAMES:
			return {
				"accepted": true,
				"wait_frames": frame,
				"stable_frames": stable_frames,
				"stats": _compact_stats(last_stats),
				"residency": _compact_residency(last_residency),
				"latest_renderer_telemetry": (
					_compact_latest_telemetry(telemetry)
				),
			}
	return {
		"accepted": false,
		"error_id": "CURRENT_DISPLAYED_EVIDENCE_TIMEOUT",
		"wait_frames": FOREGROUND_REAR_MAX_WAIT_FRAMES,
		"stable_frames": stable_frames,
		"stats": _compact_stats(last_stats),
		"residency": _compact_residency(last_residency),
		"latest_renderer_telemetry": _compact_latest_telemetry(
			Dictionary(last_residency.get("latest_telemetry", {}))
		),
	}


func _image_byte_difference(first: Image, second: Image) -> Dictionary:
	var first_data := first.get_data()
	var second_data := second.get_data()
	if first_data.size() != second_data.size():
		return {
			"comparable": false,
			"different_bytes": null,
			"maximum_byte_delta": null,
		}
	var different_bytes := 0
	var maximum_byte_delta := 0
	for index: int in range(first_data.size()):
		var delta := absi(int(first_data[index]) - int(second_data[index]))
		if delta > 0:
			different_bytes += 1
		maximum_byte_delta = maxi(maximum_byte_delta, delta)
	return {
		"comparable": true,
		"byte_count": first_data.size(),
		"different_bytes": different_bytes,
		"maximum_byte_delta": maximum_byte_delta,
	}


func _collect_page_tile_pair_distribution(
	failures: Array[String]
) -> Dictionary:
	if _pair_distribution_pending:
		failures.push_back("pair distribution diagnostic is already pending")
		return {"accepted": false, "error_id": "ALREADY_PENDING"}
	_pair_distribution_pending = true
	_pair_distribution_result = {}
	RenderingServer.call_on_render_thread(
		_collect_page_tile_pair_distribution_on_render_thread
	)
	var wait_frames := 0
	while _pair_distribution_pending and wait_frames < 600:
		await get_tree().process_frame
		wait_frames += 1
	if _pair_distribution_pending:
		_pair_distribution_pending = false
		failures.push_back("pair distribution diagnostic timed out")
		return {
			"accepted": false,
			"error_id": "TIMEOUT",
			"wait_frames": wait_frames,
		}
	var result := _pair_distribution_result.duplicate(true)
	result["wait_frames"] = wait_frames
	if not bool(result.get("accepted", false)):
		failures.push_back(
			"pair distribution diagnostic failed: %s"
			% JSON.stringify(result)
		)
	return result


func _collect_page_tile_pair_distribution_on_render_thread() -> void:
	var result := _collect_page_tile_pair_distribution_now()
	call_deferred(&"_complete_pair_distribution", result)


func _complete_pair_distribution(result: Dictionary) -> void:
	_pair_distribution_result = result.duplicate(true)
	_pair_distribution_pending = false


func _collect_page_tile_pair_distribution_now() -> Dictionary:
	var started_usec := Time.get_ticks_usec()
	var manager = GaussianRenderManagerScript.get_instance()
	if manager == null or manager.get_renderer_mode() != "paged":
		return {
			"accepted": false,
			"error_id": "PAGED_MANAGER_UNAVAILABLE",
		}
	var cache: Variant = manager.get("_paged_gpu_state_cache")
	if cache == null:
		return {
			"accepted": false,
			"error_id": "PAGED_CACHE_UNAVAILABLE",
		}
	var views_value: Variant = cache.get("_views")
	if not views_value is Dictionary:
		return {"accepted": false, "error_id": "VIEW_TABLE_UNAVAILABLE"}
	var views: Dictionary = views_value
	if views.size() != 1:
		return {
			"accepted": false,
			"error_id": "VIEW_COUNT_UNEXPECTED",
			"view_count": views.size(),
		}
	var state: Variant = views.values()[0]
	var stream: Dictionary = cache.call(&"collect_stream", state, 0)
	var emitted_pairs := int(stream.get("emitted_pairs", -1))
	var pair_capacity := int(stream.get("pair_capacity", -1))
	if (
		emitted_pairs <= 0
		or pair_capacity <= 0
		or emitted_pairs > pair_capacity
	):
		return {
			"accepted": false,
			"error_id": "STREAM_TELEMETRY_INVALID",
			"stream": stream,
		}
	var descriptors_value: Variant = state.get("descriptors")
	var context: Variant = state.get("context")
	if not descriptors_value is Dictionary or context == null:
		return {
			"accepted": false,
			"error_id": "VIEW_DESCRIPTORS_UNAVAILABLE",
		}
	var descriptors: Dictionary = descriptors_value
	for descriptor_name: String in [
		"sort_keys",
		"sort_values",
		"projection_ranges",
	]:
		if not descriptors.has(descriptor_name):
			return {
				"accepted": false,
				"error_id": "DESCRIPTOR_MISSING",
				"descriptor": descriptor_name,
			}
	var device: RenderingDevice = context.device
	var key_bytes_required := emitted_pairs * 16
	var value_bytes_required := emitted_pairs * 4
	var key_bytes: PackedByteArray = device.buffer_get_data(
		descriptors["sort_keys"].rid,
		0,
		key_bytes_required
	)
	var value_bytes: PackedByteArray = device.buffer_get_data(
		descriptors["sort_values"].rid,
		0,
		value_bytes_required
	)
	if (
		key_bytes.size() < key_bytes_required
		or value_bytes.size() < value_bytes_required
	):
		return {
			"accepted": false,
			"error_id": "PAIR_BUFFER_READBACK_SHORT",
			"key_bytes": key_bytes.size(),
			"key_bytes_required": key_bytes_required,
			"value_bytes": value_bytes.size(),
			"value_bytes_required": value_bytes_required,
		}
	var maximum_scratch_splat_id := -1
	for entry_index in emitted_pairs:
		maximum_scratch_splat_id = maxi(
			maximum_scratch_splat_id,
			int(value_bytes.decode_u32(entry_index * 4))
		)
	var projection_bytes_required := (
		(maximum_scratch_splat_id + 1)
		* PagedCapacity.PROJECTION_RANGE_BYTES_PER_SPLAT
	)
	var projection_bytes: PackedByteArray = device.buffer_get_data(
		descriptors["projection_ranges"].rid,
		0,
		projection_bytes_required
	)
	if projection_bytes.size() < projection_bytes_required:
		return {
			"accepted": false,
			"error_id": "PROJECTION_BUFFER_READBACK_SHORT",
			"projection_bytes": projection_bytes.size(),
			"projection_bytes_required": projection_bytes_required,
		}

	var tile_totals: Dictionary = {}
	var page_tile_totals: Dictionary = {}
	var page_pairs: Dictionary = {}
	var pages_per_tile: Dictionary = {}
	for entry_index in emitted_pairs:
		var screen_bin_id := int(key_bytes.decode_u32(entry_index * 16))
		var scratch_splat_id := int(
			value_bytes.decode_u32(entry_index * 4)
		)
		var projection_offset := (
			scratch_splat_id
			* PagedCapacity.PROJECTION_RANGE_BYTES_PER_SPLAT
		)
		var page_id := int(
			projection_bytes.decode_u32(projection_offset + 36)
		)
		var page_tile_key := (
			(screen_bin_id << 32) | (page_id & 0xffff_ffff)
		)
		tile_totals[screen_bin_id] = int(
			tile_totals.get(screen_bin_id, 0)
		) + 1
		page_pairs[page_id] = int(page_pairs.get(page_id, 0)) + 1
		if not page_tile_totals.has(page_tile_key):
			page_tile_totals[page_tile_key] = 0
			pages_per_tile[screen_bin_id] = int(
				pages_per_tile.get(screen_bin_id, 0)
			) + 1
		page_tile_totals[page_tile_key] = int(
			page_tile_totals[page_tile_key]
		) + 1

	var page_pair_rows: Array[Dictionary] = []
	var page_ids: Array = page_pairs.keys()
	page_ids.sort()
	for page_id_value: Variant in page_ids:
		page_pair_rows.push_back({
			"page_id": int(page_id_value),
			"pairs": int(page_pairs[page_id_value]),
		})
	var texture_size: Vector2i = state.get("texture_size")
	var tile_grid := Vector2i(
		ceili(float(texture_size.x) / float(PagedCapacity.TILE_SIZE)),
		ceili(float(texture_size.y) / float(PagedCapacity.TILE_SIZE))
	)
	var logical_point_count := int(state.get("logical_point_count"))
	var page_local_merge_oracle := _compute_page_local_merge_oracle(
		key_bytes,
		value_bytes,
		projection_bytes,
		emitted_pairs
	)
	return {
		"schema": "gdspatial-responsive-page-tile-pair-distribution-v1",
		"accepted": bool(page_local_merge_oracle.get("accepted", false)),
		"scope": (
			"test-only blocking terminal readback after the near settled phase; "
			+ "never called by the production frame path"
		),
		"blocking_readback": true,
		"texture_size": [texture_size.x, texture_size.y],
		"tile_size": PagedCapacity.TILE_SIZE,
		"tile_grid": [tile_grid.x, tile_grid.y],
		"tile_capacity": tile_grid.x * tile_grid.y,
		"nonempty_tiles": tile_totals.size(),
		"logical_splats": logical_point_count,
		"emitted_pairs": emitted_pairs,
		"pair_capacity": pair_capacity,
		"pairs_per_logical_splat": (
			float(emitted_pairs) / float(logical_point_count)
			if logical_point_count > 0
			else -1.0
		),
		"pairs_per_nonempty_tile": _integer_distribution_summary(
			Array(tile_totals.values())
		),
		"active_pages_per_nonempty_tile": _integer_distribution_summary(
			Array(pages_per_tile.values())
		),
		"pairs_per_nonempty_page_tile": _integer_distribution_summary(
			Array(page_tile_totals.values())
		),
		"page_pairs": page_pair_rows,
		"page_local_merge_oracle": page_local_merge_oracle,
		"readback_bytes": {
			"sort_keys": key_bytes.size(),
			"sort_values": value_bytes.size(),
			"projection_ranges": projection_bytes.size(),
		},
		"collection_wall_msec": snappedf(
			float(Time.get_ticks_usec() - started_usec) / 1000.0,
			0.001
		),
	}


func _compute_page_local_merge_oracle(
	key_bytes: PackedByteArray,
	value_bytes: PackedByteArray,
	projection_bytes: PackedByteArray,
	emitted_pairs: int
) -> Dictionary:
	var started_usec := Time.get_ticks_usec()
	if emitted_pairs <= 0:
		return {"accepted": false, "error_id": "EMPTY_PAIR_STREAM"}
	var entry_depths := PackedInt64Array()
	var entry_page_ids := PackedInt64Array()
	var entry_point_indices := PackedInt64Array()
	entry_depths.resize(emitted_pairs)
	entry_page_ids.resize(emitted_pairs)
	entry_point_indices.resize(emitted_pairs)
	var page_counts: Dictionary = {}
	for entry_index in emitted_pairs:
		var scratch_splat_id := int(
			value_bytes.decode_u32(entry_index * 4)
		)
		var projection_offset := (
			scratch_splat_id
			* PagedCapacity.PROJECTION_RANGE_BYTES_PER_SPLAT
		)
		if (
			projection_offset < 0
			or projection_offset + 44 > projection_bytes.size()
		):
			return {
				"accepted": false,
				"error_id": "PROJECTION_ENTRY_OUT_OF_RANGE",
				"entry_index": entry_index,
				"scratch_splat_id": scratch_splat_id,
			}
		var page_id := int(
			projection_bytes.decode_u32(projection_offset + 36)
		)
		entry_depths[entry_index] = int(
			key_bytes.decode_u32(entry_index * 16 + 4)
		)
		entry_page_ids[entry_index] = page_id
		entry_point_indices[entry_index] = int(
			projection_bytes.decode_u32(projection_offset + 40)
		)
		page_counts[page_id] = int(page_counts.get(page_id, 0)) + 1

	var page_ids: Array = page_counts.keys()
	page_ids.sort()
	var page_count := page_ids.size()
	if page_count <= 0 or page_count > 32:
		return {
			"accepted": false,
			"error_id": "PAGE_COUNT_OUT_OF_RANGE",
			"page_count": page_count,
		}
	var page_slot_by_id: Dictionary = {}
	var page_bases := PackedInt32Array()
	page_bases.resize(page_count + 1)
	for page_slot in page_count:
		var page_id := int(page_ids[page_slot])
		page_slot_by_id[page_id] = page_slot
		page_bases[page_slot + 1] = (
			page_bases[page_slot] + int(page_counts[page_id])
		)
	if int(page_bases[page_count]) != emitted_pairs:
		return {
			"accepted": false,
			"error_id": "PAGE_COUNT_SUM_MISMATCH",
			"page_count_sum": int(page_bases[page_count]),
			"emitted_pairs": emitted_pairs,
		}

	var page_local_entries := PackedInt32Array()
	page_local_entries.resize(emitted_pairs)
	var write_positions := page_bases.slice(0, page_count)
	var page_tile_ranges: Dictionary = {}
	var noncontiguous_range_count := 0
	for entry_index in emitted_pairs:
		var page_slot := int(
			page_slot_by_id[int(entry_page_ids[entry_index])]
		)
		var destination := int(write_positions[page_slot])
		page_local_entries[destination] = entry_index
		write_positions[page_slot] = destination + 1
		var tile_id := int(key_bytes.decode_u32(entry_index * 16))
		var range_key := (tile_id << 32) | page_slot
		if not page_tile_ranges.has(range_key):
			page_tile_ranges[range_key] = Vector2i(destination, 1)
		else:
			var existing: Vector2i = page_tile_ranges[range_key]
			if existing.x + existing.y != destination:
				noncontiguous_range_count += 1
			existing.y += 1
			page_tile_ranges[range_key] = existing

	var merged_pairs := 0
	var comparisons := 0
	var mismatch_count := 0
	var first_mismatch: Dictionary = {}
	var maximum_active_pages_per_tile := 0
	var global_index := 0
	while global_index < emitted_pairs:
		var tile_id := int(key_bytes.decode_u32(global_index * 16))
		var tile_end := global_index + 1
		while (
			tile_end < emitted_pairs
			and int(key_bytes.decode_u32(tile_end * 16)) == tile_id
		):
			tile_end += 1
		var cursors := PackedInt32Array()
		var ends := PackedInt32Array()
		cursors.resize(page_count)
		ends.resize(page_count)
		var active_pages := 0
		for page_slot in page_count:
			var range_key := (tile_id << 32) | page_slot
			if not page_tile_ranges.has(range_key):
				continue
			var page_range: Vector2i = page_tile_ranges[range_key]
			cursors[page_slot] = page_range.x
			ends[page_slot] = page_range.x + page_range.y
			active_pages += 1
		maximum_active_pages_per_tile = maxi(
			maximum_active_pages_per_tile,
			active_pages
		)
		var expected_index := global_index
		while expected_index < tile_end:
			var best_page_slot := -1
			var best_entry_index := -1
			for page_slot in page_count:
				if cursors[page_slot] >= ends[page_slot]:
					continue
				var candidate_entry_index := int(
					page_local_entries[cursors[page_slot]]
				)
				if best_entry_index < 0:
					best_page_slot = page_slot
					best_entry_index = candidate_entry_index
					continue
				comparisons += 1
				if _page_local_entry_before(
					candidate_entry_index,
					best_entry_index,
					entry_depths,
					entry_page_ids,
					entry_point_indices
				):
					best_page_slot = page_slot
					best_entry_index = candidate_entry_index
			if best_page_slot < 0:
				mismatch_count += tile_end - expected_index
				if first_mismatch.is_empty():
					first_mismatch = {
						"tile_id": tile_id,
						"expected_stream_index": expected_index,
						"candidate_stream_exhausted": true,
					}
				break
			if best_entry_index != expected_index:
				mismatch_count += 1
				if first_mismatch.is_empty():
					first_mismatch = {
						"tile_id": tile_id,
						"expected_stream_index": expected_index,
						"candidate_stream_index": best_entry_index,
						"expected_tuple": _page_local_entry_tuple(
							expected_index,
							entry_depths,
							entry_page_ids,
							entry_point_indices
						),
						"candidate_tuple": _page_local_entry_tuple(
							best_entry_index,
							entry_depths,
							entry_page_ids,
							entry_point_indices
						),
					}
			cursors[best_page_slot] += 1
			merged_pairs += 1
			expected_index += 1
		global_index = tile_end

	var accepted := (
		noncontiguous_range_count == 0
		and mismatch_count == 0
		and merged_pairs == emitted_pairs
	)
	return {
		"schema": "gdspatial-responsive-page-local-merge-oracle-v1",
		"accepted": accepted,
		"kind": (
			"CPU k-way merge of page-local subsequences reconstructed from the "
			+ "production globally sorted pair stream"
		),
		"page_count": page_count,
		"page_tile_range_count": page_tile_ranges.size(),
		"merged_pairs": merged_pairs,
		"expected_pairs": emitted_pairs,
		"comparisons": comparisons,
		"mismatch_count": mismatch_count,
		"first_mismatch": first_mismatch,
		"noncontiguous_range_count": noncontiguous_range_count,
		"maximum_active_pages_per_tile": maximum_active_pages_per_tile,
		"wall_msec": snappedf(
			float(Time.get_ticks_usec() - started_usec) / 1000.0,
			0.001
		),
		"limitations": [
			"The oracle proves exact real-stream ordering for the captured settled view; it is not a GPU timing sample.",
			"Projection, pair generation and the source global sort are production outputs; page-local ranges are reconstructed by this test-only diagnostic."
		],
	}


func _page_local_entry_before(
	left_index: int,
	right_index: int,
	entry_depths: PackedInt64Array,
	entry_page_ids: PackedInt64Array,
	entry_point_indices: PackedInt64Array
) -> bool:
	var left_depth := int(entry_depths[left_index])
	var right_depth := int(entry_depths[right_index])
	if left_depth != right_depth:
		return left_depth < right_depth
	var left_page := int(entry_page_ids[left_index])
	var right_page := int(entry_page_ids[right_index])
	if left_page != right_page:
		return left_page < right_page
	return (
		int(entry_point_indices[left_index])
		< int(entry_point_indices[right_index])
	)


func _page_local_entry_tuple(
	entry_index: int,
	entry_depths: PackedInt64Array,
	entry_page_ids: PackedInt64Array,
	entry_point_indices: PackedInt64Array
) -> Dictionary:
	return {
		"ordered_depth": int(entry_depths[entry_index]),
		"page_id": int(entry_page_ids[entry_index]),
		"point_index": int(entry_point_indices[entry_index]),
	}


func _integer_distribution_summary(values: Array) -> Dictionary:
	if values.is_empty():
		return {
			"samples": 0,
			"minimum": 0,
			"p50": 0,
			"p95": 0,
			"p99": 0,
			"maximum": 0,
			"mean": 0.0,
		}
	var sorted: Array = values.duplicate()
	sorted.sort()
	var total := 0
	for value: Variant in sorted:
		total += int(value)
	return {
		"samples": sorted.size(),
		"minimum": int(sorted[0]),
		"p50": int(sorted[int(floor(0.50 * float(sorted.size() - 1)))]),
		"p95": int(sorted[int(floor(0.95 * float(sorted.size() - 1)))]),
		"p99": int(sorted[int(floor(0.99 * float(sorted.size() - 1)))]),
		"maximum": int(sorted[sorted.size() - 1]),
		"mean": float(total) / float(sorted.size()),
	}


func _read_maximum_screen_space_error(failures: Array[String]) -> float:
	var raw_value := OS.get_environment(
		"GDSPATIAL_TEST_GAUSSIAN_STREAMING_MAXIMUM_SCREEN_SPACE_ERROR"
	)
	if raw_value.is_empty():
		raw_value = str(DEFAULT_MAXIMUM_SCREEN_SPACE_ERROR)
	var normalized_value := raw_value.strip_edges()
	if normalized_value.is_empty() or not normalized_value.is_valid_float():
		failures.push_back(
			(
				"responsive trace environment %s must be a finite positive "
				+ "number; received '%s'"
			)
			% [MAXIMUM_SCREEN_SPACE_ERROR_ENV, raw_value]
		)
		return DEFAULT_MAXIMUM_SCREEN_SPACE_ERROR
	var parsed_value := normalized_value.to_float()
	if not is_finite(parsed_value) or parsed_value <= 0.0:
		failures.push_back(
			(
				"responsive trace environment %s must be a finite positive "
				+ "number; received '%s'"
			)
			% [MAXIMUM_SCREEN_SPACE_ERROR_ENV, raw_value]
		)
		return DEFAULT_MAXIMUM_SCREEN_SPACE_ERROR
	return parsed_value


func _assign_profile(
	profile_mode: String,
	maximum_screen_space_error: float,
	failures: Array[String]
) -> bool:
	if profile_mode not in ["manual", "manual_v2", "manual_v3"]:
		return true
	if not ClassDB.class_exists("GDSpatialGaussianStreamingProfile"):
		failures.push_back("Gaussian streaming profile class is unavailable")
		return false
	var profile: Resource = ClassDB.instantiate(
		"GDSpatialGaussianStreamingProfile"
	)
	if profile == null:
		failures.push_back("Gaussian streaming profile could not be instantiated")
		return false
	profile.set("resource_mode", 1)
	profile.set("maximum_screen_space_error", maximum_screen_space_error)
	profile.set("maximum_simultaneous_tile_loads", 8)
	if profile_mode == "manual_v3":
		if not ClassDB.class_has_integer_constant(
			"GDSpatialGaussianStreamingProfile",
			"PAGE_READY_FRONTIER"
		):
			failures.push_back(
				"manual_v3 profile is missing the PAGE_READY_FRONTIER "
				+ "ClassDB constant"
			)
			return false
		# Keep this opt-in profile aligned with gauss-test's acceptance profile.
		profile.set("maximum_simultaneous_tile_loads", MANUAL_V3_MAXIMUM_SIMULTANEOUS_TILE_LOADS)
		profile.set("enable_frustum_culling", true)
		profile.set("culled_screen_space_error", 64.0)
		profile.set("enforce_culled_screen_space_error", false)
		profile.set("preload_ancestors", true)
		profile.set("preload_siblings", false)
		profile.set("tile_cache_unload_time_limit_seconds", 5.0)
		profile.set("resident_retire_grace_frames", 120)
		profile.set(
			"publication_policy",
			ClassDB.class_get_integer_constant(
				"GDSpatialGaussianStreamingProfile",
				"PAGE_READY_FRONTIER"
			)
		)
		profile.set("forbid_holes", false)
		profile.set(
			"interactive_maximum_screen_space_error",
			MANUAL_V3_INTERACTIVE_MAXIMUM_SCREEN_SPACE_ERROR
		)
		profile.set(
			"quality_settle_delay_seconds",
			MANUAL_V3_QUALITY_SETTLE_DELAY_SECONDS
		)
		profile.set("interactive_render_scale", MANUAL_V3_RENDER_SCALE)
		profile.set("internal_render_scale", MANUAL_V3_RENDER_SCALE)
		profile.set("adaptive_render_scale", false)
		profile.set("adaptive_render_scale_floor", 0.5)
		profile.set("enable_interactive_enhancement", false)
		profile.set("upload_bytes_per_frame", 16_777_216)
		profile.set("page_upload_slice_bytes", 4_194_304)
		profile.set("maximum_pending_uploads", 16)
		profile.set("loading_descendant_limit", 32)
		profile.set("total_device_budget_bytes", 6_442_450_944)
		profile.set("resident_bytes", 3_221_225_472)
		profile.set("staging_bytes", 268_435_456)
		profile.set("sort_workspace_bytes_per_view", 536_870_912)
		profile.set("transition_reserve_limit_bytes", 3_221_225_472)
		profile.set("quarantine_bytes", 536_870_912)
		profile.set("maximum_page_bytes", 268_435_456)
		profile.set("maximum_active_views", 2)
		profile.set("decoded_cpu_bytes", 3_221_225_472)
		profile.set("cesium_maximum_cached_bytes", 1_073_741_824)
	elif profile_mode == "manual_v2":
		if not ClassDB.class_has_integer_constant(
			"GDSpatialGaussianStreamingProfile",
			"PARENT_COVERED_GROUPS"
		):
			failures.push_back(
				"manual_v2 profile is missing the "
				+ "PARENT_COVERED_GROUPS ClassDB constant"
			)
			return false
		profile.set("enable_frustum_culling", true)
		profile.set(
			"publication_policy",
			ClassDB.class_get_integer_constant(
				"GDSpatialGaussianStreamingProfile",
				"PARENT_COVERED_GROUPS"
			)
		)
		profile.set(
			"forbid_holes",
			false
		)
	_tileset.set("gaussian_streaming_profile", profile)
	return true


func _run_settle_phase(
	phase_id: String,
	definition: Dictionary,
	failures: Array[String],
	assert_retiring: bool = true,
	observation_only: bool = false
) -> Dictionary:
	var expected := _string_array(definition.get("selected", []))
	var expected_retiring := _string_array(definition.get("retiring", []))
	var expected_io := int(definition.get("cumulative_io", 0))
	_set_camera_position(Vector3(definition["position"]))
	print(
		"[gdspatial-responsive-trace] phase=%s target=%s"
		% [phase_id, str(_camera.global_position)]
	)
	var effective_assert_retiring := assert_retiring and not observation_only
	var phase := {
		"id": phase_id,
		"kind": "settle",
		"keyframe_id": String(definition.get("id", phase_id)),
		"target_position": _vec3_array(_camera.global_position),
		"expected_selected_g": expected,
		"expected_retiring_g": expected_retiring,
		"expectation_mode": "observe" if observation_only else "frozen",
		"retiring_asserted": effective_assert_retiring,
		"retiring_assertion": (
			"exact"
			if effective_assert_retiring
			else (
				"record_only_observation"
				if observation_only
				else "record_only_direct_far_to_near_jump"
			)
		),
		"expected_cumulative_io": expected_io,
		"io_policy": String(
			definition.get("io_policy", "TRACE_KEYFRAMES")
		),
		"samples": [],
		"timing": {},
		"settled": false,
	}
	var samples: Array = phase["samples"]
	var wall_values: Array = []
	var process_values: Array = []
	var render_cpu_values: Array = []
	var render_gpu_values: Array = []
	var retiring_seen: Array[String] = []
	var phase_begin_usec := Time.get_ticks_usec()
	var previous_usec := phase_begin_usec
	var frame_count := 0
	var settled_frame := -1
	var final_stats: Dictionary = {}
	var final_residency: Dictionary = {}
	var last_observed_selected: Array[String] = []
	var observed_selected_stable_frames := 0
	while (
		frame_count < MAX_PHASE_FRAMES
		and int(_tileset.call("get_streaming_state")) != 4
	):
		await get_tree().process_frame
		frame_count += 1
		var now_usec := Time.get_ticks_usec()
		var stats: Dictionary = _tileset.call("get_streaming_stats")
		var residency := _capture_residency_snapshot()
		var sample := _capture_frame_sample(
			phase_id,
			frame_count,
			phase_begin_usec,
			previous_usec,
			now_usec,
			stats,
			residency
		)
		samples.push_back(sample)
		previous_usec = now_usec
		wall_values.push_back(float(sample["wall_frame_msec"]))
		process_values.push_back(float(sample["process_cpu_msec"]))
		render_cpu_values.push_back(float(sample["render_cpu_msec"]))
		render_gpu_values.push_back(float(sample["render_gpu_msec"]))
		retiring_seen = _set_union(
			retiring_seen,
			_basenames(Array(stats.get("retiring_g", [])))
		)
		var observed_selected := _basenames(
			Array(stats.get("selected_g", []))
		)
		if observed_selected == last_observed_selected:
			observed_selected_stable_frames += 1
		else:
			last_observed_selected = observed_selected
			observed_selected_stable_frames = 1
		var state_settled := (
			_trace_observation_settled(stats, observed_selected)
			if observation_only
			else _trace_keyframe_settled(stats, expected, expected_io)
		)
		if (
			frame_count >= SETTLE_MIN_FRAMES
			and state_settled
			and (
				not observation_only
				or observed_selected_stable_frames
					>= OBSERVATION_STABLE_FRAMES
			)
		):
			settled_frame = frame_count
			final_stats = stats
			final_residency = residency
			break
	if final_stats.is_empty():
		final_stats = _tileset.call("get_streaming_stats")
		final_residency = _capture_residency_snapshot()
	if settled_frame < 0:
		failures.push_back(
			"responsive trace phase %s did not settle: %s"
			% [phase_id, JSON.stringify(_compact_stats(final_stats))]
		)
	else:
		phase["settled"] = true
		phase["settled_frame"] = settled_frame
		if effective_assert_retiring and retiring_seen != expected_retiring:
			failures.push_back(
				"responsive trace %s retiring set mismatch: %s"
				% [phase_id, JSON.stringify(retiring_seen)]
			)
	phase["frames"] = frame_count
	phase["retiring_observed_g"] = retiring_seen
	phase["observed_selected_stable_frames"] = (
		observed_selected_stable_frames
	)
	phase["timing"] = _timing_summary(
		wall_values,
		process_values,
		render_cpu_values,
		render_gpu_values
	)
	phase["final"] = _phase_final_summary(final_stats, final_residency)
	return phase


func _trace_observation_settled(
	stats: Dictionary,
	selected: Array[String]
) -> bool:
	if selected.is_empty():
		return false
	for key: String in ["eligible_g", "decoded_g", "ready_g", "resident_g"]:
		if _basenames(Array(stats.get(key, []))) != selected:
			return false
	if (
		not Array(stats.get("requested_g", [])).is_empty()
		or not Array(stats.get("prefetch_g", [])).is_empty()
	):
		return false
	var io_started := int(stats.get("content_io_started_count", -1))
	if (
		io_started < 0
		or int(stats.get("successful_content_io_count", -1)) != io_started
		or int(stats.get("converter_invocation_count", -1)) != io_started
		or int(stats.get("converter_success_count", -1)) != io_started
		or int(stats.get("duplicate_content_request_count", -1)) != 0
	):
		return false
	for key: String in [
		"staging_bytes",
		"transition_bytes",
		"pending_retirement_bytes",
		"staging_high_water_lease_count",
		"staging_high_water_lease_segment_count",
		"transition_selected_set_lease_count",
		"transition_selected_set_generation",
	]:
		if int(stats.get(key, -1)) != 0:
			return false
	return _current_events_ready(
		Array(stats.get("content_events", [])),
		selected
	)


func _run_orbit_phase(
	phase_id: String,
	start_position: Vector3,
	translation_enabled: bool
) -> Dictionary:
	var phase := {
		"id": phase_id,
		"kind": "orbit_translation" if translation_enabled else "orbit",
		"frames": ORBIT_FRAMES,
		"warmup_frames": ORBIT_WARMUP_FRAMES,
		"translation_enabled": translation_enabled,
		"samples": [],
		"timing": {},
	}
	var samples: Array = phase["samples"]
	var wall_values: Array = []
	var process_values: Array = []
	var render_cpu_values: Array = []
	var render_gpu_values: Array = []
	var horizontal := Vector2(
		start_position.x - CAMERA_TARGET.x,
		start_position.z - CAMERA_TARGET.z
	)
	var radius := horizontal.length()
	var base_height := start_position.y - CAMERA_TARGET.y
	var phase_begin_usec := Time.get_ticks_usec()
	var previous_usec := phase_begin_usec
	for frame in range(ORBIT_FRAMES):
		var motion_index := maxi(frame - ORBIT_WARMUP_FRAMES, 0)
		var motion_count := maxi(ORBIT_FRAMES - ORBIT_WARMUP_FRAMES - 1, 1)
		var orbit_phase := (
			float(motion_index) / float(motion_count)
			if frame >= ORBIT_WARMUP_FRAMES
			else 0.0
		)
		var yaw := sin(orbit_phase * TAU * 2.0) * ORBIT_YAW_RADIANS
		var vertical := (
			base_height
			+ sin(orbit_phase * TAU * 3.0) * ORBIT_VERTICAL_METERS
		)
		var translation := Vector3.ZERO
		if translation_enabled:
			translation = Vector3(
				sin(orbit_phase * TAU) * ORBIT_TRANSLATION_METERS,
				sin(orbit_phase * TAU * 1.5)
					* ORBIT_TRANSLATION_METERS
					* 0.25,
				cos(orbit_phase * TAU) * ORBIT_TRANSLATION_METERS
			)
		_camera.global_position = CAMERA_TARGET + Vector3(
			sin(yaw) * radius,
			vertical,
			cos(yaw) * radius
		) + translation
		_camera.look_at(CAMERA_TARGET, Vector3.UP)
		_camera.force_update_transform()
		await get_tree().process_frame
		var now_usec := Time.get_ticks_usec()
		var stats: Dictionary = _tileset.call("get_streaming_stats")
		var residency := _capture_residency_snapshot()
		var sample := _capture_frame_sample(
			phase_id,
			frame + 1,
			phase_begin_usec,
			previous_usec,
			now_usec,
			stats,
			residency
		)
		samples.push_back(sample)
		previous_usec = now_usec
		wall_values.push_back(float(sample["wall_frame_msec"]))
		process_values.push_back(float(sample["process_cpu_msec"]))
		render_cpu_values.push_back(float(sample["render_cpu_msec"]))
		render_gpu_values.push_back(float(sample["render_gpu_msec"]))
	phase["timing"] = _timing_summary(
		wall_values,
		process_values,
		render_cpu_values,
		render_gpu_values
	)
	var final_stats: Dictionary = _tileset.call("get_streaming_stats")
	phase["final"] = _phase_final_summary(
		final_stats,
		_capture_residency_snapshot()
	)
	return phase


func _capture_frame_sample(
	phase_id: String,
	frame: int,
	phase_begin_usec: int,
	previous_usec: int,
	now_usec: int,
	stats: Dictionary,
	residency: Dictionary
) -> Dictionary:
	var render_cpu_msec := -1.0
	var render_gpu_msec := -1.0
	if _viewport != null:
		var viewport_rid := _viewport.get_viewport_rid()
		if viewport_rid.is_valid():
			render_cpu_msec = RenderingServer.viewport_get_measured_render_time_cpu(
				viewport_rid
			)
			render_gpu_msec = RenderingServer.viewport_get_measured_render_time_gpu(
				viewport_rid
			)
	var latest_telemetry := Dictionary(
		residency.get("latest_telemetry", {})
	)
	var resolved_profile := Dictionary(
		stats.get("gaussian_streaming_profile", {})
	)
	var resolved_quality := Dictionary(resolved_profile.get("quality", {}))
	var resolved_v2_policy := Dictionary(
		resolved_profile.get("v2_policy", {})
	)
	var quality_state: Variant = latest_telemetry.get("quality_state", null)
	if quality_state == null:
		quality_state = stats.get("quality_state", null)
	var effective_sse: Variant = latest_telemetry.get(
		"effective_maximum_screen_space_error",
		null
	)
	if effective_sse == null:
		effective_sse = stats.get(
			"effective_maximum_screen_space_error",
			null
		)
	var effective_render_scale: Variant = latest_telemetry.get(
		"effective_render_scale",
		null
	)
	if effective_render_scale == null:
		effective_render_scale = stats.get(
			"effective_render_scale",
			null
		)
	var renderer := _compact_residency(residency)
	var view_generation := -1
	if _view != null and _view.has_method("get_generation"):
		view_generation = int(_view.call("get_generation"))
	var committed_views: Array = renderer.get("committed_views", [])
	var presented_like_view := (
		Dictionary(committed_views[0])
		if committed_views.size() == 1
		else {}
	)
	var render_frontier_g: Variant = _telemetry_uri_basenames(
		latest_telemetry,
		"render_frontier_uris"
	)
	var displayed_pages_g: Variant = _telemetry_uri_basenames(
		latest_telemetry,
		"displayed_page_uris"
	)
	var presented_camera_age_frames: Variant = _telemetry_int_or_null(
		latest_telemetry,
		"presented_camera_age_frames"
	)
	return {
		"phase": phase_id,
		"frame": frame,
		"elapsed_msec": float(now_usec - phase_begin_usec) / 1000.0,
		"wall_frame_msec": float(now_usec - previous_usec) / 1000.0,
		"process_cpu_msec": float(
			Performance.get_monitor(Performance.TIME_PROCESS)
		) * 1000.0,
		"render_cpu_msec": render_cpu_msec,
		"render_gpu_msec": render_gpu_msec,
		"camera": {
			"requested_position": _vec3_array(_camera.global_position),
			"target": _vec3_array(CAMERA_TARGET),
			"view_generation": view_generation,
		},
		"selected_g": _basenames(Array(stats.get("selected_g", []))),
		"prefetch_g": _basenames(Array(stats.get("prefetch_g", []))),
		"eligible_g": _basenames(Array(stats.get("eligible_g", []))),
		"requested_g": _basenames(Array(stats.get("requested_g", []))),
		"decoded_g": _basenames(Array(stats.get("decoded_g", []))),
		"ready_g": _basenames(Array(stats.get("ready_g", []))),
		"resident_g": _basenames(Array(stats.get("resident_g", []))),
		"retiring_g": _basenames(Array(stats.get("retiring_g", []))),
		"render_frontier_g": render_frontier_g,
		"displayed_pages_g": displayed_pages_g,
		"displayed_like": {
			"source": "renderer_residency.committed_views/page_table",
			"view": presented_like_view,
			"page_ids": Array(renderer.get("committed_page_ids", [])),
		},
		"io_decode": _io_decode_summary(stats),
		"upload": _upload_summary(residency),
		"capacity": _capacity_summary(stats, residency),
		"renderer": renderer,
		"latest_renderer_telemetry": _compact_latest_telemetry(
			latest_telemetry
		),
		"presented_camera_age": null,
		"presented_camera_age_frames": presented_camera_age_frames,
		"visual_age_frames": null,
		"quality_state": quality_state,
		"interactive_sse": resolved_quality.get(
			"interactive_maximum_screen_space_error",
			null
		),
		"settled_sse": resolved_quality.get(
			"maximum_screen_space_error",
			null
		),
		"effective_maximum_screen_space_error": effective_sse,
		"internal_render_scale": resolved_v2_policy.get(
			"internal_render_scale",
			null
		),
		"effective_render_scale": effective_render_scale,
		"base_ready_g": null,
		"enhancement_ready_g": null,
	}


func _compact_stats(stats: Dictionary) -> Dictionary:
	return {
		"state": int(stats.get("state", -1)),
		"root_ready": bool(stats.get("root_metadata_ready", false)),
		"approved_content": _basenames(
			Array(stats.get("approved_content", []))
		),
		"selected_g": _basenames(Array(stats.get("selected_g", []))),
		"prefetch_g": _basenames(Array(stats.get("prefetch_g", []))),
		"eligible_g": _basenames(Array(stats.get("eligible_g", []))),
		"requested_g": _basenames(Array(stats.get("requested_g", []))),
		"decoded_g": _basenames(Array(stats.get("decoded_g", []))),
		"ready_g": _basenames(Array(stats.get("ready_g", []))),
		"resident_g": _basenames(Array(stats.get("resident_g", []))),
		"retiring_g": _basenames(Array(stats.get("retiring_g", []))),
		"content_io_started_count": int(
			stats.get("content_io_started_count", -1)
		),
		"successful_content_io_count": int(
			stats.get("successful_content_io_count", -1)
		),
		"converter_invocation_count": int(
			stats.get("converter_invocation_count", -1)
		),
		"converter_success_count": int(
			stats.get("converter_success_count", -1)
		),
		"selection_generation": int(stats.get("selection_generation", -1)),
		"content_event_count": Array(stats.get("content_events", [])).size(),
		"gaussian_streaming_profile": Dictionary(
			stats.get("gaussian_streaming_profile", {})
		).duplicate(true),
		"capacity": {
			"loading_tiles": int(stats.get("loading_tiles", -1)),
			"resident_tiles": int(stats.get("resident_tiles", -1)),
			"request_concurrency_current": int(
				stats.get("request_concurrency_current", -1)
			),
			"request_concurrency_peak": int(
				stats.get("request_concurrency_peak", -1)
			),
			"budget_denials": int(stats.get("budget_denials", -1)),
			"cpu_bytes": int(stats.get("cpu_bytes", -1)),
			"gpu_bytes": int(stats.get("gpu_bytes", -1)),
			"staging_bytes": int(stats.get("staging_bytes", -1)),
			"transition_bytes": int(stats.get("transition_bytes", -1)),
			"pending_retirement_bytes": int(
				stats.get("pending_retirement_bytes", -1)
			),
		},
	}


func _io_decode_summary(stats: Dictionary) -> Dictionary:
	return {
		"content_io_started_count": int(
			stats.get("content_io_started_count", -1)
		),
		"successful_content_io_count": int(
			stats.get("successful_content_io_count", -1)
		),
		"converter_invocation_count": int(
			stats.get("converter_invocation_count", -1)
		),
		"converter_success_count": int(
			stats.get("converter_success_count", -1)
		),
		"content_request_count": int(stats.get("content_request_count", -1)),
		"duplicate_content_request_count": int(
			stats.get("duplicate_content_request_count", -1)
		),
		"rejected_before_io_count": int(
			stats.get("rejected_before_io_count", -1)
		),
	}


func _upload_summary(residency: Dictionary) -> Dictionary:
	var native := Dictionary(residency.get("native_snapshot", {}))
	return {
		"physical_attribute_upload_bytes": int(
			native.get("physical_attribute_upload_bytes", -1)
		),
		"physical_attribute_upload_count": int(
			native.get("physical_attribute_upload_count", -1)
		),
		"upload_frames_submitted": int(
			native.get("upload_frames_submitted", -1)
		),
		"upload_last_frame_submitted_bytes": int(
			native.get("upload_last_frame_submitted_bytes", -1)
		),
		"upload_peak_frame_submitted_bytes": int(
			native.get("upload_peak_frame_submitted_bytes", -1)
		),
		"configured_upload_bytes_per_frame": int(
			native.get("configured_upload_bytes_per_frame", -1)
		),
		"pending_upload_slice_count": int(
			native.get("pending_upload_slice_count", -1)
		),
		"attribute_upload_bytes_are_renderer_telemetry": true,
	}


func _capacity_summary(stats: Dictionary, residency: Dictionary) -> Dictionary:
	var native := Dictionary(residency.get("native_snapshot", {}))
	var committed := Array(residency.get("committed_views", []))
	var committed_view := (
		Dictionary(committed[0])
		if committed.size() == 1
		else {}
	)
	return {
		"loading_tiles": int(stats.get("loading_tiles", -1)),
		"resident_tiles": int(stats.get("resident_tiles", -1)),
		"request_concurrency_current": int(
			stats.get("request_concurrency_current", -1)
		),
		"request_concurrency_peak": int(
			stats.get("request_concurrency_peak", -1)
		),
		"configured_simultaneous_tile_loads": int(
			stats.get("configured_simultaneous_tile_loads", -1)
		),
		"budget_denials": int(stats.get("budget_denials", -1)),
		"request_budget_denials": int(
			stats.get("request_budget_denials", -1)
		),
		"decode_budget_denials": int(
			stats.get("decode_budget_denials", -1)
		),
		"transition_budget_rejection_count": int(
			native.get("transition_budget_rejection_count", -1)
		),
		"device_budget_rejection_count": int(
			native.get("budget_rejection_count", -1)
		),
		"cpu_bytes": int(stats.get("cpu_bytes", -1)),
		"gpu_bytes": int(stats.get("gpu_bytes", -1)),
		"staging_bytes": int(stats.get("staging_bytes", -1)),
		"transition_bytes": int(stats.get("transition_bytes", -1)),
		"pending_retirement_bytes": int(
			stats.get("pending_retirement_bytes", -1)
		),
		"workspace_budget_bytes": int(
			residency.get("workspace_budget_bytes", -1)
		),
		"accounted_workspace_bytes": int(
			committed_view.get("accounted_workspace_bytes", -1)
		),
		"physical_resident_bytes": int(
			native.get("physical_resident_bytes", -1)
		),
		"physical_retiring_bytes": int(
			native.get("physical_retiring_bytes", -1)
		),
		"total_free_bytes": int(native.get("total_free_bytes", -1)),
		"largest_free_block_bytes": int(
			native.get("largest_free_block_bytes", -1)
		),
		"free_block_count": int(native.get("free_block_count", -1)),
		"capacity_decision_reason_codes": null,
	}


func _compact_residency(residency: Dictionary) -> Dictionary:
	var committed_views: Array = []
	for value in Array(residency.get("committed_views", [])):
		var view := Dictionary(value)
		committed_views.push_back({
			"view_identity": String(view.get("view_identity", "")),
			"view_generation": int(view.get("view_generation", -1)),
			"selection_generation": int(
				view.get("selection_generation", -1)
			),
			"committed": bool(view.get("committed", false)),
			"has_complete_submission": bool(
				view.get("has_complete_submission", false)
			),
			"page_ids": Array(view.get("page_ids", [])).duplicate(true),
			"content_identities": Array(
				view.get("content_identities", [])
			).duplicate(true),
			"logical_point_count": int(
				view.get("logical_point_count", -1)
			),
			"render_batch_count": int(view.get("render_batch_count", -1)),
			"publication_serial_lag": int(
				view.get("publication_serial_lag", -1)
			),
			"pending_readback_count": int(
				view.get("pending_readback_count", -1)
			),
			"speculative_publication_count": int(
				view.get("speculative_publication_count", -1)
			),
			"speculative_rejection_count": int(
				view.get("speculative_rejection_count", -1)
			),
			"render_target_count": int(view.get("render_target_count", -1)),
			"last_published_group_serial": int(
				view.get("last_published_group_serial", -1)
			),
			"last_complete_frontier_payload_epoch": int(
				view.get("last_complete_frontier_payload_epoch", -1)
			),
			"last_complete_selection_generation": int(
				view.get("last_complete_selection_generation", -1)
			),
		})
	var native := Dictionary(residency.get("native_snapshot", {}))
	var raw_pages := Array(
		native.get("page_table", residency.get("page_table", []))
	)
	var page_table: Array = []
	for value in raw_pages:
		var page := Dictionary(value)
		page_table.push_back({
			"page_id": int(page.get("page_id", page.get("allocation_id", -1))),
			"state": String(page.get("state", "")),
			"generation": int(page.get("generation", -1)),
			"content_identity": String(
				page.get("content_identity", "")
			),
			"buffer_valid": bool(page.get("buffer_valid", false)),
			"point_count": int(page.get("point_count", -1)),
			"resident_bytes": int(page.get("resident_bytes", -1)),
			"physical_bytes": int(page.get("physical_bytes", -1)),
			"attribute_upload_count": int(
				page.get("attribute_upload_count", -1)
			),
		})
	var committed_page_ids: Array = []
	if committed_views.size() == 1:
		committed_page_ids = Array(
			Dictionary(committed_views[0]).get("page_ids", [])
		).duplicate(true)
	return {
		"schema": String(residency.get("schema", "")),
		"page_count": int(residency.get("page_count", -1)),
		"ready_page_count": int(residency.get("ready_page_count", -1)),
		"uploading_page_count": int(
			residency.get("uploading_page_count", -1)
		),
		"retiring_page_count": int(
			residency.get("retiring_page_count", -1)
		),
		"candidate_view_count": int(
			residency.get("candidate_view_count", -1)
		),
		"candidate_views": Array(
			residency.get("candidate_views", [])
		).duplicate(true),
		"view_count": int(residency.get("view_count", -1)),
		"committed_views": committed_views,
		"committed_page_ids": committed_page_ids,
		"page_table": page_table,
		"native_page_count": int(native.get("page_count", -1)),
		"pending_completion_proofs": int(
			native.get("pending_completion_proofs", -1)
		),
		"pending_readiness": int(native.get("pending_readiness", -1)),
		"pending_upload_slice_count": int(
			native.get("pending_upload_slice_count", -1)
		),
		"terminal_zero": bool(native.get("terminal_zero", false)),
		"frontier_render_token": Dictionary(
			residency.get("frontier_render_token", {})
		).duplicate(true),
	}


func _compact_latest_telemetry(telemetry: Dictionary) -> Dictionary:
	var selected_g: Variant = _telemetry_uri_basenames(
		telemetry,
		"selected_uris"
	)
	var render_frontier_g: Variant = _telemetry_uri_basenames(
		telemetry,
		"render_frontier_uris"
	)
	var displayed_pages_g: Variant = _telemetry_uri_basenames(
		telemetry,
		"displayed_page_uris"
	)
	return {
		"schema": String(telemetry.get("schema", "")),
		"accepted": bool(telemetry.get("accepted", false)),
		"error_id": String(telemetry.get("error_id", "")),
		"flags": int(telemetry.get("flags", 0)),
		"profile_identity": telemetry.get("profile_identity", null),
		"frontier_snapshot_serial": telemetry.get(
			"frontier_snapshot_serial",
			null
		),
		"tileset_generation": telemetry.get("tileset_generation", null),
		"selection_generation": telemetry.get(
			"selection_generation",
			null
		),
		"payload_selection_generation_min": telemetry.get(
			"payload_selection_generation_min",
			null
		),
		"payload_selection_generation_max": telemetry.get(
			"payload_selection_generation_max",
			null
		),
		"frontier_payload_epoch": telemetry.get(
			"frontier_payload_epoch",
			null
		),
		"displayed_frontier_payload_epoch": telemetry.get(
			"displayed_frontier_payload_epoch",
			null
		),
		"displayed_selection_generation": telemetry.get(
			"displayed_selection_generation",
			null
		),
		"camera_generation": telemetry.get("camera_generation", null),
		"presented_camera_generation": telemetry.get(
			"presented_camera_generation",
			null
		),
		"publication_serial": telemetry.get("publication_serial", null),
		"selected_uris": selected_g,
		"render_frontier_uris": render_frontier_g,
		"displayed_page_uris": displayed_pages_g,
		"selected_g": selected_g,
		"render_frontier_g": render_frontier_g,
		"displayed_pages_g": displayed_pages_g,
		"requested_pairs": int(telemetry.get("requested_pairs", -1)),
		"admitted_pairs": int(telemetry.get("admitted_pairs", -1)),
		"emitted_pairs": int(telemetry.get("emitted_pairs", -1)),
		"rejected_pairs": int(telemetry.get("rejected_pairs", -1)),
		"batch_count": int(telemetry.get("batch_count", -1)),
		"view_generation": int(telemetry.get("view_generation", -1)),
		"view_identity": String(telemetry.get("view_identity", "")),
		"quality_state": telemetry.get("quality_state", null),
		"effective_maximum_screen_space_error": telemetry.get(
			"effective_maximum_screen_space_error",
			null
		),
		"effective_render_scale": telemetry.get(
			"effective_render_scale",
			null
		),
		"settle_elapsed_seconds": telemetry.get(
			"settle_elapsed_seconds",
			null
		),
		"presented_camera_age_frames": _telemetry_int_or_null(
			telemetry,
			"presented_camera_age_frames"
		),
		"base_ready_pages": telemetry.get("base_ready_pages", null),
		"enhancement_ready_pages": telemetry.get(
			"enhancement_ready_pages",
			null
		),
		"base_resident_bytes": telemetry.get(
			"base_resident_bytes",
			null
		),
		"enhancement_resident_bytes": telemetry.get(
			"enhancement_resident_bytes",
			null
		),
		"upload_bytes_this_frame": telemetry.get(
			"upload_bytes_this_frame",
			null
		),
		"oldest_ready_base_age_frames": telemetry.get(
			"oldest_ready_base_age_frames",
			null
		),
		"oldest_queue_age_frames_by_tier": (
			_telemetry_dictionary_or_null(
				telemetry,
				"oldest_queue_age_frames_by_tier"
			)
		),
		"queued_upload_count_by_priority": (
			_telemetry_dictionary_or_null(
				telemetry,
				"queued_upload_count_by_priority"
			)
		),
		"queued_upload_bytes_by_priority": (
			_telemetry_dictionary_or_null(
				telemetry,
				"queued_upload_bytes_by_priority"
			)
		),
		"submitted_slice_count_by_priority": (
			_telemetry_dictionary_or_null(
				telemetry,
				"submitted_slice_count_by_priority"
			)
		),
		"starved_frame_count_by_priority": (
			_telemetry_dictionary_or_null(
				telemetry,
				"starved_frame_count_by_priority"
			)
		),
		"upload_priority_update_count": telemetry.get(
			"upload_priority_update_count",
			null
		),
		"stale_upload_priority_update_count": telemetry.get(
			"stale_upload_priority_update_count",
			null
		),
		"conflicting_upload_priority_update_count": telemetry.get(
			"conflicting_upload_priority_update_count",
			null
		),
		"maximum_pairs_per_tile": telemetry.get(
			"maximum_pairs_per_tile",
			null
		),
		"compositor_denial_reason": telemetry.get(
			"compositor_denial_reason",
			null
		),
		"unavailable_reasons": _telemetry_dictionary_or_null(
			telemetry,
			"unavailable_reasons"
		),
		"pending_completion_count": telemetry.get(
			"pending_completion_count",
			null
		),
		"retained_previous_submission": bool(
			telemetry.get("retained_previous_submission", false)
		),
	}


func _telemetry_uri_basenames(
	telemetry: Dictionary,
	field_name: String
) -> Variant:
	if not telemetry.has(field_name):
		return null
	var value: Variant = telemetry.get(field_name, null)
	if not value is Array:
		return null
	var uris: Array = value
	for uri_value: Variant in uris:
		if not uri_value is String:
			return null
	return _basenames(uris)


func _telemetry_dictionary_or_null(
	telemetry: Dictionary,
	field_name: String
) -> Variant:
	if not telemetry.has(field_name):
		return null
	var value: Variant = telemetry.get(field_name, null)
	if not value is Dictionary:
		return null
	var dictionary: Dictionary = value
	return dictionary.duplicate(true)


func _telemetry_int_or_null(
	telemetry: Dictionary,
	field_name: String
) -> Variant:
	if not telemetry.has(field_name):
		return null
	var value: Variant = telemetry.get(field_name, null)
	if typeof(value) != TYPE_INT:
		return null
	return int(value)


func _phase_final_summary(
	stats: Dictionary,
	residency: Dictionary
) -> Dictionary:
	var latest_telemetry := Dictionary(
		residency.get("latest_telemetry", {})
	)
	var render_frontier_g: Variant = _telemetry_uri_basenames(
		latest_telemetry,
		"render_frontier_uris"
	)
	var displayed_pages_g: Variant = _telemetry_uri_basenames(
		latest_telemetry,
		"displayed_page_uris"
	)
	var presented_camera_age_frames: Variant = _telemetry_int_or_null(
		latest_telemetry,
		"presented_camera_age_frames"
	)
	return {
		"render_frontier_g": render_frontier_g,
		"displayed_pages_g": displayed_pages_g,
		"presented_camera_age_frames": presented_camera_age_frames,
		"latest_renderer_telemetry": _compact_latest_telemetry(
			latest_telemetry
		),
		"displayed_like": _compact_residency(residency),
		"selected_g": _basenames(Array(stats.get("selected_g", []))),
		"prefetch_g": _basenames(Array(stats.get("prefetch_g", []))),
		"eligible_g": _basenames(Array(stats.get("eligible_g", []))),
		"requested_g": _basenames(Array(stats.get("requested_g", []))),
		"decoded_g": _basenames(Array(stats.get("decoded_g", []))),
		"ready_g": _basenames(Array(stats.get("ready_g", []))),
		"resident_g": _basenames(Array(stats.get("resident_g", []))),
		"retiring_g": _basenames(Array(stats.get("retiring_g", []))),
		"io_decode": _io_decode_summary(stats),
		"upload": _upload_summary(residency),
		"capacity": _capacity_summary(stats, residency),
		"renderer": _compact_residency(residency),
		"stats": _compact_stats(stats),
	}


func _timing_summary(
	wall_values: Array,
	process_values: Array,
	render_cpu_values: Array,
	render_gpu_values: Array
) -> Dictionary:
	return {
		"wall_frame": _percentiles(wall_values),
		"process_cpu": _percentiles(process_values),
		"render_cpu": _percentiles(render_cpu_values),
		"render_gpu": _percentiles(render_gpu_values),
	}


func _percentiles(values: Array) -> Dictionary:
	if values.is_empty():
		return {
			"samples": 0,
			"p50_msec": -1.0,
			"p95_msec": -1.0,
			"p99_msec": -1.0,
			"max_msec": -1.0,
		}
	var sorted: Array = values.duplicate()
	sorted.sort()
	return {
		"samples": sorted.size(),
		"p50_msec": _percentile_pick(sorted, 0.50),
		"p95_msec": _percentile_pick(sorted, 0.95),
		"p99_msec": _percentile_pick(sorted, 0.99),
		"max_msec": snappedf(float(sorted[sorted.size() - 1]), 0.001),
	}


func _percentile_pick(sorted: Array, fraction: float) -> float:
	var index := int(floor(fraction * float(sorted.size() - 1)))
	index = clampi(index, 0, sorted.size() - 1)
	return snappedf(float(sorted[index]), 0.001)


func _set_camera_position(position: Vector3) -> void:
	_camera.global_position = position
	_camera.look_at(CAMERA_TARGET, Vector3.UP)
	_camera.force_update_transform()


func _vec3_array(value: Vector3) -> Array:
	return [value.x, value.y, value.z]


func _unload_and_finish_report(
	report: Dictionary,
	failures: Array[String]
) -> void:
	var accepted := false
	var unload_frames := 0
	var drained: Dictionary = {}
	var drained_residency: Dictionary = {}
	if _tileset != null:
		accepted = bool(_tileset.call("unload"))
		while unload_frames < MAX_UNLOAD_FRAMES:
			await get_tree().process_frame
			unload_frames += 1
			drained = _tileset.call("get_streaming_stats")
			drained_residency = _capture_residency_snapshot()
			var native := Dictionary(
				drained_residency.get("native_snapshot", {})
			)
			if (
				int(_tileset.call("get_streaming_state")) == 0
				and int(drained_residency.get("page_count", 0)) == 0
				and int(native.get("page_count", 0)) == 0
				and int(native.get("pending_completion_proofs", 0)) == 0
			):
				break
		if drained.is_empty():
			drained = _tileset.call("get_streaming_stats")
		report["unload"] = {
			"accepted": accepted,
			"frames": unload_frames,
			"state": int(_tileset.call("get_streaming_state")),
			"stats": _compact_stats(drained),
			"residency": _compact_residency(drained_residency),
		}
		if not accepted or int(_tileset.call("get_streaming_state")) != 0:
			failures.push_back("responsive trace unload did not reach UNLOADED")
	else:
		report["unload"] = {
			"accepted": false,
			"frames": 0,
			"state": -1,
		}
	await _finish(report, failures)
