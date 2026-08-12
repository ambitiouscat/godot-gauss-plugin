extends "res://probe.gd"

## Runtime/ClassDB probe for the opt-in Gaussian occlusion profile contract.
##
## This intentionally exercises only the policy/lifecycle boundary.  After an
## accepted approved-v3 load, the tileset snapshot must show the bounded
## runtime attachment and Cesium enable gate; the resource snapshot remains
## policy-resolved/not-attached and delayed refinement stays disabled.

const OCCLUSION_IDENTITY := "gdspatial.gaussian.occlusion_profile.v1"
const OCCLUSION_CANDIDATE_SHA256 := (
	"787c3d221bebe04af4cd1ccc8a4f7b76cf2e87c68bcbc9ab7804862761563059"
)
const APPROVED_V3_IDENTITY := "gdspatial.gaussian.streaming_profile.v3"
const APPROVED_V3_CANDIDATE_SHA256 := (
	"e6871ec6f0df986020aa560c1b899c8bdc41dc16edfc65e0438acb63da26326d"
)
const APPROVED_V4_IDENTITY := "gdspatial.gaussian.streaming_profile.v4"
const APPROVED_V4_CANDIDATE_SHA256 := (
	"18efe479fad2c2586de43bd74396a7d6e7cd9a37dbf66526e13832e8b29f8197"
)

const OCCLUSION_DEFAULTS := {
	"macro_cell_size_pixels": 16,
	"opaque_threshold": 0.99,
	"depth_bias_view_units": 0.1,
	"depth_epsilon_view_units": 0.00001,
	"maximum_result_age_presented_frames": 2,
	"maximum_live_proxies": 4096,
	"maximum_queries_per_frame": 256,
	"maximum_pending_result_batches": 2,
	"maximum_main_thread_results_per_frame": 256,
	"maximum_internal_render_dimension": 4096,
}

const OCCLUSION_PROPERTY_TYPES := {
	"macro_cell_size_pixels": TYPE_INT,
	"opaque_threshold": TYPE_FLOAT,
	"depth_bias_view_units": TYPE_FLOAT,
	"depth_epsilon_view_units": TYPE_FLOAT,
	"maximum_result_age_presented_frames": TYPE_INT,
	"maximum_live_proxies": TYPE_INT,
	"maximum_queries_per_frame": TYPE_INT,
	"maximum_pending_result_batches": TYPE_INT,
	"maximum_main_thread_results_per_frame": TYPE_INT,
	"maximum_internal_render_dimension": TYPE_INT,
}

const OCCLUSION_MUTATION_VALUES := {
	"macro_cell_size_pixels": 32,
	"opaque_threshold": 0.995,
	"depth_bias_view_units": 0.2,
	"depth_epsilon_view_units": 0.00002,
	"maximum_result_age_presented_frames": 1,
	"maximum_live_proxies": 2048,
	"maximum_queries_per_frame": 128,
	"maximum_pending_result_batches": 1,
	"maximum_main_thread_results_per_frame": 128,
	"maximum_internal_render_dimension": 2048,
}

const MAX_PROBE_UNLOAD_FRAMES := 1200


func _ready() -> void:
	call_deferred("_run_occlusion_profile")


func _run_occlusion_profile() -> void:
	var failures: Array[String] = []
	var report := {
		"schema": "gdspatial-gaussian-occlusion-profile-runtime-v1",
		"source_uri": SOURCE_URI,
		"runtime_process_id": OS.get_process_id(),
		"runtime_run_id": OS.get_environment(
			"GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID"
		),
		"classdb": {},
		"defaults": {},
		"compatibility": {},
		"pre_io_rejections": {},
		"approved_v3": {},
		"resource_lifecycle": {},
		"failures": failures,
		"passed": false,
	}

	if not _validate_classdb(report, failures):
		await _finish(report, failures)
		return
	if not _create_scene(failures):
		await _finish(report, failures)
		return

	var defaults_profile: Resource = _new_occlusion_profile(failures)
	if defaults_profile == null:
		await _finish(report, failures)
		return
	if not _validate_defaults(defaults_profile, report, failures):
		await _finish(report, failures)
		return

	# The null path is the compatibility baseline.  Run one unloaded/load
	# generation for each streaming identity so the report records that merely
	# having v1, v2, v3 or v4 does not assign or enable occlusion.
	for mode: String in ["legacy", "v1", "v2", "v3", "v4"]:
		var compatibility_result := await _run_compatibility_mode(mode, failures)
		report["compatibility"][mode] = compatibility_result

	# A non-null occlusion profile is intentionally rejected before the first
	# source request unless the exact approved v3 identity/hash is active.
	for mode: String in ["legacy", "v1", "v2", "missing_v3", "v4"]:
		var rejection := await _run_pre_io_rejection(mode, failures)
		report["pre_io_rejections"][mode] = rejection

	var approved := await _run_approved_v3(failures)
	report["approved_v3"] = approved.get("result", {})
	report["resource_lifecycle"] = approved.get("lifecycle", {})

	await _finish(report, failures)


