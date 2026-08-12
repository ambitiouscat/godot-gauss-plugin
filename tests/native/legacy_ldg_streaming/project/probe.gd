extends Node3D

const GaussianCompositorScript := preload(
	"res://addons/gdgs/runtime/compositor/gaussian_compositor_effect.gd"
)
const GaussianRenderManagerScript := preload(
	"res://addons/gdgs/runtime/render/gaussian_render_manager.gd"
)

const SOURCE_URI := "res://legacy_ldg_v1/tileSet.json"
const MAX_ROOT_FRAMES := 600
const MAX_READY_FRAMES := 3600
const MAX_UNLOAD_FRAMES := 600
const UNCHANGED_DWELL_FRAMES := 30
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
const EXPECTED_SELECTED := 5
const EXPECTED_FAR_URIS: Array[String] = [
	"15_26959_9058.ply",
	"15_26959_9059.ply",
	"15_26959_9060.ply",
	"15_26960_9059.ply",
	"15_26960_9060.ply",
]

var _camera: Camera3D
var _georeference: Node3D
var _view: Node
var _tileset: Node3D
var _effect: CompositorEffect
var _preflight_failures: Array[String] = []
var _source_delivery_report: Dictionary = {
	"mode": "physical_res_project",
}


func _ready() -> void:
	call_deferred("_run")


