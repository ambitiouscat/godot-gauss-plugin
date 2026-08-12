extends "res://trace_probe.gd"

const STRESS_DURATION_ENV := "GDSPATIAL_LEGACY_LDG_STRESS_DURATION_SECONDS"
const MIN_STRESS_DURATION_SECONDS := 30
const MAX_STRESS_DURATION_SECONDS := 7200
const MAX_LIVE_CONTENT := 39
const MAX_SELECTED_CONTENT := 22
const MAX_RENDERER_PAGES := 39
const MAX_SAMPLE_HISTORY := 24

var _approved_uris: Array[String] = []
var _attribution_violation_count := 0
var _bound_violation_count := 0
var _stuck_state_count := 0
var _endpoint_mismatch_count := 0
var _frames_observed := 0
var _keyframes_observed := 0
var _maxima: Dictionary = {}
var _recent_samples: Array[Dictionary] = []
var _endpoint_baseline: Dictionary = {}
var _endpoint_final: Dictionary = {}
var _warmup_profiles: Dictionary = {}
var _stress_io_count := 0
var _stress_decode_count := 0
var _warmup_counter_caps: Dictionary = {}
var _retirement_capacity_deferral_total := 0
var _retirement_capacity_transition_count := 0
var _retirement_capacity_max_per_transition := 0
var _last_observed_capacity_identity := ""
var _last_observed_capacity_count := 0
var _recent_retirement_capacity_deferrals: Array[Dictionary] = []
var _transition_retirement_error_count := 0
var _render_test_operation_pending := false
var _render_test_operation_result: Dictionary = {}


func _ready() -> void:
	call_deferred("_run_stress")


