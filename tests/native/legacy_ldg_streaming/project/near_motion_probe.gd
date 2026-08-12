extends "res://trace_probe.gd"

const MEASURED_FRAMES := 360
const STATIONARY_WARMUP_FRAMES := 90
const MAX_NEAR_READY_FRAMES := 3600
const ORBIT_YAW_RADIANS := 0.18
const ORBIT_VERTICAL_METERS := 90.0
# Continuous publication makes every measured compositor frame perform real
# Gaussian GPU work. These limits separate that stable 30+ FPS path from the
# rejected 24-27 FPS / 44-61 ms p95 baselines without rewarding light frames
# that merely reuse an old screen-space image.
const REQUIRED_AVERAGE_FPS := 30.0
const REQUIRED_WALL_P95_MSEC := 36.0
const REQUIRED_WALL_P99_MSEC := 42.0
const REQUIRED_WALL_MAX_MSEC := 50.0
# One complete target plus two independently owned in-flight targets bounds
# publication lag at two submissions. The first measured pose is the warmup
# pose, so the cadence gate is derived from the measured frame count and
# topology instead of an unrelated fixed publication total.
const MAX_IN_FLIGHT_PUBLICATIONS := 2
const REQUIRED_PUBLICATIONS := (
	MEASURED_FRAMES - MAX_IN_FLIGHT_PUBLICATIONS
)
const V3_CANDIDATE_COMPOSITOR_CALLS := 3
const V3_REQUIRED_PUBLICATIONS := (
	int(MEASURED_FRAMES / V3_CANDIDATE_COMPOSITOR_CALLS) - 3
)
# A complete v3 candidate takes at most three compositor calls. Its asynchronous
# admission readback may retain that image for one further build window, so a
# moving camera remains bounded to two windows instead of freezing indefinitely.
const V3_MAX_PRESENTED_CAMERA_GENERATION_LAG := (
	V3_CANDIDATE_COMPOSITOR_CALLS * 2
)
const V3_REQUIRED_WALL_MAX_MSEC := 55.0
const MANUAL_V3_INTERACTIVE_MAXIMUM_SCREEN_SPACE_ERROR := 1024.0
const MANUAL_V3_QUALITY_SETTLE_DELAY_SECONDS := 0.25
const MANUAL_V3_RENDER_SCALE := 1.0
const MANUAL_V3_MAXIMUM_SIMULTANEOUS_TILE_LOADS := 16
const CLOSE_INSPECTION_POSITION := Vector3(
	-28.3318099975586,
	224.4490203857422,
	268.390664215088
)


func _ready() -> void:
	call_deferred("_run_near_motion")


