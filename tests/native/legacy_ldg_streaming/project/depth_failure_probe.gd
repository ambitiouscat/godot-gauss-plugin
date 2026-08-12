extends "res://refinement_probe.gd"

const MAX_FAILURE_FRAMES := 300
const FAILURE_DWELL_FRAMES := 60
const DEPTH1_POSITION := Vector3(
	-28.3318099975586,
	7084.750831604004,
	1_500_176.739151001
)
const DEPTH1_URIS: Array[String] = [
	"14_13479_4529.ply",
	"14_13479_4530.ply",
	"14_13480_4529.ply",
	"14_13480_4530.ply",
]
const FAILURE_URIS := {
	1: "14_13479_4529.ply",
	2: "15_26959_9058.ply",
	3: "16_53919_18117.ply",
	4: "17_107838_36235.ply",
}
const SUPPORTED_MODES: Array[String] = [
	"io",
	"malformed",
	"decode",
	"budget",
	"upload",
	"cancellation",
]


func _ready() -> void:
	call_deferred("_run_depth_failure")


func _run_depth_failure() -> void:
	var failures: Array[String] = []
	var mode := OS.get_environment(
		"GDSPATIAL_LEGACY_LDG_DEPTH_FAILURE_MODE"
	)
	var tree_depth := int(
		OS.get_environment("GDSPATIAL_LEGACY_LDG_TREE_DEPTH")
	)
	var target_uri := String(FAILURE_URIS.get(tree_depth, ""))
	var parent_uris := _parent_uris(tree_depth)
	var incoming_uris := _incoming_uris(tree_depth)
	var report := {
		"schema": "gdspatial-legacy-ldg-depth-failure-v1",
		"source_uri": SOURCE_URI,
		"runtime_process_id": OS.get_process_id(),
		"runtime_run_id": OS.get_environment(
			"GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID"
		),
		"rendering_driver":
			RenderingServer.get_current_rendering_driver_name(),
		"rendering_method":
			RenderingServer.get_current_rendering_method(),
		"mode": mode,
		"tree_depth": tree_depth,
		"target_uri": target_uri,
		"selection_fixture": {
			"profile": OS.get_environment(
				"GDSPATIAL_TEST_SELECTION_FIXTURE_PROFILE"
			),
			"manifest_sha256": OS.get_environment(
				"GDSPATIAL_TEST_SELECTION_FIXTURE_MANIFEST_SHA256"
			),
		},
		"parent_uris": parent_uris,
		"incoming_uris": incoming_uris,
		"root_baseline": {},
		"parent_baseline": {},
		"failure": {},
		"dwell": {},
		"unload": {},
		"failures": failures,
		"passed": false,
	}
	if mode not in SUPPORTED_MODES:
		failures.push_back("unsupported depth failure mode: " + mode)
	if target_uri.is_empty():
		failures.push_back("unsupported tree depth: %d" % tree_depth)
	if not failures.is_empty() or not _create_scene(failures):
		await _finish(report, failures)
		return
	# Level-14 carries a very large legacy geometric error (~18 km). The
	# ordinary 20 km smoke camera therefore refines directly to level-15.
	# Keep the depth-1/no-content-root fixture far enough away to select the
	# actual level-14 set, while retaining a projection ratio accepted by
	# Forward+ for this isolated non-visual failure probe.
	_camera.near = 1.0
	_camera.far = 2_000_000.0

	_tileset = ClassDB.instantiate("GDSpatialTileset3D")
	_tileset.name = "LegacyLdgDepthFailureTileset"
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
		"stats": _bounded_stats(root_stats),
	}
	if (
		not bool(_tileset.call("is_root_ready"))
		or bool(_tileset.call("is_first_content_ready"))
		or int(root_stats.get("content_io_started_count", -1)) != 0
		or Array(root_stats.get("approved_content", [])).size() != 39
	):
		failures.push_back(
			"contentless root baseline violated the lazy-load contract"
		)
	# The view registration itself publishes a sample immediately. Position
	# the camera first so that no deeper keyframe can win a one-frame request
	# race and populate Cesium's cache before this depth's failure injection
	# becomes authoritative.
	_set_camera_position(
		(
			_parent_position(tree_depth)
			if tree_depth > 1
			else _incoming_position(tree_depth)
		)
	)
	if not failures.is_empty() or not _register_view(failures):
		await _finish(report, failures)
		return

	var parent_stats := root_stats
	var parent_residency: Dictionary = {}
	if tree_depth > 1:
		_set_camera_position(_parent_position(tree_depth))
		var parent_result := await _wait_for_committed_set(
			parent_uris,
			MAX_READY_FRAMES
		)
		parent_stats = parent_result.get("stats", {})
		parent_residency = parent_result.get("residency", {})
		var parent_committed := _committed_sources(
			parent_residency,
			Array(parent_stats.get("content_events", []))
		)
		report["parent_baseline"] = {
			"frames": int(parent_result.get("frames", 0)),
			"settled": bool(parent_result.get("settled", false)),
			"committed_sources": parent_committed,
			"stats": _bounded_stats(parent_stats),
			"residency": _bounded_residency(parent_residency),
		}
		for event: Dictionary in Array(
			parent_stats.get("content_events", [])
		):
			if (
				String(event.get("request_cause", ""))
					== "cesium_cached_payload"
				and (
					bool(event.get("failed", false))
					or bool(event.get("cancelled", false))
					or bool(event.get("budget_denied", false))
					or not String(
						event.get("failure_stage", "")
					).is_empty()
				)
			):
				failures.push_back(
					"Cesium cached payload was reported as terminal: %s"
					% String(event.get("source_uri", ""))
				)
		if (
			not bool(parent_result.get("settled", false))
			or parent_committed != parent_uris
		):
			failures.push_back(
				"depth-%d usable parent did not settle: %s"
				% [tree_depth, JSON.stringify(parent_committed)]
			)
	else:
		report["parent_baseline"] = {
			"settled": true,
			"committed_sources": [],
			"stats": _bounded_stats(parent_stats),
			"residency": {},
		}
	if not failures.is_empty():
		await _unload_and_finish(report, failures)
		return

	var before_signature := _work_signature(parent_stats)
	var upload_configuration: Dictionary = {}
	if mode == "upload":
		upload_configuration = await _run_depth_render_operation(
			"configure_upload_failure"
		)
		if not bool(upload_configuration.get("accepted", false)):
			failures.push_back(
				"upload failure hook rejected: %s"
				% JSON.stringify(upload_configuration)
			)
			await _unload_and_finish(report, failures)
			return

	_set_camera_position(_incoming_position(tree_depth))
	if (
		mode == "upload"
		and tree_depth == 4
		and not String(
			report["selection_fixture"].get("profile", "")
		).is_empty()
	):
		upload_configuration["selection_profile"] = (
			report["selection_fixture"]["profile"]
		)
		upload_configuration["manifest_sha256"] = (
			report["selection_fixture"]["manifest_sha256"]
		)
	var failure_frames := 0
	var saw_target_requested := false
	var parent_was_continuous := true
	var last_stats: Dictionary = parent_stats
	var last_residency: Dictionary = parent_residency
	var selection_trace: Array[Dictionary] = []
	if mode == "cancellation":
		while failure_frames < MAX_FAILURE_FRAMES:
			await get_tree().process_frame
			failure_frames += 1
			last_stats = _tileset.call("get_streaming_stats")
			last_residency = _manager_residency()
			selection_trace.push_back(
				_selection_trace_sample(
					failure_frames,
					last_stats,
					last_residency
				)
			)
			saw_target_requested = (
				target_uri
				in _basenames(Array(last_stats.get("requested_g", [])))
			)
			if not _parent_is_continuous(
				tree_depth,
				last_stats,
				last_residency
			):
				parent_was_continuous = false
				break
			if saw_target_requested:
				break
		if not saw_target_requested:
			failures.push_back(
				"cancellation target never entered Cesium requested_g"
			)
		if tree_depth == 1:
			if not bool(_view.call("unregister_view")):
				failures.push_back(
					"depth-1 cancellation could not unregister its view"
				)
		else:
			_set_camera_position(_parent_position(tree_depth))
	else:
		while failure_frames < MAX_FAILURE_FRAMES:
			await get_tree().process_frame
			failure_frames += 1
			last_stats = _tileset.call("get_streaming_stats")
			last_residency = _manager_residency()
			selection_trace.push_back(
				_selection_trace_sample(
					failure_frames,
					last_stats,
					last_residency
				)
			)
			if not _parent_is_continuous(
				tree_depth,
				last_stats,
				last_residency
			):
				parent_was_continuous = false
				break
			if _failure_observed(mode, last_stats, last_residency):
				if _failure_work_quiescent(
					tree_depth,
					parent_uris,
					last_stats,
					last_residency
				):
					break

	var recovery_frames := 0
	while recovery_frames < MAX_FAILURE_FRAMES:
		await get_tree().process_frame
		recovery_frames += 1
		last_stats = _tileset.call("get_streaming_stats")
		last_residency = _manager_residency()
		if not _parent_is_continuous(
			tree_depth,
			last_stats,
			last_residency
		):
			parent_was_continuous = false
			break
		var recovered_sources := _committed_sources(
			last_residency,
			Array(last_stats.get("content_events", []))
		)
		if (
			recovered_sources == parent_uris
			and _failure_work_quiescent(
				tree_depth,
				parent_uris,
				last_stats,
				last_residency
			)
		):
			break

	var dwell_frames := 0
	if parent_was_continuous:
		for _frame in range(FAILURE_DWELL_FRAMES):
			await get_tree().process_frame
			dwell_frames += 1
			last_stats = _tileset.call("get_streaming_stats")
			last_residency = _manager_residency()
			if not _parent_is_continuous(
				tree_depth,
				last_stats,
				last_residency
			):
				parent_was_continuous = false
				break

	var committed_after := _committed_sources(
		last_residency,
		Array(last_stats.get("content_events", []))
	)
	var after_signature := _work_signature(last_stats)
	var native: Dictionary = last_residency.get("native_snapshot", {})
	report["failure"] = {
		"frames": failure_frames,
		"saw_target_requested": saw_target_requested,
		"parent_was_continuous": parent_was_continuous,
		"committed_sources": committed_after,
		"before_signature": before_signature,
		"after_signature": after_signature,
		"upload_configuration": upload_configuration,
		"selection_trace": selection_trace,
		"stats": _bounded_stats(last_stats),
		"residency": _bounded_residency(last_residency),
		"upload_failure_last_injected_identity": String(
			native.get(
				"test_upload_failure_last_injected_identity",
				""
			)
		),
	}
	report["dwell"] = {
		"recovery_frames": recovery_frames,
		"frames": dwell_frames,
		"work_quiescent": _failure_work_quiescent(
			tree_depth,
			parent_uris,
			last_stats,
			last_residency
		),
		"signature": after_signature,
	}

	if not parent_was_continuous:
		failures.push_back(
			"depth-%d lost its usable parent during %s"
			% [tree_depth, mode]
		)
	if tree_depth == 1:
		if (
			bool(_tileset.call("is_first_content_ready"))
			or not committed_after.is_empty()
		):
			failures.push_back(
				"no-content-root failure published empty or partial readiness"
			)
		if (
			mode != "cancellation"
			and not bool(
				last_stats.get(
					"first_content_failure_active",
					false
				)
			)
		):
			failures.push_back(
				"depth-1 first content failure was not explicit"
			)
	elif (
		committed_after != parent_uris
		or not bool(_tileset.call("is_first_content_ready"))
	):
		failures.push_back(
			"depth-%d did not retain its exact usable ancestor"
			% tree_depth
		)
	if mode == "cancellation":
		if not saw_target_requested:
			failures.push_back(
				"cancellation did not exercise the target ticket"
			)
	elif not _failure_observed(mode, last_stats, last_residency):
		failures.push_back(
			"depth-%d %s failure was not observed"
			% [tree_depth, mode]
		)
	if (
		int(last_stats.get("content_io_started_count", 0))
		- int(parent_stats.get("content_io_started_count", 0))
		>= 39
	):
		failures.push_back(
			"failure path scheduled the full 39-URI closure"
		)
	if int(last_stats.get("duplicate_content_request_count", -1)) != 0:
		failures.push_back(
			"failure path repeated an immutable content request"
		)
	if not _failure_work_quiescent(
		tree_depth,
		parent_uris,
		last_stats,
		last_residency
	):
		failures.push_back(
			"failure path did not drain to its retained-parent baseline"
		)
	if mode == "upload" and (
		int(native.get("test_upload_failure_injected", 0)) != 1
		or String(
			native.get(
				"test_upload_failure_last_injected_identity",
				""
			)
		).is_empty()
	):
		failures.push_back(
			"upload failure was not bound to exactly one real identity"
		)
	_validate_stage_signature(
		mode,
		parent_stats,
		last_stats,
		failures
	)
	await _unload_and_finish(report, failures)


