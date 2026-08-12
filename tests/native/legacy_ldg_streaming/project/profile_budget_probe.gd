extends "res://budget_cap_probe.gd"

const PROFILE_TOTAL_BYTES := 1_073_741_824
const PROFILE_RESIDENT_BYTES := 134_217_728
const PROFILE_STAGING_BYTES := 67_108_864
const PROFILE_UPLOAD_FRAME_BYTES := 16_777_216
const PROFILE_WORKSPACE_BYTES := 268_435_456
const PROFILE_TRANSITION_BYTES := 536_870_912
const PROFILE_QUARANTINE_BYTES := 134_217_728
const PROFILE_MAXIMUM_PAGE_BYTES := 67_108_864
const PROFILE_DECODED_BYTES := 536_870_912
const PROFILE_CESIUM_CACHE_BYTES := 536_870_912
const PROFILE_MAXIMUM_ACTIVE_VIEWS := 2
const PROFILE_MAXIMUM_PENDING_UPLOADS := 8
const PROFILE_MAXIMUM_SIMULTANEOUS_LOADS := 8


func _ready() -> void:
	call_deferred("_run_profile_budget")


func _run_profile_budget() -> void:
	var failures: Array[String] = []
	var report := {
		"schema": "gdspatial-gaussian-profile-budget-lifetime-v1",
		"source_uri": SOURCE_URI,
		"runtime_process_id": OS.get_process_id(),
		"runtime_run_id": OS.get_environment(
			"GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID"
		),
		"gaussian_streaming_profile_mode": OS.get_environment(
			"GDSPATIAL_TEST_GAUSSIAN_STREAMING_PROFILE_MODE"
		),
		"rendering_driver":
			RenderingServer.get_current_rendering_driver_name(),
		"rendering_method":
			RenderingServer.get_current_rendering_method(),
		"resolved_profile": {},
		"root_baseline": {},
		"far": {},
		"low_budget_rollback": {},
		"observed": _empty_observed(),
		"unload": {},
		"failures": failures,
		"passed": false,
	}
	if not _create_scene(failures):
		await _finish(report, failures)
		return

	_tileset = ClassDB.instantiate("GDSpatialTileset3D")
	_tileset.name = "GaussianProfileBudgetLifetimeTileset"
	add_child(_tileset)
	_tileset.set("source_uri", SOURCE_URI)
	_tileset.set("georeference_path", NodePath("../Georeference"))
	var profile: Resource = ClassDB.instantiate(
		"GDSpatialGaussianStreamingProfile"
	)
	if profile == null:
		failures.push_back(
			"Gaussian streaming profile ClassDB class is missing"
		)
		await _finish(report, failures)
		return
	_configure_low_budget_profile(profile)
	_tileset.set("gaussian_streaming_profile", profile)
	if not bool(_tileset.call("request_load")):
		failures.push_back(
			"explicit low-budget request_load rejected: %s"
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
	var resolved: Dictionary = root_stats.get(
		"gaussian_streaming_profile",
		{}
	)
	report["resolved_profile"] = resolved.duplicate(true)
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
	_validate_resolved_profile(resolved, failures)
	if (
		not bool(_tileset.call("is_root_ready"))
		or bool(_tileset.call("is_first_content_ready"))
		or Array(root_stats.get("approved_content", [])).size() != 39
		or int(root_stats.get("content_io_started_count", -1)) != 0
		or int(root_stats.get("converter_invocation_count", -1)) != 0
	):
		failures.push_back(
			"explicit profile violated lazy root metadata readiness"
		)
	if not failures.is_empty() or not _register_view(failures):
		await _unload_and_finish(report, failures)
		return

	_camera.global_position = Vector3(TRACE_KEYFRAMES[0]["position"])
	_camera.look_at(CAMERA_TARGET, Vector3.UP)
	_camera.force_update_transform()
	var observed: Dictionary = report["observed"]
	var far_result := await _wait_for_far(observed)
	var far_stats: Dictionary = far_result.get("stats", {})
	var far_residency := _manager_residency()
	var far_sources := _committed_sources(
		far_residency,
		Array(far_stats.get("content_events", []))
	)
	report["far"] = {
		"frames": int(far_result.get("frames", 0)),
		"settled": bool(far_result.get("settled", false)),
		"committed_sources": far_sources,
		"stats": _bounded_budget_stats(far_stats),
		"residency": _bounded_budget_residency(far_residency),
		"attribution": _physical_attribution(
			far_stats,
			far_residency
		),
	}
	if (
		not bool(far_result.get("settled", false))
		or far_sources != FAR_URIS
	):
		failures.push_back(
			"low-budget profile did not first settle the FAR ancestor"
		)
	_validate_settled_phase_zero("far", far_stats, far_residency, failures)
	_validate_physical_attribution(
		"far",
		far_stats,
		far_residency,
		failures
	)
	if not failures.is_empty():
		await _unload_and_finish(report, failures)
		return

	var forced := await _force_refinement_cap(
		"profile_low_resident",
		observed
	)
	report["low_budget_rollback"] = forced
	_validate_low_budget_rollback(forced, observed, failures)
	report["observed"] = observed
	await _unload_and_finish(report, failures)


func _configure_low_budget_profile(profile: Resource) -> void:
	var profile_mode := OS.get_environment(
		"GDSPATIAL_TEST_GAUSSIAN_STREAMING_PROFILE_MODE"
	)
	var hole_tolerant_v2 := profile_mode == "manual_v2"
	profile.set("resource_mode", 1)
	profile.set("maximum_screen_space_error", 16.0)
	profile.set("preload_ancestors", false)
	profile.set("preload_siblings", false)
	profile.set("forbid_holes", not hole_tolerant_v2)
	if hole_tolerant_v2:
		profile.set("publication_policy", 1)
	profile.set("total_device_budget_bytes", PROFILE_TOTAL_BYTES)
	profile.set("resident_bytes", PROFILE_RESIDENT_BYTES)
	profile.set("staging_bytes", PROFILE_STAGING_BYTES)
	profile.set("upload_bytes_per_frame", PROFILE_UPLOAD_FRAME_BYTES)
	profile.set(
		"sort_workspace_bytes_per_view",
		PROFILE_WORKSPACE_BYTES
	)
	profile.set(
		"transition_reserve_limit_bytes",
		PROFILE_TRANSITION_BYTES
	)
	profile.set("quarantine_bytes", PROFILE_QUARANTINE_BYTES)
	profile.set("maximum_page_bytes", PROFILE_MAXIMUM_PAGE_BYTES)
	profile.set(
		"maximum_active_views",
		PROFILE_MAXIMUM_ACTIVE_VIEWS
	)
	profile.set(
		"maximum_pending_uploads",
		PROFILE_MAXIMUM_PENDING_UPLOADS
	)
	profile.set("decoded_cpu_bytes", PROFILE_DECODED_BYTES)
	profile.set(
		"cesium_maximum_cached_bytes",
		PROFILE_CESIUM_CACHE_BYTES
	)
	profile.set(
		"maximum_simultaneous_tile_loads",
		PROFILE_MAXIMUM_SIMULTANEOUS_LOADS
	)


func _validate_resolved_profile(
	resolved: Dictionary,
	failures: Array[String]
) -> void:
	var profile_mode := OS.get_environment(
		"GDSPATIAL_TEST_GAUSSIAN_STREAMING_PROFILE_MODE"
	)
	var expect_v2 := profile_mode == "manual_v2"
	var expected_identity := (
		"gdspatial.gaussian.streaming_profile.v2"
		if expect_v2
		else "gdspatial.gaussian.streaming_profile.v1"
	)
	var budgets: Dictionary = resolved.get("budgets", {})
	var quality: Dictionary = resolved.get("quality", {})
	var v2_policy: Dictionary = resolved.get("v2_policy", {})
	var expected := {
		"total_device_budget_bytes": PROFILE_TOTAL_BYTES,
		"resident_bytes": PROFILE_RESIDENT_BYTES,
		"staging_bytes": PROFILE_STAGING_BYTES,
		"upload_bytes_per_frame": PROFILE_UPLOAD_FRAME_BYTES,
		"sort_workspace_bytes_per_view": PROFILE_WORKSPACE_BYTES,
		"transition_reserve_limit_bytes": PROFILE_TRANSITION_BYTES,
		"quarantine_bytes": PROFILE_QUARANTINE_BYTES,
		"maximum_page_bytes": PROFILE_MAXIMUM_PAGE_BYTES,
		"maximum_active_views": PROFILE_MAXIMUM_ACTIVE_VIEWS,
		"maximum_pending_uploads": PROFILE_MAXIMUM_PENDING_UPLOADS,
		"decoded_cpu_bytes": PROFILE_DECODED_BYTES,
		"cesium_maximum_cached_bytes": PROFILE_CESIUM_CACHE_BYTES,
		"maximum_simultaneous_tile_loads":
			PROFILE_MAXIMUM_SIMULTANEOUS_LOADS,
	}
	if (
		String(resolved.get("profile_identity", ""))
			!= expected_identity
		or String(resolved.get("resource_mode", "")) != "MANUAL"
		or not bool(resolved.get("resolved", false))
		or not String(
			resolved.get("fallback_or_failure_reason", "")
		).is_empty()
	):
		failures.push_back(
			"explicit low-budget profile identity/mode did not resolve"
		)
	if expect_v2:
		if (
			String(v2_policy.get("publication_policy", ""))
				!= "PARENT_COVERED_GROUPS"
			or bool(quality.get("forbid_holes", true))
			or not bool(
				v2_policy.get(
					"hole_tolerant_initial_publication",
					false
				)
			)
		):
			failures.push_back(
				"explicit v2 profile did not enable hole-tolerant "
				+ "PARENT_COVERED_GROUPS publication"
			)
	else:
		if (
			not bool(quality.get("forbid_holes", false))
			or bool(
				v2_policy.get(
					"hole_tolerant_initial_publication",
					false
				)
			)
		):
			failures.push_back(
				"explicit v1 profile did not preserve forbid_holes=true"
			)
	for key: String in expected:
		if int(budgets.get(key, -1)) != int(expected[key]):
			failures.push_back(
				"resolved profile mismatch %s=%s expected %s"
				% [key, budgets.get(key), expected[key]]
			)


func _validate_settled_phase_zero(
	label: String,
	stats: Dictionary,
	residency: Dictionary,
	failures: Array[String]
) -> void:
	var native: Dictionary = residency.get("native_snapshot", {})
	for key: String in [
		"staging_bytes",
		"transition_bytes",
		"pending_predecode_budget_leases",
		"staging_high_water_lease_count",
		"staging_high_water_lease_segment_count",
		"transition_selected_set_lease_count",
		"transition_selected_set_generation",
	]:
		if int(stats.get(key, -1)) != 0:
			failures.push_back(
				"%s did not return %s to zero"
				% [label, key]
			)
	for key: String in [
		"staging_committed_bytes",
		"active_transition_count",
		"pending_completion_proofs",
	]:
		if int(native.get(key, -1)) != 0:
			failures.push_back(
				"%s renderer did not return %s to zero"
				% [label, key]
			)
	var transition: Dictionary = residency.get("transition", {})
	if bool(transition.get("active", true)):
		failures.push_back(label + " retained an active renderer transition")


func _physical_attribution(
	stats: Dictionary,
	residency: Dictionary
) -> Dictionary:
	var native: Dictionary = residency.get("native_snapshot", {})
	return {
		"core_physical_gpu_bytes": int(stats.get("gpu_bytes", -1)),
		"renderer_physical_resident_bytes":
			int(native.get("physical_resident_bytes", -1)),
		"renderer_physical_retiring_bytes":
			int(native.get("physical_retiring_bytes", -1)),
		"renderer_size_class_active_bytes":
			int(native.get("active_bytes", -1)),
		"equal_single_physical_identity_charge":
			int(stats.get("gpu_bytes", -1))
				== int(native.get("physical_resident_bytes", -2)),
	}


func _validate_physical_attribution(
	label: String,
	stats: Dictionary,
	residency: Dictionary,
	failures: Array[String]
) -> void:
	var attribution := _physical_attribution(stats, residency)
	if (
		int(attribution["core_physical_gpu_bytes"]) <= 0
		or not bool(
			attribution["equal_single_physical_identity_charge"]
		)
		or int(attribution["renderer_physical_retiring_bytes"]) != 0
		or int(attribution["renderer_size_class_active_bytes"])
			< int(attribution["renderer_physical_resident_bytes"])
	):
		failures.push_back(
			"%s Core/DG-5B physical attribution is not one-to-one: %s"
			% [label, JSON.stringify(attribution)]
		)


func _validate_low_budget_rollback(
	forced: Dictionary,
	observed: Dictionary,
	failures: Array[String]
) -> void:
	var stats: Dictionary = forced.get("stats", {})
	var residency: Dictionary = forced.get("residency", {})
	var native: Dictionary = residency.get("native", {})
	var before_error: Dictionary = forced.get("error_before_dwell", {})
	var after_error: Dictionary = forced.get("error_after_dwell", {})
	if (
		not bool(forced.get("quiescent", false))
		or int(forced.get("parent_retained_frames", -1))
			!= FAILURE_DWELL_FRAMES
		or not bool(forced.get("counters_stable", false))
		or not bool(forced.get("error_stable", false))
		or String(before_error.get("code", "")) != "BUDGET_EXCEEDED"
		or String(after_error.get("code", "")) != "BUDGET_EXCEEDED"
		or int(stats.get("budget_denials", 0)) <= 0
		or int(stats.get("content_io_started_count", 39)) >= 39
		or int(stats.get("converter_invocation_count", 39)) >= 39
		or int(stats.get("pending_predecode_budget_leases", -1)) != 0
		or int(stats.get("staging_bytes", -1)) != 0
		or int(stats.get("transition_bytes", -1)) != 0
		or int(stats.get("staging_high_water_lease_count", -1)) != 0
		or int(stats.get("transition_selected_set_lease_count", -1)) != 0
		or int(native.get("staging_committed_bytes", -1)) != 0
		or int(native.get("active_transition_count", -1)) != 0
		or int(native.get("physical_retiring_bytes", -1)) != 0
	):
		failures.push_back(
			"explicit low-budget rollback was not stable and fully drained"
		)
	if (
		int(stats.get("gpu_bytes", -1))
			!= int(native.get("physical_resident_bytes", -2))
	):
		failures.push_back(
			"low-budget rollback double-counted physical resident bytes"
		)
	if (
		int(stats.get("core_physical_gpu_peak_bytes", -1))
			> PROFILE_RESIDENT_BYTES
		or int(stats.get("core_staging_peak_bytes", -1))
			> PROFILE_STAGING_BYTES
		or int(stats.get("core_decoded_cpu_peak_bytes", -1))
			> PROFILE_DECODED_BYTES
		or int(stats.get("core_transition_peak_bytes", -1))
			> PROFILE_TRANSITION_BYTES
		or int(native.get("active_bytes", -1))
			> PROFILE_RESIDENT_BYTES
	):
		failures.push_back(
			"explicit low-budget rollback exceeded a configured cap"
		)
	if (
		int(
			observed.get(
				"staging_high_water_lease_count_peak",
				0
			)
		) > 1
		or int(
			observed.get(
				"transition_selected_set_lease_count_peak",
				0
			)
		) > 1
	):
		failures.push_back(
			"explicit profile created more than one logical phase lease"
		)