func _run() -> void:
	var failures: Array[String] = _preflight_failures.duplicate()
	var report := {
		"schema": "gdspatial-legacy-ldg-runtime-smoke-v1",
		"source_uri": SOURCE_URI,
		"runtime_process_id": OS.get_process_id(),
		"runtime_run_id": OS.get_environment(
			"GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID"
		),
		"rendering_driver": RenderingServer.get_current_rendering_driver_name(),
		"rendering_method": RenderingServer.get_current_rendering_method(),
		"source_delivery": _source_delivery_report.duplicate(true),
		"gaussian_streaming_profile_mode": OS.get_environment(
			"GDSPATIAL_TEST_GAUSSIAN_STREAMING_PROFILE_MODE"
		),
		"gaussian_streaming_profile_api": {},
		"edition_isolation": {},
		"root_baseline": {},
		"streaming": {},
		"pause_resume": {},
		"unload": {},
		"failures": failures,
		"passed": false,
	}
	if not _create_scene(failures):
		await _finish(report, failures)
		return
	report["edition_isolation"] = {
		"startup": _capture_edition_snapshot(
			failures,
			"startup",
			false,
			false
		),
	}

	_tileset = ClassDB.instantiate("GDSpatialTileset3D")
	_tileset.name = "LegacyLdgTileset"
	add_child(_tileset)
	_tileset.set("source_uri", SOURCE_URI)
	_tileset.set("georeference_path", NodePath("../Georeference"))
	var profile_mode := OS.get_environment(
		"GDSPATIAL_TEST_GAUSSIAN_STREAMING_PROFILE_MODE"
	)
	var assigned_streaming_profile: Resource
	var replacement_streaming_profile: Resource
	if profile_mode in [
		"manual",
		"device_balanced_fail_closed",
	]:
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
		assigned_streaming_profile = streaming_profile
		streaming_profile.set(
			"resource_mode",
			1 if profile_mode == "manual" else 0
		)
		streaming_profile.set("maximum_screen_space_error", 16.0)
		_tileset.set(
			"gaussian_streaming_profile",
			streaming_profile
		)
		var profile_properties := _classdb_property_types(
			"GDSpatialGaussianStreamingProfile"
		)
		var tileset_properties := _classdb_property_types(
			"GDSpatialTileset3D"
		)
		var expected_profile_properties := {
			"resource_mode": TYPE_INT,
			"maximum_screen_space_error": TYPE_FLOAT,
			"preload_ancestors": TYPE_BOOL,
			"preload_siblings": TYPE_BOOL,
			"forbid_holes": TYPE_BOOL,
			"total_device_budget_bytes": TYPE_INT,
			"resident_bytes": TYPE_INT,
			"staging_bytes": TYPE_INT,
			"upload_bytes_per_frame": TYPE_INT,
			"sort_workspace_bytes_per_view": TYPE_INT,
			"transition_reserve_limit_bytes": TYPE_INT,
			"quarantine_bytes": TYPE_INT,
			"maximum_page_bytes": TYPE_INT,
			"maximum_active_views": TYPE_INT,
			"maximum_pending_uploads": TYPE_INT,
			"decoded_cpu_bytes": TYPE_INT,
			"cesium_maximum_cached_bytes": TYPE_INT,
			"maximum_simultaneous_tile_loads": TYPE_INT,
		}
		for property_name: String in expected_profile_properties:
			if (
				not profile_properties.has(property_name)
				or int(profile_properties[property_name])
					!= int(expected_profile_properties[property_name])
			):
				failures.push_back(
					"Gaussian profile ClassDB property mismatch: "
					+ property_name
				)
		if (
			ClassDB.get_parent_class(
				"GDSpatialGaussianStreamingProfile"
			) != "Resource"
			or not ClassDB.class_has_method(
				"GDSpatialGaussianStreamingProfile",
				"get_resolved_snapshot",
				true
			)
			or ClassDB.class_get_method_argument_count(
				"GDSpatialGaussianStreamingProfile",
				"get_resolved_snapshot",
				true
			) != 0
			or ClassDB.class_get_integer_constant(
				"GDSpatialGaussianStreamingProfile",
				"DEVICE_BALANCED"
			) != 0
			or ClassDB.class_get_integer_constant(
				"GDSpatialGaussianStreamingProfile",
				"MANUAL"
			) != 1
			or int(
				tileset_properties.get(
					"gaussian_streaming_profile",
					TYPE_NIL
				)
			) != TYPE_OBJECT
		):
			failures.push_back(
				"Gaussian streaming profile ClassDB shape is invalid"
			)
		report["gaussian_streaming_profile_api"] = {
			"class_parent": ClassDB.get_parent_class(
				"GDSpatialGaussianStreamingProfile"
			),
			"profile_properties": profile_properties,
			"tileset_property_type": int(
				tileset_properties.get(
					"gaussian_streaming_profile",
					TYPE_NIL
				)
			),
			"device_balanced_constant": ClassDB.class_get_integer_constant(
				"GDSpatialGaussianStreamingProfile",
				"DEVICE_BALANCED"
			),
			"manual_constant": ClassDB.class_get_integer_constant(
				"GDSpatialGaussianStreamingProfile",
				"MANUAL"
			),
		}
	var load_accepted := bool(_tileset.call("request_load"))
	if profile_mode == "device_balanced_fail_closed":
		var failure: Dictionary = _tileset.call("get_last_error")
		var failure_stats: Dictionary = _tileset.call(
			"get_streaming_stats"
		)
		report["root_baseline"] = {
			"request_accepted": load_accepted,
			"error": failure,
			"stats": failure_stats,
		}
		if load_accepted:
			failures.push_back(
				"device-balanced profile did not fail closed when Godot "
				+ "reported zero device memory"
			)
		if String(failure.get("code", "")) != "DEVICE_MEMORY_UNAVAILABLE":
			failures.push_back(
				"device-balanced failure code was not stable"
			)
		for key: String in [
			"content_io_started_count",
			"converter_invocation_count",
			"gpu_bytes",
			"staging_bytes",
			"transition_bytes",
		]:
			if int(failure_stats.get(key, -1)) != 0:
				failures.push_back(
					"device-balanced rejection touched " + key
				)
		await _finish(report, failures)
		return
	if not load_accepted:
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
		"first_content_ready": bool(_tileset.call("is_first_content_ready")),
		"manager_exists": GaussianRenderManagerScript.get_instance() != null,
		"stats": root_stats,
	}
	if profile_mode == "manual":
		var resolved_profile: Dictionary = root_stats.get(
			"gaussian_streaming_profile",
			{}
		)
		var quality: Dictionary = resolved_profile.get("quality", {})
		var budgets: Dictionary = resolved_profile.get("budgets", {})
		if (
			not bool(
				root_stats.get(
					"gaussian_streaming_profile_resolved",
					false
				)
			)
			or (
				String(resolved_profile.get("profile_identity", ""))
				!= "gdspatial.gaussian.streaming_profile.v1"
			)
			or String(resolved_profile.get("resource_mode", "")) != "MANUAL"
			or not bool(resolved_profile.get("resolved", false))
			or float(
				quality.get("maximum_screen_space_error", 0.0)
			) != 16.0
			or int(budgets.get("resident_bytes", 0)) != 3 * 1024 * 1024 * 1024
			or (
				int(budgets.get("transition_reserve_limit_bytes", 0))
				!= int(budgets.get("resident_bytes", -1))
			)
		):
			failures.push_back(
				"manual Gaussian streaming profile did not resolve exactly"
			)
		replacement_streaming_profile = ClassDB.instantiate(
			"GDSpatialGaussianStreamingProfile"
		)
		replacement_streaming_profile.set("resource_mode", 1)
		replacement_streaming_profile.set(
			"maximum_screen_space_error",
			32.0
		)
		_tileset.set(
			"gaussian_streaming_profile",
			replacement_streaming_profile
		)
		var frozen_error: Dictionary = _tileset.call(
			"get_last_error"
		)
		var frozen_during_streaming: bool = (
			_tileset.get("gaussian_streaming_profile")
				== assigned_streaming_profile
			and String(frozen_error.get("code", ""))
				== "GAUSSIAN_PROFILE_CONFIGURATION_FROZEN"
		)
		report["gaussian_streaming_profile_api"][
			"streaming_mutation"
		] = {
			"frozen": frozen_during_streaming,
			"error": frozen_error,
		}
		if not frozen_during_streaming:
			failures.push_back(
				"Gaussian profile changed before unload"
			)
	if not bool(_tileset.call("is_root_ready")):
		failures.push_back(
			"root did not become ready: %s"
			% JSON.stringify(_tileset.call("get_last_error"))
		)
	if bool(_tileset.call("is_first_content_ready")):
		failures.push_back("content became ready before a view was registered")
	for key: String in [
		"selected_tiles",
		"resident_tiles",
		"loading_tiles",
		"cpu_bytes",
		"gpu_bytes",
		"staging_bytes",
		"transition_bytes",
		"render_ready_publications",
		"content_io_started_count",
		"successful_content_io_count",
		"converter_invocation_count",
		"converter_success_count",
	]:
		if int(root_stats.get(key, -1)) != 0:
			failures.push_back(
				"root-only baseline %s is %s, expected zero"
				% [key, root_stats.get(key)]
			)
	if GaussianRenderManagerScript.get_instance() != null:
		failures.push_back(
			"Gaussian manager was created before first selected content"
		)
	if int(root_stats.get("root_request_count", 0)) != 1:
		failures.push_back("root metadata did not use exactly one root request")
	if Array(root_stats.get("approved_content", [])).size() != 39:
		failures.push_back("normalized root did not expose the locked 39-URI closure")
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
		if not Array(root_stats.get(key, [])).is_empty():
			failures.push_back(
				"root-only baseline %s is not empty" % key
			)

	if failures.is_empty() and not _register_view(failures):
		await _finish(report, failures)
		return

	var ready_frames := 0
	var maximum_selected := 0
	var maximum_loading := 0
	var maximum_request_concurrency := 0
	var maximum_resident := 0
	var first_nonzero_frame := -1
	var latest_stats: Dictionary = {}
	while (
		ready_frames < MAX_READY_FRAMES
		and int(_tileset.call("get_streaming_state")) != 4
	):
		await get_tree().process_frame
		ready_frames += 1
		var frame_stats: Dictionary = _tileset.call("get_streaming_stats")
		latest_stats = frame_stats
		maximum_selected = maxi(
			maximum_selected,
			int(frame_stats.get("selected_tiles", 0))
		)
		maximum_loading = maxi(
			maximum_loading,
			int(frame_stats.get("loading_tiles", 0))
		)
		maximum_request_concurrency = maxi(
			maximum_request_concurrency,
			int(frame_stats.get("request_concurrency_peak", 0))
		)
		maximum_resident = maxi(
			maximum_resident,
			int(frame_stats.get("resident_tiles", 0))
		)
		if (
			first_nonzero_frame < 0
			and (
				int(frame_stats.get("loading_tiles", 0)) > 0
				or int(frame_stats.get("cpu_bytes", 0)) > 0
			)
		):
			first_nonzero_frame = ready_frames
		if (
			bool(_tileset.call("is_first_content_ready"))
			and _telemetry_ready(frame_stats)
		):
			break

	var ready_stats: Dictionary = (
		latest_stats
		if not latest_stats.is_empty()
		else _tileset.call("get_streaming_stats")
	)
	var manager = GaussianRenderManagerScript.get_instance()
	var residency: Dictionary = (
		manager.get_residency_snapshot()
		if manager != null
		else {}
	)
	report["streaming"] = {
		"frames": ready_frames,
		"first_nonzero_frame": first_nonzero_frame,
		"maximum_selected": maximum_selected,
		"maximum_loading": maximum_loading,
		"maximum_request_concurrency": maximum_request_concurrency,
		"maximum_resident": maximum_resident,
		"first_content_ready": bool(
			_tileset.call("is_first_content_ready")
		),
		"stats": ready_stats,
		"residency": residency,
	}
	report["edition_isolation"]["streaming"] = _capture_edition_snapshot(
		failures,
		"streaming",
		true,
		true
	)
	if not bool(_tileset.call("is_first_content_ready")):
		failures.push_back(
			"selected content did not become render ready: %s"
			% JSON.stringify(_tileset.call("get_last_error"))
		)
	if maximum_selected != EXPECTED_SELECTED:
		failures.push_back(
			"frozen far camera selected %d tiles; expected %d"
			% [maximum_selected, EXPECTED_SELECTED]
		)
	if maximum_request_concurrency > 8:
		failures.push_back(
			"content concurrency exceeded frozen cap: %d"
			% maximum_request_concurrency
		)
	if int(ready_stats.get("render_ready_publications", 0)) <= 0:
		failures.push_back("no matching-generation GPU readiness was published")
	if manager == null or manager.get_renderer_mode() != "paged":
		failures.push_back("paged Gaussian manager was not active")
	if int(residency.get("ready_page_count", 0)) <= 0:
		failures.push_back("paged renderer reported no ready page")
	var native_residency: Dictionary = residency.get(
		"native_snapshot",
		{}
	)
	var configured_upload_cap := int(
		native_residency.get(
			"configured_upload_bytes_per_frame",
			0
		)
	)
	var source_upload_cap := int(
		native_residency.get(
			"source_upload_frame_cap_bytes",
			0
		)
	)
	var source_upload_peak := int(
		native_residency.get(
			"source_capped_upload_peak_submitted_bytes",
			0
		)
	)
	if (
		configured_upload_cap <= 0
		or source_upload_cap <= 0
		or source_upload_cap > configured_upload_cap
		or source_upload_peak <= 0
		or source_upload_peak > source_upload_cap
		or int(
			native_residency.get(
				"source_capped_upload_frame_count",
				0
			)
		) <= 0
		or int(
			native_residency.get(
				"source_capped_upload_submitted_bytes",
				-1
			)
		) != int(
			native_residency.get(
				"physical_attribute_upload_bytes",
				-2
			)
		)
	):
		failures.push_back(
			"native page-source upload pacing telemetry is invalid"
		)
	if not _telemetry_ready(ready_stats):
		failures.push_back(
			"URI-level I/O/decode/prepare/readiness telemetry did not settle"
		)
	for key: String in [
		"selected_g",
		"eligible_g",
		"decoded_g",
		"ready_g",
		"resident_g",
	]:
		var actual := _basenames(Array(ready_stats.get(key, [])))
		if actual != EXPECTED_FAR_URIS:
			failures.push_back(
				"%s does not match the frozen far selected set: %s"
				% [key, JSON.stringify(actual)]
			)
	if not Array(ready_stats.get("requested_g", [])).is_empty():
		failures.push_back("settled requested_g did not drain to zero")
	if not Array(ready_stats.get("prefetch_g", [])).is_empty():
		failures.push_back("frozen profile unexpectedly emitted prefetch_g")
	if not Array(ready_stats.get("retiring_g", [])).is_empty():
		failures.push_back("first far generation unexpectedly emitted retiring_g")

	var ready_event_signatures := _content_event_signatures(ready_stats)
	var ready_upload_signatures := _upload_signatures(residency)
	for _frame in range(UNCHANGED_DWELL_FRAMES):
		await get_tree().process_frame
	var dwell_stats: Dictionary = _tileset.call("get_streaming_stats")
	var dwell_residency: Dictionary = (
		manager.get_residency_snapshot()
		if manager != null
		else {}
	)
	var dwell_event_signatures := _content_event_signatures(dwell_stats)
	var dwell_upload_signatures := _upload_signatures(dwell_residency)
	report["unchanged_dwell"] = {
		"frames": UNCHANGED_DWELL_FRAMES,
		"selected_g": _basenames(Array(dwell_stats.get("selected_g", []))),
		"requested_g": _basenames(Array(dwell_stats.get("requested_g", []))),
		"event_signatures": dwell_event_signatures,
		"upload_signatures": dwell_upload_signatures,
	}
	if (
		not _telemetry_ready(dwell_stats)
		or dwell_event_signatures != ready_event_signatures
		or dwell_upload_signatures != ready_upload_signatures
	):
		failures.push_back(
			"unchanged selected content repeated I/O/decode/prepare/upload"
		)

	var pause_ok := bool(_tileset.call("pause_streaming"))
	await get_tree().process_frame
	await get_tree().process_frame
	var paused_stats: Dictionary = _tileset.call("get_streaming_stats")
	var resume_ok := bool(_tileset.call("resume_streaming"))
	await get_tree().process_frame
	await get_tree().process_frame
	report["pause_resume"] = {
		"pause_ok": pause_ok,
		"paused": bool(paused_stats.get("paused", false)),
		"resume_ok": resume_ok,
		"resumed": not bool(_tileset.call("is_streaming_paused")),
	}
	if (
		not pause_ok
		or not bool(paused_stats.get("paused", false))
		or not resume_ok
		or bool(_tileset.call("is_streaming_paused"))
	):
		failures.push_back("pause/resume lifecycle was not generation safe")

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
	report["edition_isolation"]["unload"] = _capture_edition_snapshot(
		failures,
		"unload",
		true,
		false
	)
	if not unload_ok or int(_tileset.call("get_streaming_state")) != 0:
		failures.push_back("unload did not reach UNLOADED")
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
			failures.push_back(
				"unload baseline %s is %s, expected zero"
				% [key, drained.get(key)]
			)
	if profile_mode == "manual":
		_tileset.set(
			"gaussian_streaming_profile",
			replacement_streaming_profile
		)
		var mutable_after_unload: bool = (
			_tileset.get("gaussian_streaming_profile")
				== replacement_streaming_profile
		)
		report["gaussian_streaming_profile_api"][
			"unloaded_mutation"
		] = {
			"accepted": mutable_after_unload,
		}
		if not mutable_after_unload:
			failures.push_back(
				"Gaussian profile remained frozen after unload"
			)

	await _finish(report, failures)