func _parent_uris(tree_depth: int) -> Array[String]:
	match tree_depth:
		2:
			return DEPTH1_URIS
		3:
			return FAR_URIS
		4:
			return MID_URIS
	return []


func _incoming_uris(tree_depth: int) -> Array[String]:
	match tree_depth:
		1:
			return DEPTH1_URIS
		2:
			return FAR_URIS
		3:
			return MID_URIS
		4:
			return NEAR_URIS
	return []


func _parent_position(tree_depth: int) -> Vector3:
	match tree_depth:
		2:
			return DEPTH1_POSITION
		3:
			return Vector3(TRACE_KEYFRAMES[0]["position"])
		4:
			return Vector3(TRACE_KEYFRAMES[1]["position"])
	return DEPTH1_POSITION


func _incoming_position(tree_depth: int) -> Vector3:
	match tree_depth:
		1:
			return DEPTH1_POSITION
		2:
			return Vector3(TRACE_KEYFRAMES[0]["position"])
		3:
			return Vector3(TRACE_KEYFRAMES[1]["position"])
		4:
			return Vector3(TRACE_KEYFRAMES[2]["position"])
	return DEPTH1_POSITION


func _set_camera_position(position: Vector3) -> void:
	_camera.global_position = position
	_camera.look_at(CAMERA_TARGET, Vector3.UP)
	_camera.force_update_transform()


