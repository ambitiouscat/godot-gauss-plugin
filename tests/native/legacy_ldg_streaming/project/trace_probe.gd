extends "res://probe.gd"

const MAX_KEYFRAME_FRAMES := 1800
const MIN_KEYFRAME_FRAMES := 120

const FAR_URIS: Array[String] = [
	"15_26959_9058.ply",
	"15_26959_9059.ply",
	"15_26959_9060.ply",
	"15_26960_9059.ply",
	"15_26960_9060.ply",
]
const MID_URIS: Array[String] = [
	"16_53919_18117.ply",
	"16_53919_18118.ply",
	"16_53919_18119.ply",
	"16_53919_18120.ply",
	"16_53919_18121.ply",
	"16_53920_18118.ply",
	"16_53920_18119.ply",
	"16_53920_18120.ply",
]
const NEAR_URIS: Array[String] = [
	"17_107838_36235.ply",
	"17_107838_36236.ply",
	"17_107838_36237.ply",
	"17_107838_36238.ply",
	"17_107838_36239.ply",
	"17_107838_36240.ply",
	"17_107838_36241.ply",
	"17_107839_36235.ply",
	"17_107839_36236.ply",
	"17_107839_36237.ply",
	"17_107839_36238.ply",
	"17_107839_36239.ply",
	"17_107839_36240.ply",
	"17_107839_36241.ply",
	"17_107839_36242.ply",
	"17_107839_36243.ply",
	"17_107840_36236.ply",
	"17_107840_36237.ply",
	"17_107840_36238.ply",
	"17_107840_36239.ply",
	"17_107840_36240.ply",
	"17_107840_36241.ply",
]
const TRACE_KEYFRAMES := [
	{
		"id": "forward_far",
		"position": Vector3(
			-28.3318099975586,
			2084.750831604004,
			20176.739151000977
		),
		"selected": FAR_URIS,
		"retiring": [],
		"cumulative_io": 5,
	},
	{
		"id": "forward_mid",
		"position": Vector3(
			-28.3318099975586,
			1084.750831604004,
			5176.739151000977
		),
		"selected": MID_URIS,
		"retiring": FAR_URIS,
		"cumulative_io": 13,
	},
	{
		"id": "forward_near",
		"position": Vector3(
			-28.3318099975586,
			684.7508316040039,
			1376.739151000977
		),
		"selected": NEAR_URIS,
		"retiring": MID_URIS,
		"cumulative_io": 35,
	},
	{
		"id": "reverse_mid",
		"position": Vector3(
			-28.3318099975586,
			1084.750831604004,
			5176.739151000977
		),
		"selected": MID_URIS,
		"retiring": NEAR_URIS,
		"cumulative_io": 35,
	},
	{
		"id": "reverse_far",
		"position": Vector3(
			-28.3318099975586,
			2084.750831604004,
			20176.739151000977
		),
		"selected": FAR_URIS,
		"retiring": MID_URIS,
		"cumulative_io": 35,
	},
]


func _ready() -> void:
	call_deferred("_run_trace")