func _validate_classdb(report: Dictionary, failures: Array[String]) -> bool:
	var result := {
		"occlusion_class_exists": ClassDB.class_exists(
			"GDSpatialGaussianOcclusionProfile"
		),
		"tileset_class_exists": ClassDB.class_exists("GDSpatialTileset3D"),
		"occlusion_parent": "",
		"occlusion_property_types": {},
		"tileset_occlusion_property_type": TYPE_NIL,
	}
	if not bool(result["occlusion_class_exists"]):
		failures.push_back(
			"GDSpatialGaussianOcclusionProfile is missing from ClassDB"
		)
	if not bool(result["tileset_class_exists"]):
		failures.push_back("GDSpatialTileset3D is missing from ClassDB")
	if not failures.is_empty():
		report["classdb"] = result
		return false

	result["occlusion_parent"] = ClassDB.get_parent_class(
		"GDSpatialGaussianOcclusionProfile"
	)
	var property_types := _classdb_property_types(
		"GDSpatialGaussianOcclusionProfile"
	)
	result["occlusion_property_types"] = property_types.duplicate(true)
	var tileset_types := _classdb_property_types("GDSpatialTileset3D")
	result["tileset_occlusion_property_type"] = int(
		tileset_types.get("gaussian_occlusion_profile", TYPE_NIL)
	)
	report["classdb"] = result

	if String(result["occlusion_parent"]) != "Resource":
		failures.push_back(
			"occlusion ClassDB parent is not Resource: %s"
			% result["occlusion_parent"]
		)
	for property_name: String in OCCLUSION_PROPERTY_TYPES:
		if (
			not property_types.has(property_name)
			or int(property_types[property_name])
				!= int(OCCLUSION_PROPERTY_TYPES[property_name])
		):
			failures.push_back(
			"occlusion ClassDB property type mismatch: %s" % property_name
			)
	if int(result["tileset_occlusion_property_type"]) != TYPE_OBJECT:
		failures.push_back(
			"GDSpatialTileset3D.gaussian_occlusion_profile is not an object property"
		)
	if not ClassDB.class_has_method(
		"GDSpatialGaussianOcclusionProfile", "get_resolved_snapshot", true
	):
		failures.push_back(
			"occlusion ClassDB is missing get_resolved_snapshot"
		)
	return failures.is_empty()


func _validate_defaults(
	profile: Resource,
	report: Dictionary,
	failures: Array[String]
) -> bool:
	var values := {}
	for property_name: String in OCCLUSION_DEFAULTS:
		var value = profile.get(property_name)
		values[property_name] = value
		if not _values_equal(value, OCCLUSION_DEFAULTS[property_name]):
			failures.push_back(
				"occlusion default mismatch %s=%s expected %s"
				% [property_name, value, OCCLUSION_DEFAULTS[property_name]]
			)
	report["defaults"] = {
		"values": values,
		"expected": OCCLUSION_DEFAULTS.duplicate(true),
		"snapshot": profile.call("get_resolved_snapshot"),
	}
	return failures.is_empty()