func _wait_for_committed_set(
	expected: Array[String],
	maximum_frames: int
) -> Dictionary:
	var stats: Dictionary = {}
	var residency: Dictionary = {}
	for frame in range(1, maximum_frames + 1):
		await get_tree().process_frame
		stats = _tileset.call("get_streaming_stats")
		residency = _manager_residency()
		if (
			_basename_set(stats, "selected_g") == expected
			and _basename_set(stats, "ready_g") == expected
			and _basename_set(stats, "resident_g") == expected
			and Array(stats.get("requested_g", [])).is_empty()
			and _committed_sources(
				residency,
				Array(stats.get("content_events", []))
			) == expected
		):
			return {
				"settled": true,
				"frames": frame,
				"stats": stats,
				"residency": residency,
			}
	return {
		"settled": false,
		"frames": maximum_frames,
		"stats": stats,
		"residency": residency,
	}


func _basename_set(stats: Dictionary, key: String) -> Array[String]:
	return _basenames(Array(stats.get(key, [])))


func _parent_is_continuous(
	tree_depth: int,
	stats: Dictionary,
	residency: Dictionary
) -> bool:
	var committed := _committed_sources(
		residency,
		Array(stats.get("content_events", []))
	)
	if tree_depth == 1:
		return committed.is_empty() and not bool(
			_tileset.call("is_first_content_ready")
		)
	if not bool(_tileset.call("is_first_content_ready")):
		return false
	for ancestor_set: Array[String] in _allowed_ancestor_sets(
		tree_depth
	):
		if committed == ancestor_set:
			return true
	return false