func _run_trace() -> void:
	var failures: Array[String] = []
	var report := {
		"schema": "gdspatial-legacy-ldg-runtime-trace-v1",
		"source_uri": SOURCE_URI,
		"cold_partition": OS.get_environment(
			"GDSPATIAL_LEGACY_LDG_COLD_PARTITION"
		),
		"runtime_process_id": OS.get_process_id(),
		"runtime_run_id": OS.get_environment(
			"GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID"
		),
		"rendering_driver": RenderingServer.get_current_rendering_driver_name(),
		"rendering_method": RenderingServer.get_current_rendering_method(),
		"root_baseline": {},
		"keyframes": [],
		"unload": {},
		"failures": failures,
		"passed": false,
	}
	if not _create_scene(failures):
		await _finish(report, failures)
		return

	_tileset = ClassDB.instantiate("GDSpatialTileset3D")
	_tileset.name = "LegacyLdgTraceTileset"
	add_child(_tileset)
	_tileset.set("source_uri", SOURCE_URI)
	_tileset.set("georeference_path", NodePath("../Georeference"))
	var profile_mode := OS.get_environment(
		"GDSPATIAL_TEST_GAUSSIAN_STREAMING_PROFILE_MODE"
	)
	if profile_mode == "manual":
		if not ClassDB.class_exists(
			"GDSpatialGaussianStreamingProfile"
		):
			failures.push_back(
				"Gaussian streaming profile ClassDB class is missing"
			)
			await _finish(report, failures)
			return
		var streaming_profile: Resource = ClassDB.instantiate(
			"GDSpatialGaussianStreamingProfile"
		)
		streaming_profile.set("resource_mode", 1)
		streaming_profile.set("maximum_screen_space_error", 16.0)
		# The immutable trace freezes eight simultaneous Cesium loads. This
		# is a trace input, not a production default.
		streaming_profile.set(
			"maximum_simultaneous_tile_loads",
			8
		)
		_tileset.set(
			"gaussian_streaming_profile",
			streaming_profile
		)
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
		"stats": root_stats,
	}
	if not bool(_tileset.call("is_root_ready")):
		failures.push_back("trace root did not become ready")
	if int(root_stats.get("root_request_count", 0)) != 1:
		failures.push_back("trace root request count is not one")
	if Array(root_stats.get("approved_content", [])).size() != 39:
		failures.push_back("trace root closure is not exactly 39 URIs")
	if (
		String(root_stats.get("source_raw_cache_mode", ""))
		!= "none_project_res_process_local"
	):
		failures.push_back(
			"trace project-res source unexpectedly owns a raw cache"
		)
	if not String(
		root_stats.get("source_security_partition_id", "")
	).begins_with("project-res-v1:res://"):
		failures.push_back(
			"trace project-res security partition is missing or invalid"
		)
	for key: String in [
		"content_io_started_count",
		"successful_content_io_count",
		"converter_invocation_count",
		"converter_success_count",
	]:
		if int(root_stats.get(key, -1)) != 0:
			failures.push_back("trace root baseline is eager for " + key)
	for key: String in [
		"selected_g",
		"prefetch_g",
		"eligible_g",
		"requested_g",
		"decoded_g",
		"ready_g",
		"resident_g",
		"retiring_g",
	]:
		if not Array(root_stats.get(key, [])).is_empty():
			failures.push_back("trace root set is not empty: " + key)
	if not failures.is_empty() or not _register_view(failures):
		await _finish(report, failures)
		return

	var keyframe_reports: Array[Dictionary] = []
	var previous_expected_io := 0
	for definition: Dictionary in TRACE_KEYFRAMES:
		var expected := _string_array(definition["selected"])
		var expected_retiring := _string_array(
			definition["retiring"]
		)
		var expected_io := int(definition["cumulative_io"])
		var expects_staging_upload := expected_io > previous_expected_io
		_camera.global_position = Vector3(definition["position"])
		_camera.look_at(CAMERA_TARGET, Vector3.UP)
		_camera.force_update_transform()
		await get_tree().process_frame
		print(
			"[gdspatial-legacy-ldg-trace] pose %s camera=%s"
			% [
				String(definition["id"]),
				str(_camera.global_position),
			]
		)

		var frame_count := 0
		var maximum_loading := 0
		var maximum_request_concurrency := 0
		var maximum_resident := 0
		var maximum_staging_high_water_lease_count := 0
		var maximum_transition_selected_set_lease_count := 0
		var retiring_observed: Array[String] = []
		var settled_stats: Dictionary = {}
		while (
			frame_count < MAX_KEYFRAME_FRAMES
			and int(_tileset.call("get_streaming_state")) != 4
		):
			await get_tree().process_frame
			frame_count += 1
			var stats: Dictionary = _tileset.call("get_streaming_stats")
			maximum_loading = maxi(
				maximum_loading,
				int(stats.get("loading_tiles", 0))
			)
			maximum_request_concurrency = maxi(
				maximum_request_concurrency,
				int(stats.get("request_concurrency_peak", 0))
			)
			maximum_resident = maxi(
				maximum_resident,
				int(stats.get("resident_tiles", 0))
			)
			maximum_staging_high_water_lease_count = maxi(
				maximum_staging_high_water_lease_count,
				int(
					stats.get(
						"staging_high_water_lease_count",
						0
					)
				)
			)
			maximum_transition_selected_set_lease_count = maxi(
				maximum_transition_selected_set_lease_count,
				int(
					stats.get(
						"transition_selected_set_lease_count",
						0
					)
				)
			)
			retiring_observed = _set_union(
				retiring_observed,
				_basenames(Array(stats.get("retiring_g", [])))
			)
			if frame_count % 120 == 0:
				var residency := _capture_residency_snapshot()
				var transition: Dictionary = residency.get(
					"transition",
					{}
				)
				var last_error: Dictionary = residency.get(
					"last_error",
					{}
				)
				print(
					(
						"[gdspatial-legacy-ldg-trace] %s frame=%d "
						+ "selected=%d requested=%d decoded=%d "
						+ "ready=%d resident=%d io=%d converter=%d "
						+ "selection_generation=%d view_generation=%d "
						+ "renderer_pages=%d renderer_ready=%d "
						+ "transition_active=%s transition_last=%s "
						+ "renderer_error=%s renderer_operation=%s"
					)
					% [
						String(definition["id"]),
						frame_count,
						Array(stats.get("selected_g", [])).size(),
						Array(stats.get("requested_g", [])).size(),
						Array(stats.get("decoded_g", [])).size(),
						Array(stats.get("ready_g", [])).size(),
						Array(stats.get("resident_g", [])).size(),
						int(stats.get("content_io_started_count", -1)),
						int(stats.get("converter_invocation_count", -1)),
						int(stats.get("selection_generation", -1)),
						int(_view.call("get_generation")),
						int(residency.get("page_count", -1)),
						int(residency.get("ready_page_count", -1)),
						str(transition.get("active", false)),
						String(
							Dictionary(
								transition.get("last", {})
							).get("stage", "")
						),
						String(last_error.get("error_id", "")),
						String(last_error.get("operation", "")),
					]
				)
			if (
				frame_count >= MIN_KEYFRAME_FRAMES
				and _trace_keyframe_settled(
					stats,
					expected,
					expected_io
				)
			):
				settled_stats = stats
				break

		if settled_stats.is_empty():
			settled_stats = _tileset.call("get_streaming_stats")
			failures.push_back(
				"keyframe %s did not settle: %s"
				% [
					String(definition["id"]),
					JSON.stringify(settled_stats),
				]
			)
		_validate_keyframe(
			String(definition["id"]),
			settled_stats,
			expected,
			expected_retiring,
			retiring_observed,
			expected_io,
			expects_staging_upload,
			maximum_request_concurrency,
			maximum_staging_high_water_lease_count,
			maximum_transition_selected_set_lease_count,
			failures
		)
		keyframe_reports.push_back({
			"id": String(definition["id"]),
			"frames": frame_count,
			"selected_g": _basenames(
				Array(settled_stats.get("selected_g", []))
			),
			"prefetch_g": _basenames(
				Array(settled_stats.get("prefetch_g", []))
			),
			"eligible_g": _basenames(
				Array(settled_stats.get("eligible_g", []))
			),
			"requested_g": _basenames(
				Array(settled_stats.get("requested_g", []))
			),
			"decoded_g": _basenames(
				Array(settled_stats.get("decoded_g", []))
			),
			"ready_g": _basenames(
				Array(settled_stats.get("ready_g", []))
			),
			"resident_g": _basenames(
				Array(settled_stats.get("resident_g", []))
			),
			"retiring_observed_g": retiring_observed,
			"content_io_started_count": int(
				settled_stats.get("content_io_started_count", -1)
			),
			"successful_content_io_count": int(
				settled_stats.get("successful_content_io_count", -1)
			),
			"converter_invocation_count": int(
				settled_stats.get("converter_invocation_count", -1)
			),
			"converter_success_count": int(
				settled_stats.get("converter_success_count", -1)
			),
			"maximum_loading": maximum_loading,
			"maximum_request_concurrency":
				maximum_request_concurrency,
			"maximum_resident": maximum_resident,
			"maximum_staging_high_water_lease_count":
				maximum_staging_high_water_lease_count,
			"maximum_transition_selected_set_lease_count":
				maximum_transition_selected_set_lease_count,
			"selection_generation": int(
				settled_stats.get("selection_generation", 0)
			),
			"budgets": {
				"cpu_bytes": int(
					settled_stats.get("cpu_bytes", -1)
				),
				"gpu_bytes": int(
					settled_stats.get("gpu_bytes", -1)
				),
				"staging_bytes": int(
					settled_stats.get("staging_bytes", -1)
				),
				"transition_bytes": int(
					settled_stats.get("transition_bytes", -1)
				),
				"staging_high_water_lease_count": int(
					settled_stats.get(
						"staging_high_water_lease_count",
						-1
					)
				),
				"staging_high_water_lease_segment_count": int(
					settled_stats.get(
						"staging_high_water_lease_segment_count",
						-1
					)
				),
				"transition_selected_set_lease_count": int(
					settled_stats.get(
						"transition_selected_set_lease_count",
						-1
					)
				),
				"transition_selected_set_generation": int(
					settled_stats.get(
						"transition_selected_set_generation",
						-1
					)
				),
				"core_physical_gpu_peak_bytes": int(
					settled_stats.get(
						"core_physical_gpu_peak_bytes",
						-1
					)
				),
				"core_staging_peak_bytes": int(
					settled_stats.get(
						"core_staging_peak_bytes",
						-1
					)
				),
				"core_decoded_cpu_peak_bytes": int(
					settled_stats.get(
						"core_decoded_cpu_peak_bytes",
						-1
					)
				),
				"core_transition_peak_bytes": int(
					settled_stats.get(
						"core_transition_peak_bytes",
						-1
					)
				),
			},
			"content_events": _canonical_events(
				Array(settled_stats.get("content_events", []))
			),
			"renderer_residency": _capture_residency_snapshot(),
		})
		previous_expected_io = expected_io
		if not failures.is_empty():
			break
	report["keyframes"] = keyframe_reports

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
		failures.push_back("trace unload did not reach UNLOADED")
	for key: String in [
		"resident_tiles",
		"loading_tiles",
		"cpu_bytes",
		"gpu_bytes",
		"staging_bytes",
		"transition_bytes",
		"pending_retirement_bytes",
	]:
		if int(drained.get(key, -1)) != 0:
			failures.push_back("trace unload did not drain " + key)
	await _finish(report, failures)