func _run_compatibility_mode(
	mode: String,
	failures: Array[String]
) -> Dictionary:
	var tileset := _new_tileset("OcclusionCompatibility_%s" % mode)
	var profile: Resource = null
	if mode != "legacy":
		profile = _new_streaming_profile(mode, failures)
		if profile == null:
			return {"mode": mode, "request_accepted": false}
		tileset.set("gaussian_streaming_profile", profile)
	var result := {
		"mode": mode,
		"occlusion_default_null": tileset.get(
			"gaussian_occlusion_profile"
		) == null,
		"request_accepted": false,
		"root_ready": false,
		"stats": {},
		"occlusion": {},
		"unload": {},
	}
	var accepted := bool(tileset.call("request_load"))
	result["request_accepted"] = accepted
	if not accepted:
		failures.push_back(
			"no-occlusion %s request_load rejected: %s"
			% [mode, JSON.stringify(tileset.call("get_last_error"))]
		)
		result["error"] = tileset.call("get_last_error")
		await _dispose_tileset(tileset)
		return result
	var root_frames := await _wait_for_root(tileset)
	var stats: Dictionary = tileset.call("get_streaming_stats")
	var streaming_snapshot: Dictionary = Dictionary(
		stats.get("gaussian_streaming_profile", {})
	).duplicate(true)
	var occlusion: Dictionary = Dictionary(
		stats.get("gaussian_occlusion_profile", {})
	).duplicate(true)
	result["root_ready"] = bool(tileset.call("is_root_ready"))
	result["root_frames"] = root_frames
	result["stats"] = _compatibility_stats(stats)
	result["streaming_profile"] = streaming_snapshot
	result["occlusion"] = occlusion
	if not bool(result["root_ready"]):
		failures.push_back("no-occlusion %s root did not become ready" % mode)
	if not bool(result["occlusion_default_null"]):
		failures.push_back("no-occlusion %s default property is non-null" % mode)
	if (
		mode == "v4"
		and String(streaming_snapshot.get("profile_identity", ""))
			!= APPROVED_V4_IDENTITY
	):
		failures.push_back(
			"no-occlusion v4 did not resolve the approved v4 identity: %s"
			% JSON.stringify(streaming_snapshot)
		)
	if (
		not bool(stats.get("gaussian_occlusion_profile_resolved", false))
		or bool(stats.get("gaussian_occlusion_profile_assigned", true))
		or String(occlusion.get("profile_identity", ""))
			!= "gdspatial.gaussian.occlusion_profile.disabled"
		or bool(occlusion.get("enabled", true))
		or bool(occlusion.get("cesium_enable_occlusion_culling", true))
		or bool(occlusion.get("cesium_delay_refinement_for_occlusion", true))
	):
		failures.push_back(
			"no-occlusion %s changed the disabled compatibility snapshot: %s"
			% [mode, JSON.stringify(occlusion)]
		)
	result["unload"] = await _unload_tileset(tileset, failures, mode)
	return result


func _run_pre_io_rejection(
	mode: String,
	failures: Array[String]
) -> Dictionary:
	var tileset := _new_tileset("OcclusionReject_%s" % mode)
	var occlusion: Resource = _new_occlusion_profile(failures)
	if occlusion == null:
		return {"mode": mode, "request_accepted": false}
	tileset.set("gaussian_occlusion_profile", occlusion)
	var streaming_mode := "v3" if mode == "missing_v3" else mode
	if mode not in ["legacy", "missing_v3"]:
		var streaming := _new_streaming_profile(streaming_mode, failures)
		if streaming == null:
			return {"mode": mode, "request_accepted": false}
		tileset.set("gaussian_streaming_profile", streaming)
	var accepted := bool(tileset.call("request_load"))
	var error: Dictionary = tileset.call("get_last_error")
	var stats: Dictionary = tileset.call("get_streaming_stats")
	var result := {
		"mode": mode,
		"request_accepted": accepted,
		"error": error,
		"stats": _pre_io_stats(stats),
		"source_io_before_rejection": int(
			stats.get("content_io_started_count", -1)
		),
		"root_requests_before_rejection": int(
			stats.get("root_request_count", -1)
		),
	}
	if mode == "v4":
		var streaming_snapshot: Dictionary = Dictionary(
			stats.get("gaussian_streaming_profile", {})
		).duplicate(true)
		result["streaming_profile"] = streaming_snapshot
		result["expected_candidate_sha256"] = APPROVED_V4_CANDIDATE_SHA256
		if String(streaming_snapshot.get("profile_identity", "")) != APPROVED_V4_IDENTITY:
			failures.push_back(
				"explicit occlusion v4 did not resolve the approved v4 identity: %s"
				% JSON.stringify(streaming_snapshot)
			)
	if accepted:
		failures.push_back(
			"explicit occlusion %s unexpectedly accepted request_load" % mode
		)
	if String(error.get("code", "")) != "GAUSSIAN_OCCLUSION_REQUIRES_APPROVED_V3":
		failures.push_back(
			"explicit occlusion %s rejection code changed: %s"
			% [mode, JSON.stringify(error)]
		)
	if (
		int(stats.get("root_request_count", -1)) != 0
		or int(stats.get("content_request_count", -1)) != 0
		or int(stats.get("content_io_started_count", -1)) != 0
		or int(stats.get("successful_content_io_count", -1)) != 0
		or int(stats.get("converter_invocation_count", -1)) != 0
	):
		failures.push_back(
			"explicit occlusion %s crossed source I/O before rejection: %s"
			% [mode, JSON.stringify(_pre_io_stats(stats))]
		)
	await _dispose_tileset(tileset)
	return result


