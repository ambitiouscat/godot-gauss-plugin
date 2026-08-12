extends "res://trace_probe.gd"

## Regression probe for reusing one tileset after unloading a v3 profile.
##
## The two loads intentionally use the same source and camera but different
## v3 interactive SSE values.  The second generation must negotiate a fresh
## profile with the process-wide Gaussian renderer and publish visible pages.

const FIRST_INTERACTIVE_SSE := 1024.0
const SECOND_INTERACTIVE_SSE := 256.0
const MAX_SECOND_READY_FRAMES := 3600
const MAX_RELOAD_UNLOAD_FRAMES := 1200
const MAX_RENDERER_BASELINE_FRAMES := 1200


func _ready() -> void:
	call_deferred("_run_reload_profile")


func _run_reload_profile() -> void:
	var failures: Array[String] = []
	var report := {
		"schema": "gdspatial-legacy-ldg-reload-profile-v1",
		"source_uri": SOURCE_URI,
		"runtime_process_id": OS.get_process_id(),
		"runtime_run_id": OS.get_environment(
			"GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID"
		),
		"profile_mode": OS.get_environment(
			"GDSPATIAL_TEST_GAUSSIAN_STREAMING_PROFILE_MODE"
		),
		"interactive_sse": {
			"first": FIRST_INTERACTIVE_SSE,
			"second": SECOND_INTERACTIVE_SSE,
		},
		"first_load": {},
		"first_unload": {},
		"second_load": {},
		"final_unload": {},
		"failures": failures,
		"passed": false,
	}
	if not _create_scene(failures):
		await _finish(report, failures)
		return

	_tileset = ClassDB.instantiate("GDSpatialTileset3D")
	_tileset.name = "LegacyLdgReloadProfileTileset"
	add_child(_tileset)
	_tileset.set("source_uri", SOURCE_URI)
	_tileset.set("georeference_path", NodePath("../Georeference"))
	if not ClassDB.class_exists("GDSpatialGaussianStreamingProfile"):
		failures.push_back(
			"Gaussian streaming profile ClassDB class is unavailable"
		)
		await _finish(report, failures)
		return

	var first_profile := _make_v3_profile(FIRST_INTERACTIVE_SSE)
	_tileset.set("gaussian_streaming_profile", first_profile)
	var first := await _load_generation(
		"first",
		first_profile,
		failures
	)
	report["first_load"] = first
	if not bool(first.get("content_ready", false)):
		failures.push_back(
			"first generation did not publish committed Gaussian content: %s"
			% JSON.stringify(first)
		)

	var first_unload := await _unload_generation("first", failures)

	# The view is explicitly unregistered after drain.  This isolates the
	# profile/lifecycle contract from a stale view lease and mirrors the native
	# lifecycle matrix's safe load ordering.
	if _view != null and bool(_view.call("is_registered")):
		if not bool(_view.call("unregister_view")):
			failures.push_back("first generation view unregister failed")
		await get_tree().process_frame
	await _await_renderer_baseline(first_unload, failures)
	report["first_unload"] = first_unload
	if not bool(first_unload.get("drained", false)):
		failures.push_back(
			"first generation did not drain before profile replacement: %s"
			% JSON.stringify(first_unload)
		)

	var second_profile := _make_v3_profile(SECOND_INTERACTIVE_SSE)
	_tileset.set("gaussian_streaming_profile", second_profile)
	var second := await _load_generation(
		"second",
		second_profile,
		failures
	)
	report["second_load"] = second
	if not bool(second.get("content_ready", false)):
		failures.push_back(
			"second generation did not republish committed Gaussian content: %s"
			% JSON.stringify(second)
		)
	if int(second.get("generation", 0)) <= int(first.get("generation", 0)):
		failures.push_back(
			"second generation did not advance beyond first generation"
		)

	var final_unload := await _unload_generation("final", failures)
	if _view != null and bool(_view.call("is_registered")):
		if not bool(_view.call("unregister_view")):
			failures.push_back("final view unregister failed")
		await get_tree().process_frame
	await _await_renderer_baseline(final_unload, failures)
	report["final_unload"] = final_unload
	if not bool(final_unload.get("drained", false)):
		failures.push_back(
			"final generation did not return to the renderer baseline: %s"
			% JSON.stringify(final_unload)
		)

	await _finish(report, failures)