func _capture_residency_snapshot() -> Dictionary:
	var manager = GaussianRenderManagerScript.get_instance()
	if manager == null:
		return {}
	return manager.get_residency_snapshot()


func _trace_keyframe_settled(
	stats: Dictionary,
	expected: Array[String],
	expected_io: int
) -> bool:
	for key: String in [
		"selected_g",
		"eligible_g",
		"decoded_g",
		"ready_g",
		"resident_g",
	]:
		if _basenames(Array(stats.get(key, []))) != expected:
			return false
	# `requested_g` is the bounded in-flight Cesium content-ticket set. A
	# settled generation has completed those requests, so both it and the
	# frozen zero-prefetch set must be empty.
	if (
		not Array(stats.get("requested_g", [])).is_empty()
		or not Array(stats.get("prefetch_g", [])).is_empty()
	):
		return false
	if (
		int(stats.get("content_io_started_count", -1)) != expected_io
		or int(stats.get("successful_content_io_count", -1)) != expected_io
		or int(stats.get("converter_invocation_count", -1)) != expected_io
		or int(stats.get("converter_success_count", -1)) != expected_io
		or int(stats.get("duplicate_content_request_count", -1)) != 0
	):
		return false
	# Content readiness alone is not the terminal replacement boundary.
	# A slower GPU may still be retiring the previous committed submission
	# after Cesium's selected set is already ready. Keep sampling until every
	# phase-scoped Core lease has returned to zero so the keyframe cannot turn
	# normal bounded retirement latency into a false resource-leak failure.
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
		expected
	)