func _allowed_ancestor_sets(tree_depth: int) -> Array:
	var result: Array = []
	if tree_depth >= 2:
		result.push_back(DEPTH1_URIS)
	if tree_depth >= 3:
		result.push_back(FAR_URIS)
	if tree_depth >= 4:
		result.push_back(MID_URIS)
	return result


func _failure_observed(
	mode: String,
	stats: Dictionary,
	residency: Dictionary
) -> bool:
	if mode == "budget":
		return int(stats.get("budget_denials", 0)) > 0
	if mode == "upload":
		var native: Dictionary = residency.get("native_snapshot", {})
		return int(native.get("test_upload_failure_injected", 0)) > 0
	return int(stats.get("failed_tiles", 0)) > 0


func _failure_work_quiescent(
	tree_depth: int,
	parent_uris: Array[String],
	stats: Dictionary,
	residency: Dictionary
) -> bool:
	var native: Dictionary = residency.get("native_snapshot", {})
	var expected_pages := parent_uris.size()
	if tree_depth == 1:
		expected_pages = 0
	var page_count := (
		0 if residency.is_empty()
		else int(residency.get("page_count", -1))
	)
	var retiring_page_count := (
		0 if residency.is_empty()
		else int(residency.get("retiring_page_count", -1))
	)
	var pending_completion_proofs := (
		0 if native.is_empty()
		else int(native.get("pending_completion_proofs", -1))
	)
	var physical_resident_page_count := (
		0 if native.is_empty()
		else int(native.get("physical_resident_page_count", -1))
	)
	var bound_content_tickets := int(
		stats.get("bound_content_tickets", -1)
	)
	var committed := _committed_sources(
		residency,
		Array(stats.get("content_events", []))
	)
	var retained_ancestor_without_ticket := (
		tree_depth > 1
		and bound_content_tickets == 0
		and committed == parent_uris
		and bool(
			(
				residency.get("latest_telemetry", {}) as Dictionary
			).get("retained_previous_submission", false)
		)
	)
	return (
		int(stats.get("loading_tiles", -1)) == 0
		and Array(stats.get("requested_g", [])).is_empty()
		and int(stats.get("pending_predecode_budget_leases", -1)) == 0
		and int(stats.get("reserved_content_tickets", -1)) == 0
		and (
			bound_content_tickets == expected_pages
			or retained_ancestor_without_ticket
		)
		and page_count == expected_pages
		and physical_resident_page_count == expected_pages
		and retiring_page_count == 0
		and pending_completion_proofs == 0
	)