func _load_generation(
	label: String,
	profile: Resource,
	failures: Array[String]
) -> Dictionary:
	var generation_before := int(_tileset.call("get_generation"))
	var result := {
		"label": label,
		"generation_before": generation_before,
		"generation": 0,
		"request_accepted": false,
		"root_frames": 0,
		"content_frames": 0,
		"content_ready": false,
		"requested_interactive_sse": float(
			profile.get("interactive_maximum_screen_space_error")
		),
		"resolved_interactive_sse": -1.0,
		"profile": {},
		"stats": {},
		"residency": {},
		"committed_view": {},
		"streaming_failed": false,
	}
	var accepted := bool(_tileset.call("request_load"))
	result["request_accepted"] = accepted
	result["generation"] = int(_tileset.call("get_generation"))
	if not accepted:
		failures.push_back(
			"%s request_load rejected: %s"
			% [label, JSON.stringify(_tileset.call("get_last_error"))]
		)
		return result

	var root_frames := 0
	while (
		root_frames < MAX_ROOT_FRAMES
		and not bool(_tileset.call("is_root_ready"))
		and int(_tileset.call("get_streaming_state")) != 4
	):
		await get_tree().process_frame
		root_frames += 1
	result["root_frames"] = root_frames
	var root_stats: Dictionary = _tileset.call("get_streaming_stats")
	if not bool(_tileset.call("is_root_ready")):
		failures.push_back(
			"%s root did not become ready: %s"
			% [label, JSON.stringify(_compact_stats(root_stats))]
		)
		return result

	if _view == null:
		if not _register_view(failures):
			return result
	elif not bool(_view.call("is_registered")):
		if not bool(_view.call("register_view")):
			failures.push_back(
				"%s view registration failed: %s"
				% [label, JSON.stringify(_view.call("get_last_error"))]
			)
			return result

	var content_frames := 0
	var stats: Dictionary = root_stats
	var residency: Dictionary = {}
	while content_frames < MAX_SECOND_READY_FRAMES:
		await get_tree().process_frame
		content_frames += 1
		stats = _tileset.call("get_streaming_stats")
		residency = _capture_residency_snapshot()
		if _streaming_failed(stats):
			break
		if _content_ready(stats, residency):
			break
	result["content_frames"] = content_frames
	result["content_ready"] = _content_ready(stats, residency)
	result["profile"] = Dictionary(
		stats.get("gaussian_streaming_profile", {})
	).duplicate(true)
	result["resolved_interactive_sse"] = _resolved_interactive_sse(
		Dictionary(result["profile"])
	)
	result["stats"] = _compact_stats(stats)
	result["residency"] = _compact_residency(residency)
	result["committed_view"] = _one_committed_view(residency)
	result["streaming_failed"] = _streaming_failed(stats)
	if not is_equal_approx(
		float(result["resolved_interactive_sse"]),
		float(result["requested_interactive_sse"])
	):
		failures.push_back(
			"%s v3 interactive SSE did not resolve to requested %s (got %s)"
			% [
				label,
				result["requested_interactive_sse"],
				result["resolved_interactive_sse"],
			]
		)
	if bool(result["streaming_failed"]):
		failures.push_back(
			"%s reported streaming_failed: %s"
			% [label, JSON.stringify(_compact_stats(stats))]
		)
	return result


func _unload_generation(label: String, failures: Array[String]) -> Dictionary:
	var result := {
		"label": label,
		"accepted": false,
		"frames": 0,
		"state": -1,
		"drained": false,
		"stats": {},
		"residency": {},
	}
	var accepted := bool(_tileset.call("unload"))
	result["accepted"] = accepted
	if not accepted:
		failures.push_back(
			"%s unload rejected: %s"
			% [label, JSON.stringify(_tileset.call("get_last_error"))]
		)
		return result
	var frames := 0
	var stats: Dictionary = {}
	var residency: Dictionary = {}
	while frames < MAX_RELOAD_UNLOAD_FRAMES:
		await get_tree().process_frame
		frames += 1
		stats = _tileset.call("get_streaming_stats")
		residency = _capture_residency_snapshot()
		if (
			int(_tileset.call("get_streaming_state")) == 0
			and _public_unload_baseline(stats)
		):
			break
	result["frames"] = frames
	result["state"] = int(_tileset.call("get_streaming_state"))
	result["stats"] = _compact_stats(stats)
	result["residency"] = _compact_residency(residency)
	result["drained"] = (
		result["state"] == 0
		and _public_unload_baseline(stats)
	)
	return result


func _await_renderer_baseline(
	result: Dictionary,
	failures: Array[String]
) -> void:
	var frames := 0
	var residency := _capture_residency_snapshot()
	while frames < MAX_RENDERER_BASELINE_FRAMES:
		if _renderer_unload_baseline(residency):
			break
		await get_tree().process_frame
		frames += 1
		residency = _capture_residency_snapshot()
	result["renderer_drain_frames"] = frames
	result["renderer_residency"] = _compact_residency(residency)
	result["renderer_drained"] = _renderer_unload_baseline(residency)
	result["drained"] = (
		bool(result.get("drained", false))
		and bool(result["renderer_drained"])
	)
	if not bool(result["renderer_drained"]):
		failures.push_back(
			"%s renderer baseline retained committed/candidate views: %s"
			% [result.get("label", "unload"), JSON.stringify(result)]
		)