func _classdb_property_types(type_name: String) -> Dictionary:
	var result := {}
	for entry: Dictionary in ClassDB.class_get_property_list(
		type_name,
		true
	):
		result[String(entry.get("name", ""))] = int(
			entry.get("type", TYPE_NIL)
		)
	return result


func _capture_edition_snapshot(
	failures: Array[String],
	phase: String,
	require_created_adapter: bool,
	require_live_adapter: bool
) -> Dictionary:
	if not ClassDB.class_exists("EditionSkeletonProbe"):
		failures.push_back(
			"%s edition audit is missing EditionSkeletonProbe" % phase
		)
		return {}
	var probe: Object = ClassDB.instantiate("EditionSkeletonProbe")
	if probe == null or not probe.has_method("get_contract_snapshot"):
		failures.push_back(
			"%s edition audit could not instantiate EditionSkeletonProbe"
			% phase
		)
		return {}
	var snapshot := (
		probe.call("get_contract_snapshot") as Dictionary
	).duplicate(true)
	if String(snapshot.get("edition", "")) != "gaussian":
		failures.push_back(
			"%s edition audit did not load the Gaussian Edition" % phase
		)
	if not bool(snapshot.get("has_gaussian", false)):
		failures.push_back(
			"%s edition audit reports Gaussian disabled" % phase
		)
	if bool(snapshot.get("has_mesh_3d_tiles", true)):
		failures.push_back(
			"%s edition audit reports Mesh enabled" % phase
		)
	if not bool(snapshot.get("feature_factory_registered", false)):
		failures.push_back(
			"%s edition audit has no Gaussian feature factory" % phase
		)
	if (
		String(snapshot.get("feature_id", ""))
		!= "gdspatial.gaussian.gdscript_glsl_bridge.v1"
	):
		failures.push_back(
			"%s edition audit registered a non-Gaussian feature: %s"
			% [phase, snapshot.get("feature_id")]
		)
	if (
		String(snapshot.get("res_accessor_scheme", "")) != "res"
		or (
			String(snapshot.get("res_accessor_read_api", ""))
			!= "godot::FileAccess virtual filesystem"
		)
		or bool(
			snapshot.get(
				"res_accessor_os_path_fallback_allowed",
				true
			)
		)
	):
		failures.push_back(
			"%s edition audit found an unsafe res:// accessor contract"
			% phase
		)
	if (
		bool(snapshot.get("mesh_feature_factory_registered", true))
		or not String(snapshot.get("mesh_feature_id", "")).is_empty()
		or int(snapshot.get("mesh_feature_adapters_created", -1)) != 0
		or int(snapshot.get("mesh_feature_live_adapters", -1)) != 0
	):
		failures.push_back(
			"%s edition audit found a Mesh feature registration" % phase
		)
	var adapters_created := int(
		snapshot.get("feature_adapters_created", -1)
	)
	var live_adapters := int(snapshot.get("feature_live_adapters", -1))
	if require_created_adapter and adapters_created < 1:
		failures.push_back(
			"%s edition audit did not create the Gaussian adapter" % phase
		)
	if require_live_adapter and live_adapters < 1:
		failures.push_back(
			"%s edition audit has no live Gaussian adapter" % phase
		)
	if not require_live_adapter and live_adapters != 0:
		failures.push_back(
			"%s edition audit retained %d live adapter(s)"
			% [phase, live_adapters]
		)
	return snapshot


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
	# Godot's Forward+ light-culler rejects a 1e8 near/far ratio even though
	# Cesium's frozen selection oracle accepts it. The native trace owns the
	# exact 10,000,000 m projection assertion; this GPU smoke only needs to
	# cover the 20 km fixture and therefore uses a render-safe far plane.
	_camera.far = 100_000.0
	_camera.position = CAMERA_POSITION
	add_child(_camera)
	_camera.look_at(CAMERA_TARGET, Vector3.UP)

	_georeference = ClassDB.instantiate("GDSpatialGeoreference3D")
	_georeference.name = "Georeference"
	add_child(_georeference)
	_georeference.set("origin_longitude_degrees", 116.18418608646236)
	_georeference.set("origin_latitude_degrees", 40.232498008481)
	_georeference.set("origin_ellipsoidal_height_m", 0.0)
	if not bool(_georeference.call("apply_origin")):
		failures.push_back(
			"georeference setup failed: %s"
			% JSON.stringify(_georeference.call("get_last_error"))
		)
		return false
	return true