func _run_approved_v3(failures: Array[String]) -> Dictionary:
	var tileset := _new_tileset("OcclusionApprovedV3")
	var streaming := _new_streaming_profile("v3", failures)
	var occlusion := _new_occlusion_profile(failures)
	if streaming == null or occlusion == null:
		return {"result": {}, "lifecycle": {}}
	tileset.set("gaussian_streaming_profile", streaming)
	tileset.set("gaussian_occlusion_profile", occlusion)
	var result := {
		"request_accepted": false,
		"root_ready": false,
		"streaming_profile": {},
		"occlusion_profile": {},
		"stats": {},
		"property_assignment_freeze": {},
	}
	var accepted := bool(tileset.call("request_load"))
	result["request_accepted"] = accepted
	if not accepted:
		failures.push_back(
			"approved v3 + occlusion request_load rejected: %s"
			% JSON.stringify(tileset.call("get_last_error"))
		)
		await _dispose_tileset(tileset)
		return {"result": result, "lifecycle": {}}

	var stats: Dictionary = tileset.call("get_streaming_stats")
	var root_frames := await _wait_for_root(tileset)
	stats = tileset.call("get_streaming_stats")
	var streaming_snapshot: Dictionary = Dictionary(
		stats.get("gaussian_streaming_profile", {})
	).duplicate(true)
	var occlusion_snapshot: Dictionary = Dictionary(
		stats.get("gaussian_occlusion_profile", {})
	).duplicate(true)
	result["root_frames"] = root_frames
	result["root_ready"] = bool(tileset.call("is_root_ready"))
	result["streaming_profile"] = streaming_snapshot
	result["occlusion_profile"] = occlusion_snapshot
	result["stats"] = _approved_stats(stats)
	if not bool(result["root_ready"]):
		failures.push_back("approved v3 root did not become ready")
	# The candidate hash is intentionally internal to the native resolved
	# profile and is not serialized in its public snapshot.  The occlusion
	# snapshot records the exact required v3 hash below.
	if String(streaming_snapshot.get("profile_identity", "")) != APPROVED_V3_IDENTITY:
		failures.push_back(
			"approved v3 identity did not resolve: %s"
			% JSON.stringify(streaming_snapshot)
		)
	if (
		not bool(stats.get("gaussian_occlusion_profile_assigned", false))
		or not bool(stats.get("gaussian_occlusion_profile_resolved", false))
		or String(occlusion_snapshot.get("profile_identity", ""))
			!= OCCLUSION_IDENTITY
		or String(occlusion_snapshot.get("approved_candidate_sha256", ""))
			!= OCCLUSION_CANDIDATE_SHA256
		or String(occlusion_snapshot.get("required_streaming_profile_identity", ""))
			!= APPROVED_V3_IDENTITY
		or String(occlusion_snapshot.get("required_streaming_profile_candidate_sha256", ""))
			!= APPROVED_V3_CANDIDATE_SHA256
		or not bool(occlusion_snapshot.get("resolved", false))
		or not bool(occlusion_snapshot.get("profile_validated", false))
		or not bool(occlusion_snapshot.get("enabled", false))
		or not bool(occlusion_snapshot.get("runtime_attached", false))
		or not bool(occlusion_snapshot.get(
			"requested_cesium_enable_occlusion_culling", false
		))
		or not bool(occlusion_snapshot.get(
			"cesium_enable_occlusion_culling", false
		))
		or bool(occlusion_snapshot.get(
			"cesium_delay_refinement_for_occlusion", true
		))
	):
		failures.push_back(
			"approved v3 occlusion snapshot did not attach the active Cesium gate: %s"
			% JSON.stringify(occlusion_snapshot)
		)

	var replacement_occlusion: Resource = _new_occlusion_profile(failures)
	var assignment_checks := []
	tileset.set("gaussian_occlusion_profile", replacement_occlusion)
	var assignment_error: Dictionary = tileset.call("get_last_error")
	assignment_checks.push_back({
		"operation": "replace",
		"error": assignment_error,
		"retained": tileset.get("gaussian_occlusion_profile") == occlusion,
		"expected_code": "GAUSSIAN_OCCLUSION_PROFILE_CONFIGURATION_FROZEN",
	})
	if (
		String(assignment_error.get("code", ""))
			!= "GAUSSIAN_OCCLUSION_PROFILE_CONFIGURATION_FROZEN"
		or tileset.get("gaussian_occlusion_profile") != occlusion
	):
		failures.push_back("loaded occlusion replacement was not frozen")
	tileset.set("gaussian_occlusion_profile", null)
	var removal_error: Dictionary = tileset.call("get_last_error")
	assignment_checks.push_back({
		"operation": "remove",
		"error": removal_error,
		"retained": tileset.get("gaussian_occlusion_profile") == occlusion,
		"expected_code": "GAUSSIAN_OCCLUSION_PROFILE_CONFIGURATION_FROZEN",
	})
	if (
		String(removal_error.get("code", ""))
			!= "GAUSSIAN_OCCLUSION_PROFILE_CONFIGURATION_FROZEN"
		or tileset.get("gaussian_occlusion_profile") != occlusion
	):
		failures.push_back("loaded occlusion removal was not frozen")
	result["property_assignment_freeze"] = assignment_checks

	var lifecycle := await _exercise_resource_lifecycle(
		tileset,
		occlusion,
		failures
	)
	var unload_result: Dictionary = lifecycle.get("unload", {})
	if not bool(unload_result.get("drained", false)):
		failures.push_back(
			"approved v3 unload did not reach a drained UNLOADED baseline"
		)
	return {"result": result, "lifecycle": lifecycle}