func _validate_stage_signature(
	mode: String,
	before: Dictionary,
	after: Dictionary,
	failures: Array[String]
) -> void:
	var io_delta := (
		int(after.get("content_io_started_count", 0))
		- int(before.get("content_io_started_count", 0))
	)
	var success_delta := (
		int(after.get("successful_content_io_count", 0))
		- int(before.get("successful_content_io_count", 0))
	)
	var converter_delta := (
		int(after.get("converter_invocation_count", 0))
		- int(before.get("converter_invocation_count", 0))
	)
	var converter_success_delta := (
		int(after.get("converter_success_count", 0))
		- int(before.get("converter_success_count", 0))
	)
	if io_delta <= 0:
		failures.push_back(mode + " did not enter selected content I/O")
	if mode == "io" and success_delta >= io_delta:
		failures.push_back("scripted I/O failure returned a successful body")
	elif mode == "malformed" and (
		int(after.get("predecode_profile_rejections", 0))
		<= int(before.get("predecode_profile_rejections", 0))
		or converter_delta >= success_delta
	):
		failures.push_back(
			"malformed PLY did not fail before converter decode"
		)
	elif mode == "decode" and converter_success_delta >= converter_delta:
		failures.push_back(
			"scripted converter failure did not fail one decode"
		)
	elif mode == "budget" and (
		int(after.get("budget_denials", 0))
		<= int(before.get("budget_denials", 0))
	):
		failures.push_back("budget scenario did not deny admission")