func _run_stress() -> void:
	var failures: Array[String] = []
	var duration_seconds := _requested_duration_seconds(failures)
	var report := {
		"schema": "gdspatial-legacy-ldg-round-trip-stress-v1",
		"source_uri": SOURCE_URI,
		"runtime_process_id": OS.get_process_id(),
		"runtime_run_id": OS.get_environment(
			"GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID"
		),
		"rendering_driver": RenderingServer.get_current_rendering_driver_name(),
		"rendering_method": RenderingServer.get_current_rendering_method(),
		"target_duration_seconds": duration_seconds,
		"warmup": {},
		"stress": {},
		"unload": {},
		"failures": failures,
		"passed": false,
	}
	if not failures.is_empty() or not _create_scene(failures):
		await _finish(report, failures)
		return

	_tileset = ClassDB.instantiate("GDSpatialTileset3D")
	_tileset.name = "LegacyLdgStressTileset"
	add_child(_tileset)
	_tileset.set("source_uri", SOURCE_URI)
	_tileset.set("georeference_path", NodePath("../Georeference"))
	if (
		OS.get_environment(
			"GDSPATIAL_TEST_GAUSSIAN_STREAMING_PROFILE_MODE"
		) == "manual"
	):
		var streaming_profile: Resource = ClassDB.instantiate(
			"GDSpatialGaussianStreamingProfile"
		)
		streaming_profile.set("resource_mode", 1)
		streaming_profile.set("maximum_screen_space_error", 16.0)
		streaming_profile.set(
			"maximum_simultaneous_tile_loads",
			8
		)
		_tileset.set(
			"gaussian_streaming_profile",
			streaming_profile
		)
	var completion_drop_count := int(
		OS.get_environment(
			"GDSPATIAL_TEST_DROP_COMPLETION_CALLBACK_COUNT"
		)
	)
	if completion_drop_count > 0:
		var drop_configuration: Dictionary = (
			await _configure_completion_callback_drop(
				completion_drop_count
			)
		)
		report["completion_callback_drop_test"] = (
			drop_configuration.duplicate(true)
		)
		if not bool(drop_configuration.get("accepted", false)):
			failures.push_back(
				"could not configure completion callback drop: %s"
				% JSON.stringify(drop_configuration)
			)
			await _finish(report, failures)
			return
	if not bool(_tileset.call("request_load")):
		failures.push_back(
			"stress request_load rejected: %s"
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
	_approved_uris = _basenames(
		Array(root_stats.get("approved_content", []))
	)
	report["root"] = {
		"frames": root_frames,
		"root_ready": bool(_tileset.call("is_root_ready")),
		"gaussian_streaming_profile": Dictionary(
			root_stats.get("gaussian_streaming_profile", {})
		).duplicate(true),
		"root_request_count": int(
			root_stats.get("root_request_count", -1)
		),
		"approved_content": _approved_uris,
		"content_io_started_count": int(
			root_stats.get("content_io_started_count", -1)
		),
		"converter_invocation_count": int(
			root_stats.get("converter_invocation_count", -1)
		),
	}
	if not bool(_tileset.call("is_root_ready")):
		failures.push_back("stress root did not become ready")
	if int(root_stats.get("root_request_count", 0)) != 1:
		failures.push_back("stress root request count is not one")
	if _approved_uris.size() != MAX_LIVE_CONTENT:
		failures.push_back("stress root closure is not exactly 39 URIs")
	if (
		int(root_stats.get("content_io_started_count", -1)) != 0
		or int(root_stats.get("converter_invocation_count", -1)) != 0
	):
		failures.push_back("stress root baseline eagerly loaded PLY content")
	if not failures.is_empty() or not _register_view(failures):
		await _finish(report, failures)
		return

	var warmup_start_ms := Time.get_ticks_msec()
	var warmup_keyframes: Array[Dictionary] = []
	for definition: Dictionary in TRACE_KEYFRAMES:
		var warmup_sample: Dictionary = await _settle_keyframe(
			definition,
			int(definition["cumulative_io"]),
			failures,
			"warmup"
		)
		warmup_keyframes.push_back(warmup_sample)
		_warmup_profiles[String(definition["id"])] = (
			warmup_sample.duplicate(true)
		)
		if not failures.is_empty():
			break
	var warmup_seconds := (
		float(Time.get_ticks_msec() - warmup_start_ms) / 1000.0
	)
	report["warmup"] = {
		"duration_seconds": warmup_seconds,
		"keyframes": warmup_keyframes,
		"completed": (
			failures.is_empty()
			and warmup_keyframes.size() == TRACE_KEYFRAMES.size()
		),
	}
	if not failures.is_empty():
		await _unload_stress(report, failures)
		return

	_warmup_counter_caps = {
		"failed_tiles": int(_maxima.get("failed_tiles", 0)),
		"budget_denials": int(_maxima.get("budget_denials", 0)),
		"request_budget_denials": int(
			_maxima.get("request_budget_denials", 0)
		),
		"decode_budget_denials": int(
			_maxima.get("decode_budget_denials", 0)
		),
	}
	(report["warmup"] as Dictionary)["counter_caps"] = (
		_warmup_counter_caps.duplicate(true)
	)
	var baseline_stats: Dictionary = _tileset.call("get_streaming_stats")
	var baseline_residency := _residency_snapshot()
	_stress_io_count = int(
		baseline_stats.get("content_io_started_count", -1)
	)
	_stress_decode_count = int(
		baseline_stats.get("converter_invocation_count", -1)
	)
	_endpoint_baseline = _endpoint_vector(
		baseline_stats,
		baseline_residency
	)
	if (
		not _profile_settled(
			baseline_stats,
			baseline_residency,
			Dictionary(_warmup_profiles.get("reverse_far", {}))
		)
		or _stress_io_count != 35
		or _stress_decode_count != 35
	):
		failures.push_back(
			"warm-up endpoint was not fully settled before timed stress"
		)
		await _unload_stress(report, failures)
		return

	var stress_start_ms := Time.get_ticks_msec()
	var target_ms := duration_seconds * 1000
	var completed_cycles := 0
	var completed_forward_paths := 0
	var completed_reverse_paths := 0
	while (
		Time.get_ticks_msec() - stress_start_ms < target_ms
		and failures.is_empty()
	):
		var cycle_samples: Array[Dictionary] = []
		for definition: Dictionary in TRACE_KEYFRAMES:
			var sample: Dictionary = await _settle_keyframe(
				definition,
				35,
				failures,
				"stress"
			)
			cycle_samples.push_back(sample)
			if String(definition["id"]) == "forward_near":
				completed_forward_paths += 1
			elif String(definition["id"]) == "reverse_far":
				completed_reverse_paths += 1
			if not failures.is_empty():
				break
		if not failures.is_empty():
			break
		completed_cycles += 1
		var endpoint_stats: Dictionary = (
			_tileset.call("get_streaming_stats")
		)
		var endpoint_residency := _residency_snapshot()
		_endpoint_final = _endpoint_vector(
			endpoint_stats,
			endpoint_residency
		)
		if _endpoint_final != _endpoint_baseline:
			_endpoint_mismatch_count += 1
			_fail_once(
				failures,
				"cycle endpoint live page/RID/task vector changed"
			)
		_append_recent_sample({
			"cycle": completed_cycles,
			"elapsed_seconds": (
				float(Time.get_ticks_msec() - stress_start_ms) / 1000.0
			),
			"keyframes": cycle_samples,
			"endpoint": _endpoint_final.duplicate(true),
		})
		if completed_cycles % 5 == 0:
			print(
				(
					"[gdspatial-legacy-ldg-stress] cycles=%d "
					+ "elapsed=%.1fs frames=%d pages=%d"
				)
				% [
					completed_cycles,
					float(Time.get_ticks_msec() - stress_start_ms)
						/ 1000.0,
					_frames_observed,
					int(_endpoint_final.get("page_count", -1)),
				]
			)

	var actual_duration_seconds := (
		float(Time.get_ticks_msec() - stress_start_ms) / 1000.0
	)
	if actual_duration_seconds < float(duration_seconds):
		_fail_once(failures, "timed stress ended before requested duration")
	if completed_cycles < 1:
		_fail_once(failures, "timed stress completed no full round trip")
	if (
		completed_forward_paths != completed_cycles
		or completed_reverse_paths != completed_cycles
	):
		_fail_once(failures, "forward/reverse path counts are incomplete")
	var final_stats: Dictionary = _tileset.call("get_streaming_stats")
	report["stress"] = {
		"actual_duration_seconds": actual_duration_seconds,
		"completed_cycles": completed_cycles,
		"completed_forward_paths": completed_forward_paths,
		"completed_reverse_paths": completed_reverse_paths,
		"frames_observed": _frames_observed,
		"keyframes_observed": _keyframes_observed,
		"attribution_violation_count": _attribution_violation_count,
		"bound_violation_count": _bound_violation_count,
		"stuck_state_count": _stuck_state_count,
		"endpoint_mismatch_count": _endpoint_mismatch_count,
		"endpoint_baseline": _endpoint_baseline,
		"endpoint_final": _endpoint_final,
		"maxima": _maxima,
		"recent_cycle_samples": _recent_samples,
		"retirement_capacity_deferral_total":
			_retirement_capacity_deferral_total,
		"retirement_capacity_transition_count":
			_retirement_capacity_transition_count,
		"retirement_capacity_max_per_transition":
			_retirement_capacity_max_per_transition,
		"recent_retirement_capacity_deferrals":
			_recent_retirement_capacity_deferrals,
		"transition_retirement_error_count":
			_transition_retirement_error_count,
		"warmup_final_content_io_count": _stress_io_count,
		"warmup_final_converter_invocation_count":
			_stress_decode_count,
		"final_content_io_started_count": int(
			final_stats.get("content_io_started_count", -1)
		),
		"final_successful_content_io_count": int(
			final_stats.get("successful_content_io_count", -1)
		),
		"final_converter_invocation_count": int(
			final_stats.get("converter_invocation_count", -1)
		),
		"final_converter_success_count": int(
			final_stats.get("converter_success_count", -1)
		),
		"duplicate_content_request_count": int(
			final_stats.get("duplicate_content_request_count", -1)
		),
	}
	if (
		int(final_stats.get("content_io_started_count", -1))
			!= _stress_io_count
		or int(final_stats.get("successful_content_io_count", -1))
			!= _stress_io_count
		or int(final_stats.get("converter_invocation_count", -1))
			!= _stress_decode_count
		or int(final_stats.get("converter_success_count", -1))
			!= _stress_decode_count
		or int(final_stats.get("duplicate_content_request_count", -1)) != 0
	):
		_fail_once(
			failures,
			"post-warm-up I/O/decode counts were not stable at 35"
		)
	await _unload_stress(report, failures)


func _requested_duration_seconds(failures: Array[String]) -> int:
	var value := OS.get_environment(STRESS_DURATION_ENV)
	if value.is_empty():
		return 1800
	if not value.is_valid_int():
		failures.push_back("stress duration is not an integer")
		return 0
	var result := int(value)
	if (
		result < MIN_STRESS_DURATION_SECONDS
		or result > MAX_STRESS_DURATION_SECONDS
	):
		failures.push_back("stress duration is outside the 30..7200 range")
	return result


func _settle_keyframe(
	definition: Dictionary,
	expected_io: int,
	failures: Array[String],
	phase: String
) -> Dictionary:
	var id := String(definition["id"])
	var expected := _string_array(definition["selected"])
	_camera.global_position = Vector3(definition["position"])
	_camera.look_at(CAMERA_TARGET, Vector3.UP)
	_camera.force_update_transform()
	await get_tree().process_frame

	var frame_count := 0
	var settled_stats: Dictionary = {}
	var settled_residency: Dictionary = {}
	while (
		frame_count < MAX_KEYFRAME_FRAMES
		and int(_tileset.call("get_streaming_state")) != 4
		and failures.is_empty()
	):
		await get_tree().process_frame
		frame_count += 1
		var stats: Dictionary = _tileset.call("get_streaming_stats")
		var residency := _residency_snapshot()
		_observe_frame(stats, residency, failures)
		var settled := false
		if phase == "warmup":
			if expected_io < 35:
				settled = _trace_keyframe_settled(
					stats,
					expected,
					expected_io
				)
			elif id == "forward_near":
				settled = _warmup_near_dwell_complete(
					stats,
					residency,
					expected
				)
			else:
				settled = _warmup_terminal_settled(
					stats,
					residency,
					expected_io,
					expected
				)
		else:
			if id == "reverse_far":
				settled = _profile_settled(
					stats,
					residency,
					Dictionary(_warmup_profiles.get(id, {}))
				)
			else:
				settled = _stress_dwell_complete(
					stats,
					residency,
					expected
				)
		if frame_count >= MIN_KEYFRAME_FRAMES and settled:
			settled_stats = stats
			settled_residency = residency
			break
		if frame_count % 120 == 0:
			print(
				"[gdspatial-legacy-ldg-stress] settle %s/%s %s"
				% [
					phase,
					id,
					JSON.stringify(
						_settlement_diagnostics(stats, residency)
					),
				]
			)
	if settled_stats.is_empty():
		_stuck_state_count += 1
		_fail_once(
			failures,
			"%s keyframe %s did not settle" % [phase, id]
		)
		settled_stats = _tileset.call("get_streaming_stats")
		settled_residency = _residency_snapshot()
	_keyframes_observed += 1
	var sample := {
		"id": id,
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
		"decoded_g": _basenames(
			Array(settled_stats.get("decoded_g", []))
		),
		"ready_g": _basenames(
			Array(settled_stats.get("ready_g", []))
		),
		"resident_g": _basenames(
			Array(settled_stats.get("resident_g", []))
		),
		"retiring_g": _basenames(
			Array(settled_stats.get("retiring_g", []))
		),
		"requested_count": Array(
			settled_stats.get("requested_g", [])
		).size(),
		"decoded_count": Array(
			settled_stats.get("decoded_g", [])
		).size(),
		"resident_count": Array(
			settled_stats.get("resident_g", [])
		).size(),
		"retiring_count": Array(
			settled_stats.get("retiring_g", [])
		).size(),
		"io_count": int(
			settled_stats.get("content_io_started_count", -1)
		),
		"decode_count": int(
			settled_stats.get("converter_invocation_count", -1)
		),
		"staging_high_water_lease_count": int(
			settled_stats.get(
				"staging_high_water_lease_count",
				-1
			)
		),
		"transition_selected_set_lease_count": int(
			settled_stats.get(
				"transition_selected_set_lease_count",
				-1
			)
		),
		"page_count": int(
			settled_residency.get("page_count", -1)
		),
		"failed_tiles": int(
			settled_stats.get("failed_tiles", -1)
		),
		"budget_denials": int(
			settled_stats.get("budget_denials", -1)
		),
		"request_budget_denials": int(
			settled_stats.get("request_budget_denials", -1)
		),
		"decode_budget_denials": int(
			settled_stats.get("decode_budget_denials", -1)
		),
	}
	return sample


func _observe_frame(
	stats: Dictionary,
	residency: Dictionary,
	failures: Array[String]
) -> void:
	_frames_observed += 1
	if int(_tileset.call("get_streaming_state")) == 4:
		_fail_once(failures, "tileset entered FAILED during stress")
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
		var values := _basenames(Array(stats.get(key, [])))
		for uri: String in values:
			if uri not in _approved_uris:
				_attribution_violation_count += 1
				_fail_once(
					failures,
					"unapproved URI entered " + key + ": " + uri
				)
	var selected := _basenames(Array(stats.get("selected_g", [])))
	var requested := _basenames(Array(stats.get("requested_g", [])))
	var eligible := _basenames(Array(stats.get("eligible_g", [])))
	for uri: String in requested:
		if uri not in eligible:
			_attribution_violation_count += 1
			_fail_once(failures, "requested content was not Cesium eligible")

	for value in Array(stats.get("content_events", [])):
		var event := Dictionary(value)
		var uri := String(event.get("source_uri", "")).get_file()
		if uri not in _approved_uris:
			_attribution_violation_count += 1
			_fail_once(failures, "content event has an unapproved URI")
		if (
			int(event.get("source_io_count", 0)) > 1
			or int(event.get("converter_decode_count", 0)) > 1
			or int(event.get("load_prepare_count", 0)) > 1
			or int(event.get("main_prepare_count", 0)) > 1
			or int(event.get("upload_count", 0)) > 1
			or bool(event.get("failed", false))
			or bool(event.get("cancelled", false))
			or bool(event.get("stale_completion_suppressed", false))
		):
			_fail_once(failures, "content event violated one-owner lifecycle")

	var simultaneous_loads := int(
		stats.get("configured_simultaneous_tile_loads", 8)
	)
	_check_bound(
		"selected set",
		selected.size(),
		MAX_SELECTED_CONTENT,
		failures
	)
	_check_bound(
		"prefetch set",
		Array(stats.get("prefetch_g", [])).size(),
		MAX_LIVE_CONTENT,
		failures
	)
	_check_bound(
		"eligible set",
		eligible.size(),
		MAX_LIVE_CONTENT,
		failures
	)
	_check_bound(
		"requested set",
		requested.size(),
		simultaneous_loads,
		failures
	)
	_check_bound(
		"request concurrency",
		int(stats.get("request_concurrency_current", 0)),
		simultaneous_loads,
		failures
	)
	_check_bound(
		"active lifecycle tiles",
		int(stats.get("loading_tiles", 0)),
		MAX_SELECTED_CONTENT,
		failures
	)
	_check_bound(
		"Cesium worker queue",
		int(stats.get("cesium_worker_tile_load_queue", 0)),
		MAX_SELECTED_CONTENT,
		failures
	)
	_check_bound(
		"Cesium main queue",
		int(stats.get("cesium_main_tile_load_queue", 0)),
		MAX_SELECTED_CONTENT,
		failures
	)
	for key: String in [
		"decoded_g",
		"ready_g",
		"resident_g",
		"retiring_g",
	]:
		_check_bound(
			key,
			Array(stats.get(key, [])).size(),
			MAX_LIVE_CONTENT,
			failures
		)
	_check_bound(
		"renderer resources",
		int(stats.get("live_renderer_resources", 0)),
		MAX_LIVE_CONTENT,
		failures
	)
	_check_bound(
		"renderer pages",
		int(residency.get("page_count", 0)),
		MAX_RENDERER_PAGES,
		failures
	)
	var native := Dictionary(residency.get("native_snapshot", {}))
	_check_bound(
		"native pages",
		int(native.get("page_count", 0)),
		MAX_RENDERER_PAGES,
		failures
	)
	_check_bound(
		"logical staging high-water leases",
		int(stats.get("staging_high_water_lease_count", 0)),
		1,
		failures
	)
	_check_bound(
		"selected-set transition leases",
		int(stats.get("transition_selected_set_lease_count", 0)),
		1,
		failures
	)
	_check_budget(
		stats,
		"cpu_bytes",
		"configured_world_decoded_bytes",
		failures
	)
	_check_budget(
		stats,
		"gpu_bytes",
		"configured_device_gpu_bytes",
		failures
	)
	_check_budget(
		stats,
		"staging_bytes",
		"configured_device_staging_bytes",
		failures
	)
	_check_budget(
		stats,
		"transition_bytes",
		"configured_world_transition_bytes",
		failures
	)
	for key: String in [
		"manager_selected_set_failures",
		"predecode_profile_rejections",
		"duplicate_content_request_count",
		"mesh_cache_builds",
		"mesh_cache_hits",
		"mesh_cache_live_entries",
	]:
		if int(stats.get(key, 0)) != 0:
			_fail_once(failures, "nonzero failure counter: " + key)
	if int(stats.get("content_io_started_count", 0)) > 35:
		_fail_once(failures, "content I/O count grew beyond 35")
	if int(stats.get("converter_invocation_count", 0)) > 35:
		_fail_once(failures, "converter count grew beyond 35")
	if bool(native.get("device_fatal", false)):
		_fail_once(failures, "native renderer entered device-fatal state")
	for key: String in [
		"transition_budget_rejection_count",
		"device_fatal_rejection_count",
		"rejected_completion_proofs",
		"stale_completion_callbacks",
	]:
		if int(native.get(key, 0)) != 0:
			_fail_once(failures, "nonzero native failure counter: " + key)
	for key: String in _warmup_counter_caps:
		if (
			int(stats.get(key, 0))
			> int(_warmup_counter_caps.get(key, 0))
		):
			_fail_once(
				failures,
				"post-warm-up counter exceeded frozen cap: " + key
			)
	_observe_transition_retirement_evidence(residency, failures)
	_update_maxima(stats, residency)


func _observe_transition_retirement_evidence(
	residency: Dictionary,
	failures: Array[String]
) -> void:
	var transition := Dictionary(residency.get("transition", {}))
	var candidates: Array[Dictionary] = [
		Dictionary(transition.get("current", {})),
		Dictionary(transition.get("last", {})),
	]
	var evidence: Dictionary = {}
	for candidate: Dictionary in candidates:
		var errors := Array(candidate.get("retirement_errors", []))
		if not errors.is_empty():
			_transition_retirement_error_count += errors.size()
			_fail_once(
				failures,
				"transition retirement submission returned an error"
			)
		var count := int(
			candidate.get("retirement_capacity_deferral_count", 0)
		)
		if count > 0 and not String(
			candidate.get("identity", "")
		).is_empty():
			evidence = candidate
			break
	if evidence.is_empty():
		return
	var identity := String(evidence.get("identity", ""))
	var count := int(
		evidence.get("retirement_capacity_deferral_count", 0)
	)
	if identity == _last_observed_capacity_identity:
		if count <= _last_observed_capacity_count:
			return
		_retirement_capacity_deferral_total += (
			count - _last_observed_capacity_count
		)
	else:
		_last_observed_capacity_identity = identity
		_last_observed_capacity_count = 0
		_retirement_capacity_transition_count += 1
		_retirement_capacity_deferral_total += count
	_last_observed_capacity_count = count
	_retirement_capacity_max_per_transition = maxi(
		_retirement_capacity_max_per_transition,
		count
	)
	_recent_retirement_capacity_deferrals.push_back({
		"transition_identity": identity,
		"stage": String(evidence.get("stage", "")),
		"deferral_count": count,
		"last_deferral": Dictionary(
			evidence.get("last_retirement_capacity_deferral", {})
		).duplicate(true),
	})
	if _recent_retirement_capacity_deferrals.size() > MAX_SAMPLE_HISTORY:
		_recent_retirement_capacity_deferrals.pop_front()


func _check_bound(
	label: String,
	value: int,
	limit: int,
	failures: Array[String]
) -> void:
	if limit <= 0 or value <= limit:
		return
	_bound_violation_count += 1
	_fail_once(
		failures,
		"%s exceeded bound: %d > %d" % [label, value, limit]
	)


func _check_budget(
	stats: Dictionary,
	value_key: String,
	limit_key: String,
	failures: Array[String]
) -> void:
	var value := int(stats.get(value_key, 0))
	var limit := int(stats.get(limit_key, 0))
	if limit > 0 and value > limit:
		_bound_violation_count += 1
		_fail_once(
			failures,
			"%s exceeded %s: %d > %d"
			% [value_key, limit_key, value, limit]
		)


func _settled_work_is_empty(
	stats: Dictionary,
	residency: Dictionary
) -> bool:
	if not _dwell_work_is_empty(stats, residency):
		return false
	return (
		int(stats.get("cesium_worker_tile_load_queue", -1)) == 0
		and int(stats.get("cesium_main_tile_load_queue", -1)) == 0
	)


func _dwell_work_is_empty(
	stats: Dictionary,
	residency: Dictionary
) -> bool:
	for key: String in [
		"loading_tiles",
		"work_active_worker",
		"work_active_main",
		"work_active_render",
		"work_active_device",
		"reserved_content_tickets",
		"pending_render_retirements",
		"pending_predecode_budget_leases",
	]:
		if int(stats.get(key, -1)) != 0:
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
	if not Array(stats.get("retiring_g", [])).is_empty():
		return false
	if (
		int(residency.get("uploading_page_count", -1)) != 0
		or int(residency.get("retiring_page_count", -1)) != 0
	):
		return false
	var transition := Dictionary(residency.get("transition", {}))
	if bool(transition.get("active", false)):
		return false
	var native := Dictionary(residency.get("native_snapshot", {}))
	for key: String in [
		"physical_retiring_page_count",
		"pending_upload_slice_count",
		"pending_completion_proofs",
		"pending_readiness",
		"upload_binding_count",
		"queued_publications",
		"queued_retirements",
		"active_transition_count",
		"test_held_completion_proofs",
	]:
		if int(native.get(key, -1)) != 0:
			return false
	return not bool(native.get("transition_active", false))


func _settlement_diagnostics(
	stats: Dictionary,
	residency: Dictionary
) -> Dictionary:
	var native := Dictionary(residency.get("native_snapshot", {}))
	var transition := Dictionary(residency.get("transition", {}))
	var current_transition := Dictionary(
		transition.get("current", {})
	)
	var compact_pages: Array[Dictionary] = []
	for value in Array(residency.get("page_table", [])):
		var page := Dictionary(value)
		compact_pages.push_back({
			"page_id": int(page.get("page_id", -1)),
			"content_identity": String(
				page.get("content_identity", "")
			),
			"state": String(page.get("state", "")),
			"buffer_valid": bool(page.get("buffer_valid", false)),
		})
	return {
		"sets": {
			"selected": Array(stats.get("selected_g", [])).size(),
			"prefetch": Array(stats.get("prefetch_g", [])).size(),
			"eligible": Array(stats.get("eligible_g", [])).size(),
			"requested": Array(stats.get("requested_g", [])).size(),
			"decoded": Array(stats.get("decoded_g", [])).size(),
			"ready": Array(stats.get("ready_g", [])).size(),
			"resident": Array(stats.get("resident_g", [])).size(),
			"retiring": Array(stats.get("retiring_g", [])).size(),
		},
		"io": int(stats.get("content_io_started_count", -1)),
		"decode": int(stats.get("converter_invocation_count", -1)),
		"failed_tiles": int(stats.get("failed_tiles", -1)),
		"budget_denials": int(stats.get("budget_denials", -1)),
		"request_budget_denials": int(
			stats.get("request_budget_denials", -1)
		),
		"decode_budget_denials": int(
			stats.get("decode_budget_denials", -1)
		),
		"loading_tiles": int(stats.get("loading_tiles", -1)),
		"work": [
			int(stats.get("work_active_worker", -1)),
			int(stats.get("work_active_main", -1)),
			int(stats.get("work_active_render", -1)),
			int(stats.get("work_active_device", -1)),
		],
		"tickets": [
			int(stats.get("reserved_content_tickets", -1)),
			int(stats.get("bound_content_tickets", -1)),
		],
		"cesium_queues": [
			int(stats.get("cesium_worker_tile_load_queue", -1)),
			int(stats.get("cesium_main_tile_load_queue", -1)),
		],
		"pending_render_retirements": int(
			stats.get("pending_render_retirements", -1)
		),
		"pending_predecode_budget_leases": int(
			stats.get("pending_predecode_budget_leases", -1)
		),
		"page_counts": [
			int(residency.get("page_count", -1)),
			int(residency.get("uploading_page_count", -1)),
			int(residency.get("retiring_page_count", -1)),
		],
		"transition_active": bool(transition.get("active", false)),
		"native_pending": [
			int(native.get("physical_retiring_page_count", -1)),
			int(native.get("pending_upload_slice_count", -1)),
			int(native.get("pending_completion_proofs", -1)),
			int(native.get("pending_readiness", -1)),
			int(native.get("upload_binding_count", -1)),
			int(native.get("queued_publications", -1)),
			int(native.get("queued_retirements", -1)),
			int(native.get("active_transition_count", -1)),
			int(native.get("test_held_completion_proofs", -1)),
		],
		"native_transition_active": bool(
			native.get("transition_active", false)
		),
		"current_transition": {
			"identity": String(
				current_transition.get("identity", "")
			),
			"stage": String(current_transition.get("stage", "")),
			"outgoing_page_ids": Dictionary(
				current_transition.get("outgoing_page_ids", {})
			).keys(),
			"incoming_page_ids": Dictionary(
				current_transition.get("incoming_page_ids", {})
			).keys(),
			"retirement_keys": Dictionary(
				current_transition.get("retirement_keys", {})
			).keys(),
			"retirement_errors": Array(
				current_transition.get("retirement_errors", [])
			).duplicate(true),
		},
		"page_table": compact_pages,
	}


func _warmup_terminal_settled(
	stats: Dictionary,
	residency: Dictionary,
	expected_io: int,
	expected: Array[String]
) -> bool:
	if (
		int(stats.get("content_io_started_count", -1)) != expected_io
		or int(stats.get("successful_content_io_count", -1))
			!= expected_io
		or int(stats.get("converter_invocation_count", -1)) <= 0
		or int(stats.get("converter_invocation_count", -1))
			!= int(stats.get("converter_success_count", -2))
		or int(stats.get("duplicate_content_request_count", -1)) != 0
		or not _settled_work_is_empty(stats, residency)
	):
		return false
	var selected := _basenames(Array(stats.get("selected_g", [])))
	if (
		selected != expected
		or selected != _basenames(Array(stats.get("eligible_g", [])))
		or selected != _basenames(Array(stats.get("decoded_g", [])))
		or selected != _basenames(Array(stats.get("ready_g", [])))
		or selected != _basenames(Array(stats.get("resident_g", [])))
		or not Array(stats.get("prefetch_g", [])).is_empty()
	):
		return false
	return _current_events_ready(
		Array(stats.get("content_events", [])),
		selected
	)


func _warmup_near_dwell_complete(
	stats: Dictionary,
	residency: Dictionary,
	expected: Array[String]
) -> bool:
	if (
		int(stats.get("content_io_started_count", -1)) != 35
		or int(stats.get("successful_content_io_count", -1)) != 35
		or int(stats.get("converter_invocation_count", -1)) != 35
		or int(stats.get("converter_invocation_count", -1))
			!= int(stats.get("converter_success_count", -2))
		or int(stats.get("duplicate_content_request_count", -1)) != 0
		or not Array(stats.get("requested_g", [])).is_empty()
		or not _dwell_work_is_empty(stats, residency)
	):
		return false
	var selected := _basenames(Array(stats.get("selected_g", [])))
	return (
		selected == expected
		and selected == _basenames(Array(stats.get("eligible_g", [])))
		and selected == _basenames(Array(stats.get("decoded_g", [])))
		and selected == _basenames(Array(stats.get("ready_g", [])))
		and selected == _basenames(Array(stats.get("resident_g", [])))
		and Array(stats.get("prefetch_g", [])).is_empty()
		and Array(stats.get("retiring_g", [])).is_empty()
		and _current_events_ready(
			Array(stats.get("content_events", [])),
			selected
		)
	)


func _stress_dwell_complete(
	stats: Dictionary,
	residency: Dictionary,
	expected: Array[String]
) -> bool:
	var selected := _basenames(Array(stats.get("selected_g", [])))
	return (
		int(stats.get("content_io_started_count", -1))
			== _stress_io_count
		and int(stats.get("successful_content_io_count", -1))
			== _stress_io_count
		and int(stats.get("converter_invocation_count", -1))
			== _stress_decode_count
		and int(stats.get("converter_success_count", -1))
			== _stress_decode_count
		and int(stats.get("duplicate_content_request_count", -1)) == 0
		and Array(stats.get("requested_g", [])).is_empty()
		and selected == expected
		and selected == _basenames(Array(stats.get("eligible_g", [])))
		and selected == _basenames(Array(stats.get("decoded_g", [])))
		and selected == _basenames(Array(stats.get("ready_g", [])))
		and selected == _basenames(Array(stats.get("resident_g", [])))
		and Array(stats.get("prefetch_g", [])).is_empty()
		and Array(stats.get("retiring_g", [])).is_empty()
		and _dwell_work_is_empty(stats, residency)
	)


func _profile_settled(
	stats: Dictionary,
	residency: Dictionary,
	profile: Dictionary
) -> bool:
	if profile.is_empty() or not _settled_work_is_empty(stats, residency):
		return false
	for key: String in [
		"selected_g",
		"prefetch_g",
		"eligible_g",
		"decoded_g",
		"ready_g",
		"resident_g",
		"retiring_g",
	]:
		if (
			_basenames(Array(stats.get(key, [])))
			!= _string_array(profile.get(key, []))
		):
			return false
	return (
		Array(stats.get("requested_g", [])).is_empty()
		and int(stats.get("content_io_started_count", -1))
			== _stress_io_count
		and int(stats.get("successful_content_io_count", -1))
			== _stress_io_count
		and int(stats.get("converter_invocation_count", -1))
			== _stress_decode_count
		and int(stats.get("converter_success_count", -1))
			== _stress_decode_count
		and int(stats.get("duplicate_content_request_count", -1)) == 0
		and int(stats.get("failed_tiles", -1))
			== int(profile.get("failed_tiles", -2))
		and int(stats.get("budget_denials", -1))
			== int(profile.get("budget_denials", -2))
		and int(stats.get("request_budget_denials", -1))
			== int(profile.get("request_budget_denials", -2))
		and int(stats.get("decode_budget_denials", -1))
			== int(profile.get("decode_budget_denials", -2))
	)


func _endpoint_vector(
	stats: Dictionary,
	residency: Dictionary
) -> Dictionary:
	var native := Dictionary(residency.get("native_snapshot", {}))
	var valid_buffer_count := 0
	for value in Array(residency.get("page_table", [])):
		if bool(Dictionary(value).get("buffer_valid", false)):
			valid_buffer_count += 1
	var native_live_tasks := 0
	for key: String in [
		"pending_upload_slice_count",
		"pending_completion_proofs",
		"pending_readiness",
		"upload_binding_count",
		"queued_publications",
		"queued_retirements",
		"active_transition_count",
		"test_held_completion_proofs",
	]:
		native_live_tasks += int(native.get(key, 0))
	return {
		"selected_g": _basenames(Array(stats.get("selected_g", []))),
		"requested_count": Array(
			stats.get("requested_g", [])
		).size(),
		"decoded_count": Array(stats.get("decoded_g", [])).size(),
		"ready_count": Array(stats.get("ready_g", [])).size(),
		"resident_count": Array(stats.get("resident_g", [])).size(),
		"retiring_count": Array(stats.get("retiring_g", [])).size(),
		"loading_tiles": int(stats.get("loading_tiles", -1)),
		"live_renderer_resources": int(
			stats.get("live_renderer_resources", -1)
		),
		"pending_render_retirements": int(
			stats.get("pending_render_retirements", -1)
		),
		"bound_content_tickets": int(
			stats.get("bound_content_tickets", -1)
		),
		"failed_tiles": int(stats.get("failed_tiles", -1)),
		"budget_denials": int(stats.get("budget_denials", -1)),
		"request_budget_denials": int(
			stats.get("request_budget_denials", -1)
		),
		"decode_budget_denials": int(
			stats.get("decode_budget_denials", -1)
		),
		"cesium_worker_tile_load_queue": int(
			stats.get("cesium_worker_tile_load_queue", -1)
		),
		"cesium_main_tile_load_queue": int(
			stats.get("cesium_main_tile_load_queue", -1)
		),
		"cpu_bytes": int(stats.get("cpu_bytes", -1)),
		"gpu_bytes": int(stats.get("gpu_bytes", -1)),
		"staging_bytes": int(stats.get("staging_bytes", -1)),
		"transition_bytes": int(stats.get("transition_bytes", -1)),
		"staging_high_water_lease_count": int(
			stats.get("staging_high_water_lease_count", -1)
		),
		"staging_high_water_lease_segment_count": int(
			stats.get(
				"staging_high_water_lease_segment_count",
				-1
			)
		),
		"transition_selected_set_lease_count": int(
			stats.get("transition_selected_set_lease_count", -1)
		),
		"transition_selected_set_generation": int(
			stats.get("transition_selected_set_generation", -1)
		),
		"pending_retirement_bytes": int(
			stats.get("pending_retirement_bytes", -1)
		),
		"page_count": int(residency.get("page_count", -1)),
		"ready_page_count": int(
			residency.get("ready_page_count", -1)
		),
		"retiring_page_count": int(
			residency.get("retiring_page_count", -1)
		),
		"resident_bytes": int(residency.get("resident_bytes", -1)),
		"resident_class_bytes": int(
			residency.get("resident_class_bytes", -1)
		),
		"valid_buffer_rid_proxy_count": valid_buffer_count,
		"native_page_count": int(native.get("page_count", -1)),
		"native_physical_resident_page_count": int(
			native.get("physical_resident_page_count", -1)
		),
		"native_physical_retiring_page_count": int(
			native.get("physical_retiring_page_count", -1)
		),
		"native_staging_committed_bytes": int(
			native.get("staging_committed_bytes", -1)
		),
		"native_live_task_count": native_live_tasks,
	}


func _update_maxima(stats: Dictionary, residency: Dictionary) -> void:
	var native := Dictionary(residency.get("native_snapshot", {}))
	var values := {
		"selected": Array(stats.get("selected_g", [])).size(),
		"requested": Array(stats.get("requested_g", [])).size(),
		"decoded": Array(stats.get("decoded_g", [])).size(),
		"ready": Array(stats.get("ready_g", [])).size(),
		"resident": Array(stats.get("resident_g", [])).size(),
		"retiring": Array(stats.get("retiring_g", [])).size(),
		"active_loads": int(stats.get("loading_tiles", 0)),
		"failed_tiles": int(stats.get("failed_tiles", 0)),
		"budget_denials": int(stats.get("budget_denials", 0)),
		"request_budget_denials": int(
			stats.get("request_budget_denials", 0)
		),
		"decode_budget_denials": int(
			stats.get("decode_budget_denials", 0)
		),
		"cesium_worker_queue": int(
			stats.get("cesium_worker_tile_load_queue", 0)
		),
		"cesium_main_queue": int(
			stats.get("cesium_main_tile_load_queue", 0)
		),
		"renderer_resources": int(
			stats.get("live_renderer_resources", 0)
		),
		"cpu_bytes": int(stats.get("cpu_bytes", 0)),
		"gpu_bytes": int(stats.get("gpu_bytes", 0)),
		"staging_bytes": int(stats.get("staging_bytes", 0)),
		"transition_bytes": int(stats.get("transition_bytes", 0)),
		"staging_high_water_lease_count": int(
			stats.get("staging_high_water_lease_count", 0)
		),
		"staging_high_water_lease_segment_count": int(
			stats.get(
				"staging_high_water_lease_segment_count",
				0
			)
		),
		"transition_selected_set_lease_count": int(
			stats.get("transition_selected_set_lease_count", 0)
		),
		"page_count": int(residency.get("page_count", 0)),
		"retiring_page_count": int(
			residency.get("retiring_page_count", 0)
		),
		"native_page_count": int(native.get("page_count", 0)),
		"native_pending_completion_proofs": int(
			native.get("pending_completion_proofs", 0)
		),
		"native_pending_upload_slices": int(
			native.get("pending_upload_slice_count", 0)
		),
		"native_completion_liveness_markers_scheduled": int(
			native.get(
				"completion_liveness_markers_scheduled",
				0
			)
		),
		"native_completion_proofs_superseded": int(
			native.get("completion_proofs_superseded", 0)
		),
		"native_test_completion_callback_drop_count": int(
			native.get(
				"test_completion_callback_drop_count",
				0
			)
		),
	}
	for key: String in values:
		_maxima[key] = maxi(
			int(_maxima.get(key, 0)),
			int(values[key])
		)


func _append_recent_sample(sample: Dictionary) -> void:
	_recent_samples.push_back(sample)
	if _recent_samples.size() > MAX_SAMPLE_HISTORY:
		_recent_samples.pop_front()


func _fail_once(failures: Array[String], message: String) -> void:
	if message not in failures:
		failures.push_back(message)


func _residency_snapshot() -> Dictionary:
	var manager = GaussianRenderManagerScript.get_instance()
	return (
		manager.get_residency_snapshot()
		if manager != null
		else {}
	)


func _unload_stress(
	report: Dictionary,
	failures: Array[String]
) -> void:
	var accepted := bool(_tileset.call("unload"))
	var frames := 0
	var residency: Dictionary = {}
	while frames < MAX_UNLOAD_FRAMES:
		await get_tree().process_frame
		frames += 1
		residency = _residency_snapshot()
		var native := Dictionary(residency.get("native_snapshot", {}))
		if (
			int(_tileset.call("get_streaming_state")) == 0
			and (
				residency.is_empty()
				or (
					int(residency.get("page_count", -1)) == 0
					and int(
						residency.get("retiring_page_count", -1)
					) == 0
					and int(native.get("page_count", -1)) == 0
					and int(
						native.get(
							"physical_retiring_page_count",
							-1
						)
					) == 0
					and int(
						native.get(
							"pending_completion_proofs",
							-1
						)
					) == 0
				)
			)
		):
			break
	var stats: Dictionary = _tileset.call("get_streaming_stats")
	var native := Dictionary(residency.get("native_snapshot", {}))
	report["unload"] = {
		"accepted": accepted,
		"frames": frames,
		"state": int(_tileset.call("get_streaming_state")),
		"resident_tiles": int(stats.get("resident_tiles", -1)),
		"loading_tiles": int(stats.get("loading_tiles", -1)),
		"cpu_bytes": int(stats.get("cpu_bytes", -1)),
		"gpu_bytes": int(stats.get("gpu_bytes", -1)),
		"staging_bytes": int(stats.get("staging_bytes", -1)),
		"transition_bytes": int(stats.get("transition_bytes", -1)),
		"staging_high_water_lease_count": int(
			stats.get("staging_high_water_lease_count", -1)
		),
		"staging_high_water_lease_segment_count": int(
			stats.get(
				"staging_high_water_lease_segment_count",
				-1
			)
		),
		"transition_selected_set_lease_count": int(
			stats.get("transition_selected_set_lease_count", -1)
		),
		"transition_selected_set_generation": int(
			stats.get("transition_selected_set_generation", -1)
		),
		"live_renderer_resources": int(
			stats.get("live_renderer_resources", -1)
		),
		"reserved_content_tickets": int(
			stats.get("reserved_content_tickets", -1)
		),
		"bound_content_tickets": int(
			stats.get("bound_content_tickets", -1)
		),
		"page_count": int(residency.get("page_count", 0)),
		"retiring_page_count": int(
			residency.get("retiring_page_count", 0)
		),
		"native_page_count": int(native.get("page_count", 0)),
		"native_retiring_page_count": int(
			native.get("physical_retiring_page_count", 0)
		),
		"native_pending_completion_proofs": int(
			native.get("pending_completion_proofs", 0)
		),
		"native_completion_liveness_markers_scheduled": int(
			native.get(
				"completion_liveness_markers_scheduled",
				0
			)
		),
		"native_completion_proofs_superseded": int(
			native.get("completion_proofs_superseded", 0)
		),
		"native_test_completion_callback_drop_remaining": int(
			native.get(
				"test_completion_callback_drop_remaining",
				0
			)
		),
		"native_test_completion_callback_drop_count": int(
			native.get(
				"test_completion_callback_drop_count",
				0
			)
		),
	}
	if not accepted or int(_tileset.call("get_streaming_state")) != 0:
		_fail_once(failures, "stress unload did not reach UNLOADED")
	for key: String in [
		"resident_tiles",
		"loading_tiles",
		"cpu_bytes",
		"gpu_bytes",
		"staging_bytes",
		"transition_bytes",
		"staging_high_water_lease_count",
		"staging_high_water_lease_segment_count",
		"transition_selected_set_lease_count",
		"transition_selected_set_generation",
		"live_renderer_resources",
		"reserved_content_tickets",
		"bound_content_tickets",
		"page_count",
		"retiring_page_count",
		"native_page_count",
		"native_retiring_page_count",
		"native_pending_completion_proofs",
		"native_test_completion_callback_drop_remaining",
	]:
		if int((report["unload"] as Dictionary).get(key, -1)) != 0:
			_fail_once(failures, "stress unload did not drain " + key)
	await _finish(report, failures)


func _configure_completion_callback_drop(
	callback_count: int
) -> Dictionary:
	if _render_test_operation_pending:
		return {
			"accepted": false,
			"status": "RENDER_OPERATION_ALREADY_PENDING",
		}
	_render_test_operation_pending = true
	_render_test_operation_result = {}
	RenderingServer.call_on_render_thread(
		_run_completion_callback_drop_configuration.bind(
			callback_count
		)
	)
	var wait_frames := 0
	while _render_test_operation_pending and wait_frames < 600:
		await get_tree().process_frame
		wait_frames += 1
	if _render_test_operation_pending:
		_render_test_operation_pending = false
		return {
			"accepted": false,
			"status": "RENDER_OPERATION_TIMEOUT",
		}
	return _render_test_operation_result.duplicate(true)


func _run_completion_callback_drop_configuration(
	callback_count: int
) -> void:
	var result := {
		"accepted": false,
		"status": "NATIVE_RUNTIME_MISSING",
	}
	if Engine.has_singleton(&"GDSpatialGaussianRuntimeInternal"):
		var runtime = Engine.get_singleton(
			&"GDSpatialGaussianRuntimeInternal"
		)
		result = runtime.call(
			&"configure_completion_callback_drop_for_test",
			callback_count
		)
	call_deferred(
		"_complete_completion_callback_drop_configuration",
		result
	)


func _complete_completion_callback_drop_configuration(
	result: Dictionary
) -> void:
	_render_test_operation_result = result.duplicate(true)
	_render_test_operation_pending = false