func _exercise_resource_lifecycle(
	tileset: Node,
	profile: Resource,
	failures: Array[String]
) -> Dictionary:
	var before_snapshot: Dictionary = Dictionary(
		profile.call("get_resolved_snapshot")
	).duplicate(true)
	var busy_checks := []
	for property_name: String in OCCLUSION_DEFAULTS:
		var setter_name := "set_" + property_name
		var before_value = profile.get(property_name)
		var candidate_value = OCCLUSION_MUTATION_VALUES[property_name]
		var setter_result := int(profile.call(setter_name, candidate_value))
		var after_value = profile.get(property_name)
		var after_snapshot: Dictionary = Dictionary(
			profile.call("get_resolved_snapshot")
		)
		var unchanged := (
			setter_result == ERR_BUSY
			and _values_equal(before_value, after_value)
			and after_snapshot == before_snapshot
		)
		busy_checks.push_back({
			"property": property_name,
			"setter": setter_name,
			"result": setter_result,
			"before": before_value,
			"after": after_value,
			"unchanged": unchanged,
		})
		if not unchanged:
			failures.push_back(
				"loaded occlusion setter %s was not ERR_BUSY/immutable"
				% property_name
			)

	var unload := await _unload_tileset(tileset, failures, "approved_v3")
	var unload_stats: Dictionary = tileset.call("get_streaming_stats")
	var tileset_occlusion_snapshot_after_unload: Dictionary = Dictionary(
		unload_stats.get("gaussian_occlusion_profile", {})
	).duplicate(true)
	if (
		bool(tileset_occlusion_snapshot_after_unload.get("enabled", true))
		or bool(tileset_occlusion_snapshot_after_unload.get(
			"runtime_attached", true
		))
		or bool(tileset_occlusion_snapshot_after_unload.get(
			"cesium_enable_occlusion_culling", true
		))
		or bool(tileset_occlusion_snapshot_after_unload.get(
			"cesium_delay_refinement_for_occlusion", true
		))
		or String(tileset_occlusion_snapshot_after_unload.get(
			"fallback_or_failure_reason", ""
		)) != "tileset_unloaded"
	):
		failures.push_back(
			"approved v3 unload did not reset the tileset occlusion attachment: %s"
			% JSON.stringify(tileset_occlusion_snapshot_after_unload)
		)
	var after_unload_checks := []
	for property_name: String in OCCLUSION_DEFAULTS:
		var setter_name := "set_" + property_name
		var candidate_value = OCCLUSION_MUTATION_VALUES[property_name]
		var setter_result := int(profile.call(setter_name, candidate_value))
		var after_value = profile.get(property_name)
		var accepted := (
			setter_result == OK
			and _values_equal(after_value, candidate_value)
		)
		after_unload_checks.push_back({
			"property": property_name,
			"setter": setter_name,
			"result": setter_result,
			"value": after_value,
			"accepted": accepted,
		})
		if not accepted:
			failures.push_back(
				"unloaded occlusion setter %s did not return OK/mutate"
				% property_name
			)
	var final_snapshot: Dictionary = Dictionary(
		profile.call("get_resolved_snapshot")
	)
	if (
		bool(final_snapshot.get("configuration_frozen", true))
		or int(final_snapshot.get("active_runtime_users", -1)) != 0
		or bool(final_snapshot.get("resolved", true))
	):
		failures.push_back(
			"occlusion profile remained resolved/frozen after unload mutation"
		)
	return {
		"snapshot_before_busy": before_snapshot,
		"busy_setters": busy_checks,
		"unload": unload,
		"tileset_occlusion_snapshot_after_unload": (
			tileset_occlusion_snapshot_after_unload
		),
		"unloaded_setters": after_unload_checks,
		"snapshot_after_unload_mutation": final_snapshot,
	}