func _validate_keyframe(
	id: String,
	stats: Dictionary,
	expected: Array[String],
	expected_retiring: Array[String],
	retiring_observed: Array[String],
	expected_io: int,
	expects_staging_upload: bool,
	maximum_request_concurrency: int,
	maximum_staging_high_water_lease_count: int,
	maximum_transition_selected_set_lease_count: int,
	failures: Array[String]
) -> void:
	if not _trace_keyframe_settled(stats, expected, expected_io):
		failures.push_back(id + " settled telemetry differs from frozen trace")
	if retiring_observed != expected_retiring:
		failures.push_back(
			"%s retiring set mismatch: %s"
			% [id, JSON.stringify(retiring_observed)]
		)
	if maximum_request_concurrency > 8:
		failures.push_back(
			"%s exceeded request concurrency: %d"
			% [id, maximum_request_concurrency]
		)
	var expected_staging_lease_count := 1 if expects_staging_upload else 0
	if (
		maximum_staging_high_water_lease_count
		!= expected_staging_lease_count
	):
		failures.push_back(
			(
				"%s expected %d logical staging high-water leases, "
				+ "observed %d"
			)
			% [
				id,
				expected_staging_lease_count,
				maximum_staging_high_water_lease_count,
			]
		)
	if (
		maximum_transition_selected_set_lease_count
			> 1
	):
		failures.push_back(
			"%s created more than one selected-set transition lease"
			% id
		)
	elif (
		id != "forward_far"
		and maximum_transition_selected_set_lease_count != 1
	):
		failures.push_back(
			"%s did not expose its one selected-set transition lease"
			% id
		)
	if int(stats.get("budget_denials", 0)) != 0:
		failures.push_back(id + " reported an unexpected budget denial")
	if int(stats.get("staging_bytes", -1)) != 0:
		failures.push_back(id + " retained Core staging after settlement")
	if int(stats.get("transition_bytes", -1)) != 0:
		failures.push_back(id + " retained Core transition after settlement")
	if int(stats.get("staging_high_water_lease_count", -1)) != 0:
		failures.push_back(
			id + " retained the logical staging high-water lease"
		)
	if int(stats.get("staging_high_water_lease_segment_count", -1)) != 0:
		failures.push_back(
			id + " retained a staging high-water ticket segment"
		)
	if int(stats.get("transition_selected_set_lease_count", -1)) != 0:
		failures.push_back(
			id + " retained a selected-set transition lease"
		)
	if int(stats.get("transition_selected_set_generation", -1)) != 0:
		failures.push_back(
			id + " retained a selected-set transition generation"
		)
	if int(stats.get("core_staging_peak_bytes", 0)) <= 0:
		failures.push_back(id + " did not attribute upload staging")
	if (
		id != "forward_far"
		and int(stats.get("core_transition_peak_bytes", 0)) <= 0
	):
		failures.push_back(id + " did not attribute REPLACE transition")