func _work_signature(stats: Dictionary) -> Dictionary:
	return {
		"content_io_started_count":
			int(stats.get("content_io_started_count", -1)),
		"successful_content_io_count":
			int(stats.get("successful_content_io_count", -1)),
		"converter_invocation_count":
			int(stats.get("converter_invocation_count", -1)),
		"converter_success_count":
			int(stats.get("converter_success_count", -1)),
		"predecode_profile_rejections":
			int(stats.get("predecode_profile_rejections", -1)),
		"budget_denials": int(stats.get("budget_denials", -1)),
		"manager_selected_set_failures":
			int(stats.get("manager_selected_set_failures", -1)),
		"duplicate_content_request_count":
			int(stats.get("duplicate_content_request_count", -1)),
	}


func _bounded_stats(stats: Dictionary) -> Dictionary:
	var result := _work_signature(stats)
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
		result[key] = _basenames(Array(stats.get(key, [])))
	for key: String in [
		"selected_tiles",
		"resident_tiles",
		"loading_tiles",
		"failed_tiles",
		"cpu_bytes",
		"gpu_bytes",
		"staging_bytes",
		"transition_bytes",
		"pending_predecode_budget_leases",
		"reserved_content_tickets",
		"bound_content_tickets",
		"terminal_content_tickets",
		"render_ready_publications",
		"cesium_worker_tile_load_queue",
		"cesium_main_tile_load_queue",
		"cesium_maximum_depth_visited",
		"cesium_last_view_update_result",
		"work_active_worker",
		"work_active_main",
		"work_active_render",
		"work_active_device",
		"cesium_tree_tile_count",
		"cesium_tree_leaf_count",
		"cesium_tree_maximum_depth",
		"cesium_root_child_count",
		"cesium_loaded_tile_count",
		"cesium_total_data_bytes",
		"cesium_tiles_visited",
	]:
		result[key] = int(stats.get(key, -1))
	for key: String in [
		"state",
		"root_metadata_ready",
		"source_profile_id",
		"feature_contract_id",
		"selection_generation",
	]:
		result[key] = stats.get(key)
	for key: String in [
		"cesium_view_position_x",
		"cesium_view_position_y",
		"cesium_view_position_z",
		"cesium_view_direction_x",
		"cesium_view_direction_y",
		"cesium_view_direction_z",
		"cesium_viewport_width",
		"cesium_viewport_height",
		"cesium_selected_minimum_sse",
		"cesium_selected_maximum_sse",
	]:
		result[key] = float(stats.get(key, NAN))
	result["cesium_selection_load_progress_complete"] = bool(
		stats.get(
			"cesium_selection_load_progress_complete",
			false
		)
	)
	result["root_ready"] = bool(_tileset.call("is_root_ready"))
	result["first_content_ready"] = bool(
		_tileset.call("is_first_content_ready")
	)
	result["first_content_failure_active"] = bool(
		stats.get("first_content_failure_active", false)
	)
	result["first_content_failure_code"] = String(
		stats.get("first_content_failure_code", "")
	)
	result["selected_set_content_failure_latched"] = bool(
		stats.get(
			"selected_set_content_failure_latched",
			false
		)
	)
	result["last_error"] = _tileset.call("get_last_error")
	result["content_events"] = _canonical_events(
		Array(stats.get("content_events", []))
	)
	return result