func _new_tileset(name: String) -> Node:
	var tileset: Node = ClassDB.instantiate("GDSpatialTileset3D")
	tileset.name = name
	add_child(tileset)
	tileset.set("source_uri", SOURCE_URI)
	tileset.set("georeference_path", NodePath("../Georeference"))
	return tileset


func _new_occlusion_profile(failures: Array[String]) -> Resource:
	if not ClassDB.class_exists("GDSpatialGaussianOcclusionProfile"):
		failures.push_back("occlusion profile ClassDB class is unavailable")
		return null
	var profile: Resource = ClassDB.instantiate(
		"GDSpatialGaussianOcclusionProfile"
	)
	if profile == null:
		failures.push_back("could not instantiate occlusion profile")
	return profile


func _new_streaming_profile(mode: String, failures: Array[String]) -> Resource:
	if not ClassDB.class_exists("GDSpatialGaussianStreamingProfile"):
		failures.push_back("streaming profile ClassDB class is unavailable")
		return null
	var profile: Resource = ClassDB.instantiate(
		"GDSpatialGaussianStreamingProfile"
	)
	if profile == null:
		failures.push_back("could not instantiate streaming profile")
		return null
	profile.set("resource_mode", 1) # MANUAL keeps this probe device-independent.
	profile.set("maximum_screen_space_error", 16.0)
	profile.set("preload_ancestors", false)
	profile.set("preload_siblings", false)
	if mode == "v2":
		profile.set("publication_policy", 1) # PARENT_COVERED_GROUPS
		profile.set("forbid_holes", false)
	elif mode == "v3":
		profile.set("publication_policy", 2) # PAGE_READY_FRONTIER
		profile.set("forbid_holes", false)
		profile.set("interactive_maximum_screen_space_error", 16.0)
		profile.set("quality_settle_delay_seconds", 0.25)
		profile.set("interactive_render_scale", 1.0)
		profile.set("page_upload_slice_bytes", 4 * 1024 * 1024)
		profile.set("loading_descendant_limit", 32)
		profile.set("enable_interactive_enhancement", false)
	elif mode == "v4":
		profile.set("publication_policy", 3) # HIERARCHICAL_CHUNK_FRONTIER
		profile.set("forbid_holes", false)
		profile.set("enable_frustum_culling", true)
		profile.set("culled_screen_space_error", 64.0)
		profile.set("enforce_culled_screen_space_error", false)
		profile.set("preload_ancestors", true)
		profile.set("tile_cache_unload_time_limit_seconds", 5.0)
		profile.set("resident_retire_grace_frames", 120)
		profile.set("interactive_maximum_screen_space_error", 1024.0)
		profile.set("quality_settle_delay_seconds", 0.25)
		profile.set("interactive_render_scale", 0.5)
		profile.set("upload_bytes_per_frame", 16 * 1024 * 1024)
		profile.set("page_upload_slice_bytes", 4 * 1024 * 1024)
		profile.set("loading_descendant_limit", 32)
		profile.set("enable_interactive_enhancement", true)
		profile.set("hierarchical_interactive_error_pixels", 16.0)
		profile.set("hierarchical_settled_error_pixels", 1.0)
		profile.set("hierarchical_interactive_maximum_lod_index", 1)
		profile.set("hierarchical_maximum_active_splats_per_view", 4_194_304)
		profile.set("hierarchical_maximum_count_chunks_per_frame", 4)
		profile.set("hierarchical_maximum_upgrade_chunks_per_frame", 2)
		profile.set("hierarchical_maximum_presented_camera_age_frames", 4)
		profile.set("hierarchical_transition_policy", 0) # ATOMIC_PREFIX_SWAP
	elif mode != "v1":
		failures.push_back("unsupported streaming probe mode: " + mode)
		return null
	return profile