func _current_events_ready(
	events: Array,
	expected: Array[String]
) -> bool:
	var matched: Array[String] = []
	for value in events:
		var event := Dictionary(value)
		var source := String(event.get("source_uri", "")).get_file()
		if source not in expected:
			continue
		if (
			int(event.get("ticket_id", 0)) <= 0
			or int(event.get("adapter_owner_token", 0)) <= 0
			or String(event.get("request_cause", "")) != "selected"
			or String(event.get("source_profile", "")) != "legacy-ldg-manifest-v1"
			or String(event.get("normalizer_profile", "")) != "legacy-ldg-normalizer-v1"
			or String(event.get("bridge_profile", "")) != "legacy-ldg-ply-bridge-v1"
			or int(event.get("source_io_count", 0)) != 1
			or int(event.get("converter_decode_count", 0)) != 1
			or int(event.get("load_prepare_count", 0)) != 1
			or int(event.get("main_prepare_count", 0)) != 1
			or int(event.get("upload_count", 0)) != 1
			or not bool(event.get("selected", false))
			or not bool(event.get("decoded", false))
			or not bool(event.get("ready", false))
			or not bool(event.get("resident", false))
			or bool(event.get("failed", false))
			or bool(event.get("cancelled", false))
			or bool(event.get("stale_completion_suppressed", false))
		):
			return false
		matched.push_back(source)
	matched.sort()
	return matched == expected


func _canonical_events(events: Array) -> Array[Dictionary]:
	var result: Array[Dictionary] = []
	for value in events:
		var event := Dictionary(value)
		result.push_back({
			"source_uri": String(event.get("source_uri", "")).get_file(),
			"ticket_present": int(event.get("ticket_id", 0)) > 0,
			"owner_present": int(event.get("adapter_owner_token", 0)) > 0,
			"request_cause": String(event.get("request_cause", "")),
			"source_profile": String(event.get("source_profile", "")),
			"normalizer_profile": String(
				event.get("normalizer_profile", "")
			),
			"bridge_profile": String(event.get("bridge_profile", "")),
			"failure_stage": String(event.get("failure_stage", "")),
			"source_io_count": int(event.get("source_io_count", 0)),
			"converter_decode_count": int(
				event.get("converter_decode_count", 0)
			),
			"load_prepare_count": int(
				event.get("load_prepare_count", 0)
			),
			"main_prepare_count": int(
				event.get("main_prepare_count", 0)
			),
			"upload_count": int(event.get("upload_count", 0)),
			"selected": bool(event.get("selected", false)),
			"prefetched": bool(event.get("prefetched", false)),
			"decoded": bool(event.get("decoded", false)),
			"ready": bool(event.get("ready", false)),
			"resident": bool(event.get("resident", false)),
			"retiring": bool(event.get("retiring", false)),
			"cancelled": bool(event.get("cancelled", false)),
			"failed": bool(event.get("failed", false)),
			"budget_denied": bool(event.get("budget_denied", false)),
			"stale_completion_suppressed": bool(
				event.get("stale_completion_suppressed", false)
			),
		})
	result.sort_custom(
		func(left: Dictionary, right: Dictionary) -> bool:
			return String(left["source_uri"]) < String(right["source_uri"])
	)
	return result


func _string_array(values: Variant) -> Array[String]:
	var result: Array[String] = []
	for value in Array(values):
		result.push_back(String(value))
	result.sort()
	return result


func _set_union(
	left: Array[String],
	right: Array[String]
) -> Array[String]:
	var result := left.duplicate()
	for value: String in right:
		if value not in result:
			result.push_back(value)
	result.sort()
	return result