func _run_near_motion() -> void:
	var failures: Array[String] = []
	var enforce := (
		OS.get_environment("GDSPATIAL_NEAR_MOTION_ENFORCE") != "0"
	)
	var profile_mode := OS.get_environment(
		"GDSPATIAL_TEST_GAUSSIAN_STREAMING_PROFILE_MODE"
	)
	if profile_mode.is_empty():
		profile_mode = "manual"
	var report := {
		"schema": "gdspatial-legacy-ldg-near-motion-v1",
		"source_uri": SOURCE_URI,
		"runtime_process_id": OS.get_process_id(),
		"runtime_run_id": OS.get_environment(
			"GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID"
		),
		"rendering_driver": RenderingServer.get_current_rendering_driver_name(),
		"rendering_method": RenderingServer.get_current_rendering_method(),
		"enforced": enforce,
		"gaussian_streaming_profile_mode": profile_mode,
		"camera_profile": "near",
		"viewport_size": Vector2i.ZERO,
		"root": {},
		"near_ready": {},
		"motion": {},
		"unload": {},
		"failures": failures,
		"passed": false,
	}
	DisplayServer.window_set_vsync_mode(DisplayServer.VSYNC_DISABLED)
	Engine.max_fps = 0
	if not _create_scene(failures):
		await _finish(report, failures)
		return
	var viewport := get_viewport()
	if viewport != null:
		report["viewport_size"] = Vector2i(
			viewport.get_visible_rect().size
		)
	if viewport != null:
		var viewport_rid := viewport.get_viewport_rid()
		if viewport_rid.is_valid():
			RenderingServer.viewport_set_measure_render_time(
				viewport_rid,
				true
			)

	_tileset = ClassDB.instantiate("GDSpatialTileset3D")
	_tileset.name = "LegacyLdgNearMotionTileset"
	add_child(_tileset)
	_tileset.set("source_uri", SOURCE_URI)
	_tileset.set("georeference_path", NodePath("../Georeference"))
	var profile: Resource = ClassDB.instantiate(
		"GDSpatialGaussianStreamingProfile"
	)
	if profile == null:
		failures.push_back("Gaussian streaming profile class is unavailable")
		await _finish(report, failures)
		return
	profile.set("resource_mode", 1)
	profile.set("maximum_screen_space_error", 16.0)
	profile.set("maximum_simultaneous_tile_loads", 8)
	var view_local_frustum := profile_mode in ["manual_v2", "manual_v3"]
	var require_strict_selection_subset := profile_mode == "manual_v2"
	if view_local_frustum:
		profile.set("enable_frustum_culling", true)
		if profile_mode == "manual_v2":
			profile.set(
				"publication_policy",
				ClassDB.class_get_integer_constant(
					"GDSpatialGaussianStreamingProfile",
					"PARENT_COVERED_GROUPS"
				)
			)
			profile.set("forbid_holes", false)
		else:
			if not ClassDB.class_has_integer_constant(
				"GDSpatialGaussianStreamingProfile",
				"PAGE_READY_FRONTIER"
			):
				failures.push_back(
					"manual_v3 profile is missing the PAGE_READY_FRONTIER "
					+ "ClassDB constant"
				)
				await _finish(report, failures)
				return
			# Keep this opt-in profile aligned with gauss-test's acceptance profile.
			profile.set(
				"maximum_simultaneous_tile_loads",
				MANUAL_V3_MAXIMUM_SIMULTANEOUS_TILE_LOADS
			)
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
			profile.set(
				"transition_reserve_limit_bytes",
				3_221_225_472
			)
			profile.set("quarantine_bytes", 536_870_912)
			profile.set("maximum_page_bytes", 268_435_456)
			profile.set("maximum_active_views", 2)
			profile.set("decoded_cpu_bytes", 3_221_225_472)
			profile.set("cesium_maximum_cached_bytes", 1_073_741_824)
	_tileset.set("gaussian_streaming_profile", profile)
	if not bool(_tileset.call("request_load")):
		failures.push_back(
			"near-motion request_load rejected: %s"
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
	report["root"] = {
		"frames": root_frames,
		"ready": bool(_tileset.call("is_root_ready")),
		"content_io_started_count": int(
			root_stats.get("content_io_started_count", -1)
		),
		"converter_invocation_count": int(
			root_stats.get("converter_invocation_count", -1)
		),
	}
	if not bool(_tileset.call("is_root_ready")):
		failures.push_back("near-motion root did not become ready")
	if (
		int(root_stats.get("content_io_started_count", -1)) != 0
		or int(root_stats.get("converter_invocation_count", -1)) != 0
	):
		failures.push_back("near-motion root eagerly loaded PLY content")
	if not failures.is_empty():
		await _unload_and_finish(report, failures)
		return

	var camera_profile := OS.get_environment(
		"GDSPATIAL_NEAR_MOTION_CAMERA_PROFILE"
	)
	if camera_profile.is_empty():
		camera_profile = "near"
	report["camera_profile"] = camera_profile
	var near_position: Vector3 = (
		CLOSE_INSPECTION_POSITION
		if camera_profile == "close"
		else TRACE_KEYFRAMES[2]["position"]
	)
	report["camera_position"] = near_position
	_camera.global_position = near_position
	_camera.look_at(CAMERA_TARGET, Vector3.UP)
	_camera.force_update_transform()
	if not _register_view(failures):
		await _unload_and_finish(report, failures)
		return

	var near_frames := 0
	var near_stats: Dictionary = {}
	var near_residency: Dictionary = {}
	var expected_near: Array[String] = []
	if not view_local_frustum:
		expected_near = _basenames(NEAR_URIS)
	while (
		near_frames < MAX_NEAR_READY_FRAMES
		and int(_tileset.call("get_streaming_state")) != 4
	):
		await get_tree().process_frame
		near_frames += 1
		near_stats = _tileset.call("get_streaming_stats")
		near_residency = _residency_snapshot()
		if _near_is_committed_for_mode(
			near_stats,
			near_residency,
			expected_near,
			view_local_frustum,
			require_strict_selection_subset,
			profile_mode == "manual_v3"
		):
			if view_local_frustum:
				expected_near = _basenames(
					Array(near_stats.get("selected_g", []))
				)
			break
	report["near_ready"] = {
		"frames": near_frames,
		"selected_g": _basenames(
			Array(near_stats.get("selected_g", []))
		),
		"ready_g": _basenames(Array(near_stats.get("ready_g", []))),
		"resident_g": _basenames(
			Array(near_stats.get("resident_g", []))
		),
		"io_count": int(
			near_stats.get("content_io_started_count", -1)
		),
		"decode_count": int(
			near_stats.get("converter_invocation_count", -1)
		),
		"selection_universe_count": NEAR_URIS.size(),
		"view_local_frustum": view_local_frustum,
		"residency": _compact_residency(near_residency),
	}
	if not _near_is_committed_for_mode(
		near_stats,
		near_residency,
		expected_near,
		view_local_frustum,
		require_strict_selection_subset,
		profile_mode == "manual_v3"
	):
		failures.push_back(
			"near-motion view-local selected set did not become committed"
			if view_local_frustum
			else "near-motion 22-tile set did not become committed"
		)
		await _unload_and_finish(report, failures)
		return
	if (
		profile_mode == "manual_v2"
		and OS.get_environment(
			"GDSPATIAL_NEAR_MOTION_SELECTION_ONLY"
		) == "1"
	):
		report["motion"] = {
			"skipped": true,
			"reason": "view_local_selection_only",
			"final_selected_g": expected_near,
		}
		await _unload_and_finish(report, failures)
		return

	for _frame in STATIONARY_WARMUP_FRAMES:
		await get_tree().process_frame
	var motion_begin_residency := _residency_snapshot()
	var motion_begin_committed := _one_committed_view(
		motion_begin_residency
	)
	var motion_begin_quality := _one_quality_view(
		motion_begin_residency
	)
	var quality_camera_generation_begin := int(
		motion_begin_quality.get("camera_generation", 0)
	)
	var publication_count_begin := int(
		motion_begin_committed.get(
			"speculative_publication_count",
			0
		)
	)
	var rejection_count_begin := int(
		motion_begin_committed.get(
			"speculative_rejection_count",
			0
		)
	)

	var wall_msec: Array[float] = []
	var process_msec: Array[float] = []
	var render_cpu_msec: Array[float] = []
	var render_gpu_msec: Array[float] = []
	var retained_refreshed_frames := 0
	var retained_reused_frames := 0
	var maximum_candidate_restart_count := 0
	var maximum_candidate_phase_units := 0
	var maximum_publication_serial_lag := 0
	var maximum_pending_readback_count := 0
	var maximum_presented_camera_generation_lag := 0
	var maximum_quality_camera_generation := (
		quality_camera_generation_begin
	)
	var radius := Vector2(
		near_position.x - CAMERA_TARGET.x,
		near_position.z - CAMERA_TARGET.z
	).length()
	var base_height := near_position.y - CAMERA_TARGET.y
	var measured_begin_usec := Time.get_ticks_usec()
	var previous_frame_usec := measured_begin_usec
	for frame in MEASURED_FRAMES:
		var phase := float(frame) / float(MEASURED_FRAMES - 1)
		var yaw := sin(phase * TAU * 2.0) * ORBIT_YAW_RADIANS
		var vertical := (
			base_height
			+ sin(phase * TAU * 3.0) * ORBIT_VERTICAL_METERS
		)
		_camera.global_position = CAMERA_TARGET + Vector3(
			sin(yaw) * radius,
			vertical,
			cos(yaw) * radius
		)
		_camera.look_at(CAMERA_TARGET, Vector3.UP)
		_camera.force_update_transform()
		await get_tree().process_frame
		var now_usec := Time.get_ticks_usec()
		wall_msec.push_back(
			float(now_usec - previous_frame_usec) / 1000.0
		)
		previous_frame_usec = now_usec
		process_msec.push_back(
			float(
				Performance.get_monitor(Performance.TIME_PROCESS)
			) * 1000.0
		)
		if viewport != null:
			var viewport_rid := viewport.get_viewport_rid()
			if viewport_rid.is_valid():
				render_cpu_msec.push_back(
					RenderingServer.viewport_get_measured_render_time_cpu(
						viewport_rid
					)
				)
				render_gpu_msec.push_back(
					RenderingServer.viewport_get_measured_render_time_gpu(
						viewport_rid
					)
				)
		var snapshot := _residency_snapshot()
		var committed_snapshot := _one_committed_view(snapshot)
		var quality_snapshot := _one_quality_view(snapshot)
		maximum_quality_camera_generation = maxi(
			maximum_quality_camera_generation,
			int(quality_snapshot.get("camera_generation", 0))
		)
		var quality_generation := int(
			quality_snapshot.get("camera_generation", 0)
		)
		var presented_generation := int(
			committed_snapshot.get("view_generation", 0)
		)
		if quality_generation > 0 and presented_generation > 0:
			maximum_presented_camera_generation_lag = maxi(
				maximum_presented_camera_generation_lag,
				maxi(0, quality_generation - presented_generation)
			)
		maximum_publication_serial_lag = maxi(
			maximum_publication_serial_lag,
			int(
				committed_snapshot.get(
					"publication_serial_lag",
					0
				)
			)
		)
		maximum_pending_readback_count = maxi(
			maximum_pending_readback_count,
			int(
				committed_snapshot.get(
					"pending_readback_count",
					0
				)
			)
		)
		var telemetry := Dictionary(
			snapshot.get("latest_telemetry", {})
		)
		if bool(telemetry.get("retained_render_refreshed", false)):
			retained_refreshed_frames += 1
		elif bool(telemetry.get("retained_previous_submission", false)):
			retained_reused_frames += 1
		for value in Array(snapshot.get("candidate_views", [])):
			var candidate := Dictionary(value)
			maximum_candidate_restart_count = maxi(
				maximum_candidate_restart_count,
				int(candidate.get("restart_count", 0))
			)
			maximum_candidate_phase_units = maxi(
				maximum_candidate_phase_units,
				int(candidate.get("completed_phase_units", 0))
			)
	var measured_seconds := (
		float(Time.get_ticks_usec() - measured_begin_usec) / 1_000_000.0
	)
	var wall_percentiles := _percentiles(wall_msec)
	var average_fps := (
		float(MEASURED_FRAMES) / measured_seconds
		if measured_seconds > 0.0
		else 0.0
	)
	var final_stats: Dictionary = _tileset.call("get_streaming_stats")
	var final_residency := _residency_snapshot()
	var final_committed := _one_committed_view(final_residency)
	var final_quality := _one_quality_view(final_residency)
	var required_publications := (
		V3_REQUIRED_PUBLICATIONS
		if profile_mode == "manual_v3"
		else REQUIRED_PUBLICATIONS
	)
	var required_wall_max_msec := (
		V3_REQUIRED_WALL_MAX_MSEC
		if profile_mode == "manual_v3"
		else REQUIRED_WALL_MAX_MSEC
	)
	var presented_camera_generation_lag_maximum := (
		V3_MAX_PRESENTED_CAMERA_GENERATION_LAG
		if profile_mode == "manual_v3"
		else MAX_IN_FLIGHT_PUBLICATIONS
	)
	var publication_count := (
		int(
			final_committed.get(
				"speculative_publication_count",
				0
			)
		) - publication_count_begin
	)
	var rejection_count := (
		int(
			final_committed.get(
				"speculative_rejection_count",
				0
			)
		) - rejection_count_begin
	)
	report["motion"] = {
		"frames": MEASURED_FRAMES,
		"duration_seconds": snappedf(measured_seconds, 0.001),
		"average_fps": snappedf(average_fps, 0.001),
		"wall_frame": wall_percentiles,
		"process_cpu": _percentiles(process_msec),
		"render_cpu": _percentiles(render_cpu_msec),
		"render_gpu": _percentiles(render_gpu_msec),
		"retained_render_refreshed_frames":
			retained_refreshed_frames,
		"retained_submission_reused_frames": retained_reused_frames,
		"maximum_candidate_restart_count":
			maximum_candidate_restart_count,
		"maximum_candidate_completed_phase_units":
			maximum_candidate_phase_units,
		"speculative_render_target_enabled": bool(
			final_committed.get(
				"speculative_render_target_enabled",
				false
			)
		),
		"render_target_count": int(
			final_committed.get("render_target_count", 0)
		),
		"maximum_publication_serial_lag":
			maximum_publication_serial_lag,
		"maximum_pending_readback_count":
			maximum_pending_readback_count,
		"final_publication_serial_lag": int(
			final_committed.get("publication_serial_lag", -1)
		),
		"speculative_publication_count": publication_count,
		"speculative_rejection_count": rejection_count,
		"camera_position_final": _camera.global_position,
		"quality_camera_generation_begin":
			quality_camera_generation_begin,
		"quality_camera_generation_maximum":
			maximum_quality_camera_generation,
		"quality_camera_generation_final": int(
			final_quality.get("camera_generation", 0)
		),
		"quality_camera_generation_delta": int(
			final_quality.get("camera_generation", 0)
		) - quality_camera_generation_begin,
		"maximum_presented_camera_generation_lag":
			maximum_presented_camera_generation_lag,
		"final_presented_camera_generation_lag": maxi(
			0,
			int(final_quality.get("camera_generation", 0))
				- int(final_committed.get("view_generation", 0))
		),
		"selection_universe_count": NEAR_URIS.size(),
		"final_selected_g": _basenames(
			Array(final_stats.get("selected_g", []))
		),
		"final_residency": _compact_residency(final_residency),
		"thresholds": {
			"average_fps_minimum": REQUIRED_AVERAGE_FPS,
			"wall_p95_msec_maximum": REQUIRED_WALL_P95_MSEC,
			"wall_p99_msec_maximum": REQUIRED_WALL_P99_MSEC,
			"wall_max_msec_maximum": required_wall_max_msec,
			"publication_count_minimum": required_publications,
			"presented_camera_generation_lag_maximum":
				presented_camera_generation_lag_maximum,
			"publication_serial_lag_maximum":
				MAX_IN_FLIGHT_PUBLICATIONS,
			"pending_readback_count_maximum":
				MAX_IN_FLIGHT_PUBLICATIONS,
		},
	}
	if int(_tileset.call("get_streaming_state")) == 4:
		failures.push_back("near-motion tileset entered FAILED")
	var final_selected := _basenames(
		Array(final_stats.get("selected_g", []))
	)
	if require_strict_selection_subset:
		if final_selected.is_empty() or final_selected.size() >= NEAR_URIS.size():
			failures.push_back(
				"near-motion view-local selection was not a strict subset"
			)
	elif view_local_frustum:
		# The moving v3 profile uses interactive SSE and may legitimately
		# coarsen from the settled NEAR leaves to MID/FAR ancestors. Validate
		# against the complete fixture, not only the initial NEAR frontier.
		if not _selection_is_within_fixture_universe(final_selected):
			failures.push_back(
				"near-motion v3 selection was empty or outside the fixture universe"
			)
	elif final_selected != expected_near:
		failures.push_back("near-motion selected set changed unexpectedly")
	if enforce:
		if profile_mode == "manual_v3":
			if (
				motion_begin_quality.is_empty()
				or not bool(motion_begin_quality.get("initialized", false))
				or quality_camera_generation_begin <= 0
			):
				failures.push_back(
					"near-motion v3 quality view was missing or uninitialized"
				)
			if (
				final_quality.is_empty()
				or not bool(final_quality.get("initialized", false))
				or int(final_quality.get("camera_generation", 0)) <= 0
			):
				failures.push_back(
					"near-motion v3 final quality view was missing or uninitialized"
				)
		if average_fps < REQUIRED_AVERAGE_FPS:
			failures.push_back(
				"near-motion average FPS below %.1f: %.3f"
				% [REQUIRED_AVERAGE_FPS, average_fps]
			)
		if float(wall_percentiles["p95_msec"]) > REQUIRED_WALL_P95_MSEC:
			failures.push_back(
				"near-motion wall p95 exceeds %.1f ms: %.3f"
				% [
					REQUIRED_WALL_P95_MSEC,
					float(wall_percentiles["p95_msec"]),
				]
			)
		if float(wall_percentiles["p99_msec"]) > REQUIRED_WALL_P99_MSEC:
			failures.push_back(
				"near-motion wall p99 exceeds %.1f ms: %.3f"
				% [
					REQUIRED_WALL_P99_MSEC,
					float(wall_percentiles["p99_msec"]),
				]
			)
		if float(wall_percentiles["max_msec"]) > required_wall_max_msec:
			failures.push_back(
				"near-motion wall maximum exceeds %.1f ms: %.3f"
				% [
					required_wall_max_msec,
					float(wall_percentiles["max_msec"]),
				]
			)
		if not bool(
			final_committed.get(
				"speculative_render_target_enabled",
				false
			)
		):
			failures.push_back(
				"near-motion budgeted speculative target was unavailable"
			)
		if int(
			final_committed.get("render_target_count", 0)
		) < 3:
			failures.push_back(
				"near-motion publication pipeline has fewer than three targets"
			)
		if publication_count < required_publications:
			failures.push_back(
				"near-motion publications below %d: %d"
				% [required_publications, publication_count]
			)
		if (
			maximum_presented_camera_generation_lag
			> presented_camera_generation_lag_maximum
		):
			failures.push_back(
				"near-motion presented camera generation lag exceeds %d: %d"
				% [
					presented_camera_generation_lag_maximum,
					maximum_presented_camera_generation_lag,
				]
			)
		if (
			maximum_publication_serial_lag
			> MAX_IN_FLIGHT_PUBLICATIONS
		):
			failures.push_back(
				"near-motion publication serial lag exceeds %d: %d"
				% [
					MAX_IN_FLIGHT_PUBLICATIONS,
					maximum_publication_serial_lag,
				]
			)
		if (
			maximum_pending_readback_count
			> MAX_IN_FLIGHT_PUBLICATIONS
		):
			failures.push_back(
				"near-motion pending readbacks exceed %d: %d"
				% [
					MAX_IN_FLIGHT_PUBLICATIONS,
					maximum_pending_readback_count,
				]
			)
		if rejection_count != 0:
			failures.push_back(
				"near-motion speculative publication rejected %d time(s)"
				% rejection_count
			)
	await _unload_and_finish(report, failures)


func _near_is_committed(
	stats: Dictionary,
	residency: Dictionary,
	expected_near: Array[String]
) -> bool:
	if (
		_basenames(Array(stats.get("selected_g", []))) != expected_near
		or _basenames(Array(stats.get("ready_g", []))) != expected_near
		or _basenames(Array(stats.get("resident_g", []))) != expected_near
		or not Array(stats.get("requested_g", [])).is_empty()
	):
		return false
	var committed_views := Array(residency.get("committed_views", []))
	return (
		committed_views.size() == 1
		and bool(
			Dictionary(committed_views[0]).get(
				"has_complete_submission",
				false
			)
		)
		and int(
			Dictionary(committed_views[0]).get(
				"logical_point_count",
				0
			)
		) > 0
	)


func _near_is_committed_for_mode(
	stats: Dictionary,
	residency: Dictionary,
	expected_near: Array[String],
	view_local_frustum: bool,
	require_strict_selection_subset: bool = false,
	require_selection_universe: bool = false
) -> bool:
	if not view_local_frustum:
		return _near_is_committed(stats, residency, expected_near)
	var selected := _basenames(Array(stats.get("selected_g", [])))
	if (
		selected.is_empty()
		or selected.size() > NEAR_URIS.size()
		or (
			require_selection_universe
			and not _selection_is_within_near_universe(selected)
		)
		or (
			require_strict_selection_subset
			and selected.size() >= NEAR_URIS.size()
		)
	):
		return false
	return _near_is_committed(stats, residency, selected)


func _selection_is_within_near_universe(
	selected: Array[String]
) -> bool:
	if selected.is_empty():
		return false
	for basename: String in selected:
		if not NEAR_URIS.has(basename):
			return false
	return true


func _selection_is_within_fixture_universe(
	selected: Array[String]
) -> bool:
	if selected.is_empty():
		return false
	for basename: String in selected:
		if (
			not FAR_URIS.has(basename)
			and not MID_URIS.has(basename)
			and not NEAR_URIS.has(basename)
		):
			return false
	return true


func _percentiles(values: Array[float]) -> Dictionary:
	if values.is_empty():
		return {
			"samples": 0,
			"p50_msec": -1.0,
			"p95_msec": -1.0,
			"p99_msec": -1.0,
			"max_msec": -1.0,
		}
	var sorted := values.duplicate()
	sorted.sort()
	var pick := func(fraction: float) -> float:
		var index := int(floor(fraction * float(sorted.size() - 1)))
		return snappedf(
			sorted[clampi(index, 0, sorted.size() - 1)],
			0.001
		)
	return {
		"samples": sorted.size(),
		"p50_msec": pick.call(0.50),
		"p95_msec": pick.call(0.95),
		"p99_msec": pick.call(0.99),
		"max_msec": snappedf(sorted[sorted.size() - 1], 0.001),
	}


func _compact_residency(residency: Dictionary) -> Dictionary:
	var committed := Array(residency.get("committed_views", []))
	return {
		"page_count": int(residency.get("page_count", -1)),
		"ready_page_count": int(
			residency.get("ready_page_count", -1)
		),
		"candidate_view_count": int(
			residency.get("candidate_view_count", -1)
		),
		"committed_view": (
			Dictionary(committed[0]).duplicate(true)
			if committed.size() == 1
			else {}
		),
	}


func _one_committed_view(residency: Dictionary) -> Dictionary:
	var committed := Array(residency.get("committed_views", []))
	return (
		Dictionary(committed[0])
		if committed.size() == 1
		else {}
	)


func _one_quality_view(residency: Dictionary) -> Dictionary:
	var quality_views := Array(residency.get("quality_views", []))
	return (
		Dictionary(quality_views[0])
		if quality_views.size() == 1
		else {}
	)


func _residency_snapshot() -> Dictionary:
	var manager = GaussianRenderManagerScript.get_instance()
	return (
		manager.get_residency_snapshot()
		if manager != null
		else {}
	)


func _unload_and_finish(
	report: Dictionary,
	failures: Array[String]
) -> void:
	var accepted := (
		bool(_tileset.call("unload"))
		if _tileset != null
		else false
	)
	var frames := 0
	var residency: Dictionary = {}
	while frames < MAX_UNLOAD_FRAMES:
		await get_tree().process_frame
		frames += 1
		residency = _residency_snapshot()
		var native := Dictionary(
			residency.get("native_snapshot", {})
		)
		if (
			int(_tileset.call("get_streaming_state")) == 0
			and int(residency.get("page_count", 0)) == 0
			and int(native.get("page_count", 0)) == 0
			and int(native.get("pending_completion_proofs", 0)) == 0
		):
			break
	report["unload"] = {
		"accepted": accepted,
		"frames": frames,
		"state": (
			int(_tileset.call("get_streaming_state"))
			if _tileset != null
			else -1
		),
		"page_count": int(residency.get("page_count", 0)),
		"native_page_count": int(
			Dictionary(residency.get("native_snapshot", {})).get(
				"page_count",
				0
			)
		),
	}
	if (
		not accepted
		or _tileset == null
		or int(_tileset.call("get_streaming_state")) != 0
		or int(residency.get("page_count", 0)) != 0
	):
		failures.push_back("near-motion unload did not drain")
	await _finish(report, failures)