func _wait_for_root(tileset: Node) -> int:
	var frames := 0
	while (
		frames < MAX_ROOT_FRAMES
		and not bool(tileset.call("is_root_ready"))
		and int(tileset.call("get_streaming_state")) != 4
	):
		await get_tree().process_frame
		frames += 1
	return frames


func _unload_tileset(
	tileset: Node,
	failures: Array[String],
	label: String
) -> Dictionary:
	var accepted := bool(tileset.call("unload"))
	var frames := 0
	while (
		frames < MAX_PROBE_UNLOAD_FRAMES
		and int(tileset.call("get_streaming_state")) != 0
	):
		await get_tree().process_frame
		frames += 1
	var stats: Dictionary = tileset.call("get_streaming_stats")
	var drained := (
		accepted
		and int(tileset.call("get_streaming_state")) == 0
		and int(stats.get("content_io_started_count", 0)) >= 0
	)
	if not accepted:
		failures.push_back(
			"%s unload rejected: %s"
			% [label, JSON.stringify(tileset.call("get_last_error"))]
		)
	if int(tileset.call("get_streaming_state")) != 0:
		failures.push_back(
			"%s unload did not reach UNLOADED after %d frames"
			% [label, frames]
		)
	return {
		"accepted": accepted,
		"frames": frames,
		"state": int(tileset.call("get_streaming_state")),
		"drained": drained,
		"stats": _pre_io_stats(stats),
	}


func _dispose_tileset(tileset: Node) -> void:
	if is_instance_valid(tileset):
		tileset.queue_free()
		await get_tree().process_frame


func _compatibility_stats(stats: Dictionary) -> Dictionary:
	return {
		"root_request_count": int(stats.get("root_request_count", -1)),
		"content_io_started_count": int(
			stats.get("content_io_started_count", -1)
		),
		"converter_invocation_count": int(
			stats.get("converter_invocation_count", -1)
		),
		"gaussian_occlusion_profile_assigned": bool(
			stats.get("gaussian_occlusion_profile_assigned", false)
		),
		"gaussian_occlusion_profile_resolved": bool(
			stats.get("gaussian_occlusion_profile_resolved", false)
		),
	}


func _pre_io_stats(stats: Dictionary) -> Dictionary:
	return {
		"root_request_count": int(stats.get("root_request_count", -1)),
		"content_request_count": int(stats.get("content_request_count", -1)),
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
	}


func _approved_stats(stats: Dictionary) -> Dictionary:
	var result := _pre_io_stats(stats)
	result["root_ready"] = bool(stats.get("root_ready", false))
	result["first_content_ready"] = bool(
		stats.get("first_content_ready", false)
	)
	result["gaussian_occlusion_profile_assigned"] = bool(
		stats.get("gaussian_occlusion_profile_assigned", false)
	)
	result["gaussian_occlusion_profile_resolved"] = bool(
		stats.get("gaussian_occlusion_profile_resolved", false)
	)
	return result


func _values_equal(left, right) -> bool:
	if left is float or right is float:
		return is_equal_approx(float(left), float(right))
	return left == right