func _selection_trace_sample(
	frame: int,
	stats: Dictionary,
	residency: Dictionary
) -> Dictionary:
	return {
		"frame": frame,
		"camera_position": _camera.global_position,
		"selected_g": _basenames(
			Array(stats.get("selected_g", []))
		),
		"requested_g": _basenames(
			Array(stats.get("requested_g", []))
		),
		"committed_sources": _committed_sources(
			residency,
			Array(stats.get("content_events", []))
		),
		"content_io_started_count":
			int(stats.get("content_io_started_count", -1)),
		"loading_tiles": int(stats.get("loading_tiles", -1)),
		"last_view_update_result": int(
			stats.get("cesium_last_view_update_result", -1)
		),
		"work_active_worker":
			int(stats.get("work_active_worker", -1)),
		"work_active_main":
			int(stats.get("work_active_main", -1)),
		"work_active_render":
			int(stats.get("work_active_render", -1)),
		"work_active_device":
			int(stats.get("work_active_device", -1)),
		"worker_queue": int(
			stats.get("cesium_worker_tile_load_queue", -1)
		),
		"main_queue": int(
			stats.get("cesium_main_tile_load_queue", -1)
		),
		"maximum_depth_visited": int(
			stats.get("cesium_maximum_depth_visited", -1)
		),
		"tree_tile_count": int(
			stats.get("cesium_tree_tile_count", -1)
		),
		"tree_maximum_depth": int(
			stats.get("cesium_tree_maximum_depth", -1)
		),
		"loaded_tile_count": int(
			stats.get("cesium_loaded_tile_count", -1)
		),
		"total_data_bytes": int(
			stats.get("cesium_total_data_bytes", -1)
		),
		"tiles_visited": int(
			stats.get("cesium_tiles_visited", -1)
		),
		"view_position": [
			float(stats.get("cesium_view_position_x", NAN)),
			float(stats.get("cesium_view_position_y", NAN)),
			float(stats.get("cesium_view_position_z", NAN)),
		],
		"view_direction": [
			float(stats.get("cesium_view_direction_x", NAN)),
			float(stats.get("cesium_view_direction_y", NAN)),
			float(stats.get("cesium_view_direction_z", NAN)),
		],
		"viewport": [
			float(stats.get("cesium_viewport_width", NAN)),
			float(stats.get("cesium_viewport_height", NAN)),
		],
		"selected_minimum_sse": float(
			stats.get("cesium_selected_minimum_sse", NAN)
		),
		"selected_maximum_sse": float(
			stats.get("cesium_selected_maximum_sse", NAN)
		),
		"load_progress_complete": bool(
			stats.get(
				"cesium_selection_load_progress_complete",
				false
			)
		),
	}


func _run_depth_render_operation(operation: String) -> Dictionary:
	if _render_operation_pending:
		return {
			"accepted": false,
			"status": "RENDER_OPERATION_ALREADY_PENDING",
		}
	_render_operation_pending = true
	_render_operation_result = {}
	RenderingServer.call_on_render_thread(
		_execute_depth_render_operation.bind(operation)
	)
	var frames := 0
	while _render_operation_pending and frames < 600:
		await get_tree().process_frame
		frames += 1
	if _render_operation_pending:
		_render_operation_pending = false
		return {
			"accepted": false,
			"status": "RENDER_OPERATION_TIMEOUT",
		}
	return _render_operation_result.duplicate(true)


func _execute_depth_render_operation(operation: String) -> void:
	var result := {
		"accepted": false,
		"status": "NATIVE_RUNTIME_MISSING",
	}
	if Engine.has_singleton(&"GDSpatialGaussianRuntimeInternal"):
		var runtime = Engine.get_singleton(
			&"GDSpatialGaussianRuntimeInternal"
		)
		if operation == "configure_upload_failure":
			result = runtime.call(
				&"configure_upload_failure_for_test",
				"*",
				1
			)
		else:
			result = {
				"accepted": false,
				"status": "UNKNOWN_RENDER_OPERATION",
			}
	call_deferred("_complete_render_test_operation", result)