func _make_v3_profile(interactive_sse: float) -> Resource:
	var profile: Resource = ClassDB.instantiate(
		"GDSpatialGaussianStreamingProfile"
	)
	profile.set("resource_mode", 1)
	profile.set("maximum_screen_space_error", 16.0)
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
	profile.set("interactive_maximum_screen_space_error", interactive_sse)
	profile.set("quality_settle_delay_seconds", 0.25)
	profile.set("interactive_render_scale", 1.0)
	profile.set("internal_render_scale", 1.0)
	profile.set("adaptive_render_scale", false)
	profile.set("adaptive_render_scale_floor", 0.5)
	profile.set("enable_interactive_enhancement", false)
	profile.set("upload_bytes_per_frame", 16_777_216)
	profile.set("page_upload_slice_bytes", 4_194_304)
	profile.set("maximum_pending_uploads", 16)
	profile.set("loading_descendant_limit", 32)
	profile.set("maximum_simultaneous_tile_loads", 16)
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
	return profile


func _content_ready(stats: Dictionary, residency: Dictionary) -> bool:
	if _streaming_failed(stats):
		return false
	for key: String in ["selected_g", "ready_g", "resident_g"]:
		if Array(stats.get(key, [])).is_empty():
			return false
	if not bool(stats.get("first_content_ready", false)):
		return false
	if int(residency.get("page_count", 0)) <= 0:
		return false
	if int(residency.get("ready_page_count", 0)) <= 0:
		return false
	var committed := _one_committed_view(residency)
	return (
		bool(committed.get("committed", false))
		and bool(committed.get("has_complete_submission", false))
		and int(committed.get("raster_reference_count", 0)) > 0
	)


func _streaming_failed(stats: Dictionary) -> bool:
	return (
		int(_tileset.call("get_streaming_state")) == 4
		or int(stats.get("failed_tiles", 0)) > 0
		or bool(stats.get("first_content_failure_active", false))
		or bool(stats.get("selected_set_content_failure_latched", false))
	)


func _resolved_interactive_sse(profile: Dictionary) -> float:
	var v3_policy := Dictionary(profile.get("v3_policy", {}))
	if v3_policy.has("interactive_maximum_screen_space_error"):
		return float(v3_policy.get("interactive_maximum_screen_space_error"))
	var quality := Dictionary(profile.get("quality", {}))
	return float(quality.get("interactive_maximum_screen_space_error", -1.0))


func _public_unload_baseline(stats: Dictionary) -> bool:
	if int(stats.get("failed_tiles", 0)) != 0:
		return false
	for key: String in [
		"selected_tiles",
		"resident_tiles",
		"loading_tiles",
		"live_renderer_resources",
		"reserved_content_tickets",
		"bound_content_tickets",
		"cpu_bytes",
		"gpu_bytes",
		"staging_bytes",
		"transition_bytes",
		"pending_retirement_bytes",
	]:
		if int(stats.get(key, -1)) != 0:
			return false
	return true


func _renderer_unload_baseline(residency: Dictionary) -> bool:
	if residency.is_empty():
		return true
	for key: String in [
		"page_count",
		"ready_page_count",
		"uploading_page_count",
		"retiring_page_count",
		"resident_bytes",
	]:
		if int(residency.get(key, -1)) != 0:
			return false
	var committed_views := Array(residency.get("committed_views", []))
	var candidate_views := Array(residency.get("candidate_views", []))
	return committed_views.is_empty() and candidate_views.is_empty()


func _compact_stats(stats: Dictionary) -> Dictionary:
	return {
		"generation": int(stats.get("generation", 0)),
		"state": int(stats.get("state", -1)),
		"selected_g": _basenames(Array(stats.get("selected_g", []))),
		"ready_g": _basenames(Array(stats.get("ready_g", []))),
		"resident_g": _basenames(Array(stats.get("resident_g", []))),
		"failed_tiles": int(stats.get("failed_tiles", 0)),
		"first_content_ready": bool(stats.get("first_content_ready", false)),
		"first_content_failure_active": bool(
			stats.get("first_content_failure_active", false)
		),
		"selected_set_content_failure_latched": bool(
			stats.get("selected_set_content_failure_latched", false)
		),
		"content_io_started_count": int(
			stats.get("content_io_started_count", 0)
		),
		"converter_invocation_count": int(
			stats.get("converter_invocation_count", 0)
		),
		"render_ready_publications": int(
			stats.get("render_ready_publications", 0)
		),
		"gaussian_streaming_profile": Dictionary(
			stats.get("gaussian_streaming_profile", {})
		).duplicate(true),
	}


func _compact_residency(residency: Dictionary) -> Dictionary:
	var committed := _one_committed_view(residency)
	return {
		"page_count": int(residency.get("page_count", 0)),
		"ready_page_count": int(residency.get("ready_page_count", 0)),
		"retiring_page_count": int(residency.get("retiring_page_count", 0)),
		"resident_bytes": int(residency.get("resident_bytes", 0)),
		"committed": bool(committed.get("committed", false)),
		"has_complete_submission": bool(
			committed.get("has_complete_submission", false)
		),
		"raster_reference_count": int(
			committed.get("raster_reference_count", 0)
		),
		"content_identity_count": Array(
			committed.get("content_identities", [])
		).size(),
	}


func _one_committed_view(residency: Dictionary) -> Dictionary:
	var committed_views := Array(residency.get("committed_views", []))
	return (
		Dictionary(committed_views[0]).duplicate(true)
		if committed_views.size() == 1
		else {}
	)