func _register_view(failures: Array[String]) -> bool:
	_view = ClassDB.instantiate("GDSpatialView3D")
	_view.name = "View"
	add_child(_view)
	_view.set("camera_path", NodePath("../Camera"))
	if not bool(_view.call("register_view")):
		failures.push_back(
			"view registration failed: %s"
			% JSON.stringify(_view.call("get_last_error"))
		)
		return false
	return true


func _basenames(values: Array) -> Array[String]:
	var result: Array[String] = []
	for value in values:
		result.push_back(String(value).get_file())
	result.sort()
	return result


func _content_event_signatures(stats: Dictionary) -> Array[String]:
	var result: Array[String] = []
	for value in Array(stats.get("content_events", [])):
		var event := Dictionary(value)
		result.push_back(
			"%s|%d|%d|%s|%s|%d|%d|%d|%d|%d"
			% [
				String(event.get("source_uri", "")),
				int(event.get("ticket_id", 0)),
				int(event.get("tileset_generation", 0)),
				String(event.get("converter_content_identity", "")),
				String(event.get("content_identity", "")),
				int(event.get("source_io_count", 0)),
				int(event.get("converter_decode_count", 0)),
				int(event.get("load_prepare_count", 0)),
				int(event.get("main_prepare_count", 0)),
				int(event.get("upload_count", 0)),
			]
		)
	result.sort()
	return result


func _upload_signatures(residency: Dictionary) -> Array[String]:
	var result: Array[String] = []
	var native_snapshot := Dictionary(residency.get("native_snapshot", {}))
	for value in Array(native_snapshot.get("page_table", [])):
		var page := Dictionary(value)
		result.push_back(
			"%s|%d|%d"
			% [
				String(page.get("content_identity", "")),
				int(page.get("attribute_upload_count", 0)),
				int(page.get("physical_bytes", 0)),
			]
		)
	result.sort()
	return result


func _telemetry_ready(stats: Dictionary) -> bool:
	if (
		int(stats.get("content_io_started_count", 0)) != EXPECTED_SELECTED
		or int(stats.get("successful_content_io_count", 0)) != EXPECTED_SELECTED
		or int(stats.get("converter_invocation_count", 0)) != EXPECTED_SELECTED
		or int(stats.get("converter_success_count", 0)) != EXPECTED_SELECTED
	):
		return false
	for key: String in [
		"selected_g",
		"eligible_g",
		"decoded_g",
		"ready_g",
		"resident_g",
	]:
		if Array(stats.get(key, [])).size() != EXPECTED_SELECTED:
			return false
	if not Array(stats.get("requested_g", [])).is_empty():
		return false
	var events := Array(stats.get("content_events", []))
	if events.size() != EXPECTED_SELECTED:
		return false
	for value in events:
		var event := Dictionary(value)
		if (
			int(event.get("ticket_id", 0)) <= 0
			or int(event.get("adapter_owner_token", 0)) <= 0
			or int(event.get("tileset_generation", 0))
			!= int(stats.get("feature_tileset_generation", 0))
			or int(event.get("selection_generation", 0))
			!= int(stats.get("selection_generation", 0))
			or not String(
				event.get("converter_content_identity", "")
			).begins_with("legacy-ldg-converter-v1:")
			or not String(event.get("content_identity", "")).begins_with(
				"legacy-ldg-immutable-v1:"
			)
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
		):
			return false
	return true


func _finish(report: Dictionary, failures: Array[String]) -> void:
	report["failures"] = failures
	report["passed"] = failures.is_empty()
	var output_path := OS.get_environment(
		"GDSPATIAL_LEGACY_LDG_RUNTIME_REPORT"
	)
	if output_path.is_empty():
		output_path = ProjectSettings.globalize_path(
			"res://legacy-ldg-runtime-report.json"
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
		% ["PASS" if failures.is_empty() else "FAIL", failures.size()]
	)
	get_tree().quit(0 if failures.is_empty() else 1)
