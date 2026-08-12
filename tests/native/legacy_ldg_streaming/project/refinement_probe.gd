extends "res://trace_probe.gd"

const REPLACEMENT_DELAY_FRAMES := 30
const MAX_REFINEMENT_FRAMES := 600

var _render_operation_pending := false
var _render_operation_result: Dictionary = {}


func _ready() -> void:
	call_deferred("_run_refinement")


func _run_refinement() -> void:
	var failures: Array[String] = []
	var report := {
		"schema": "gdspatial-legacy-ldg-refinement-v1",
		"source_uri": SOURCE_URI,
		"runtime_process_id": OS.get_process_id(),
		"runtime_run_id": OS.get_environment(
			"GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID"
		),
		"rendering_driver":
			RenderingServer.get_current_rendering_driver_name(),
		"rendering_method":
			RenderingServer.get_current_rendering_method(),
		"replacement_delay_frames": REPLACEMENT_DELAY_FRAMES,
		"root_baseline": {},
		"parent_baseline": {},
		"delayed_replacement": {},
		"settled_replacement": {},
		"unload": {},
		"failures": failures,
		"passed": false,
	}
	if not _create_scene(failures):
		await _finish(report, failures)
		return

	_tileset = ClassDB.instantiate("GDSpatialTileset3D")
	_tileset.name = "LegacyLdgRefinementTileset"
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
		"first_content_ready":
			bool(_tileset.call("is_first_content_ready")),
		"approved_content_count":
			Array(root_stats.get("approved_content", [])).size(),
		"content_io_started_count":
			int(root_stats.get("content_io_started_count", -1)),
	}
	if (
		not bool(_tileset.call("is_root_ready"))
		or bool(_tileset.call("is_first_content_ready"))
		or Array(root_stats.get("approved_content", [])).size() != 39
		or int(root_stats.get("content_io_started_count", -1)) != 0
	):
		failures.push_back(
			"contentless root baseline violated the lazy-load contract"
		)
	if not failures.is_empty() or not _register_view(failures):
		await _finish(report, failures)
		return

	_camera.global_position = Vector3(
		TRACE_KEYFRAMES[0]["position"]
	)
	_camera.look_at(CAMERA_TARGET, Vector3.UP)
	_camera.force_update_transform()
	var far_result := await _wait_for_keyframe(
		FAR_URIS,
		5,
		MAX_READY_FRAMES
	)
	var far_stats: Dictionary = far_result.get("stats", {})
	var far_render_result := await _wait_for_committed_sources(
		FAR_URIS,
		Array(far_stats.get("content_events", [])),
		MAX_REFINEMENT_FRAMES
	)
	var far_residency: Dictionary = far_render_result.get(
		"residency",
		{}
	)
	var far_committed := _committed_sources(
		far_residency,
		Array(far_stats.get("content_events", []))
	)
	report["parent_baseline"] = {
		"frames": int(far_result.get("frames", 0)),
		"render_frames": int(
			far_render_result.get("frames", 0)
		),
		"settled": bool(far_result.get("settled", false)),
		"render_settled": bool(
			far_render_result.get("settled", false)
		),
		"selected_g": _basenames(
			Array(far_stats.get("selected_g", []))
		),
		"settlement_diagnostics":
			_settlement_diagnostics(far_stats),
		"committed_sources": far_committed,
		"residency": _bounded_residency(far_residency),
	}
	if (
		not bool(far_result.get("settled", false))
		or not bool(far_render_result.get("settled", false))
		or far_committed != FAR_URIS
	):
		failures.push_back(
			"far parent generation did not become the committed usable set"
		)
	if not failures.is_empty():
		await _unload_and_finish(report, failures)
		return

	var configured := await _run_render_test_operation(
		"configure_completion_delay",
		REPLACEMENT_DELAY_FRAMES
	)
	if not bool(configured.get("accepted", false)):
		failures.push_back(
			"completion delay hook rejected: %s"
			% JSON.stringify(configured)
		)
		await _unload_and_finish(report, failures)
		return

	_camera.global_position = Vector3(
		TRACE_KEYFRAMES[1]["position"]
	)
	_camera.look_at(CAMERA_TARGET, Vector3.UP)
	_camera.force_update_transform()

	var held_drawn_frame_modes: Dictionary = {}
	var sampled_held_frames := 0
	var minimum_emitted_pairs := 0x7fffffff
	var maximum_loading := 0
	var maximum_request_concurrency := 0
	var maximum_retained_submission_count := 0
	var first_held_drawn_frame := -1
	var last_held_drawn_frame := -1
	var post_switch_held_drawn_frames: Dictionary = {}
	var sampled_post_switch_held_frames := 0
	var last_unusable_held_render: Dictionary = {}
	var last_stats: Dictionary = {}
	var last_residency: Dictionary = {}
	var settled := false
	var refinement_frames := 0
	while (
		refinement_frames < MAX_REFINEMENT_FRAMES
		and int(_tileset.call("get_streaming_state")) != 4
	):
		await get_tree().process_frame
		refinement_frames += 1
		var pumped := await _run_render_test_operation(
			"pump_completion_delay",
			0
		)
		if not bool(pumped.get("accepted", false)):
			failures.push_back(
				"completion delay pump rejected: %s"
				% JSON.stringify(pumped)
			)
			break
		last_stats = _tileset.call("get_streaming_stats")
		last_residency = _manager_residency()
		maximum_loading = maxi(
			maximum_loading,
			int(last_stats.get("loading_tiles", 0))
		)
		maximum_request_concurrency = maxi(
			maximum_request_concurrency,
			int(last_stats.get("request_concurrency_peak", 0))
		)
		maximum_retained_submission_count = maxi(
			maximum_retained_submission_count,
			int(
				last_residency.get(
					"retained_submission_count",
					0
				)
			)
		)
		var native: Dictionary = last_residency.get(
			"native_snapshot",
			{}
		)
		var held_upload_readiness := 0
		for held_value: Variant in Array(
			native.get("test_held_completion_entries", [])
		):
			var held := Dictionary(held_value)
			if String(held.get("purpose", "")) == "upload_readiness":
				held_upload_readiness += 1
		if held_upload_readiness > 0:
			var drawn_frame := Engine.get_frames_drawn()
			var held_render := _classify_held_parent_render(
				last_residency,
				Array(last_stats.get("content_events", []))
			)
			var committed: Array[String] = _string_array(
				held_render.get("committed_sources", [])
			)
			# A held upload proof can outlive the atomic FAR -> MID switch
			# when it belongs to an unrelated prefetch/cache admission. The
			# parent-retention oracle ends at the first exact committed MID
			# set; those later proofs remain diagnostic but cannot redefine a
			# successful replacement as a lost FAR submission.
			if (
				committed == MID_URIS
				and bool(
					held_render.get(
						"committed_view_complete",
						false
					)
				)
			):
				post_switch_held_drawn_frames[drawn_frame] = true
				sampled_post_switch_held_frames += 1
			else:
				sampled_held_frames += 1
				if first_held_drawn_frame < 0:
					first_held_drawn_frame = drawn_frame
				last_held_drawn_frame = drawn_frame
				var held_mode := String(
					held_render.get("mode", "unusable")
				)
				minimum_emitted_pairs = mini(
					minimum_emitted_pairs,
					int(held_render.get("emitted_pairs", 0))
				)
				if held_drawn_frame_modes.has(drawn_frame):
					if String(
						held_drawn_frame_modes[drawn_frame]
					) != held_mode:
						held_drawn_frame_modes[drawn_frame] = (
							"unusable"
						)
				else:
					held_drawn_frame_modes[drawn_frame] = held_mode
				if held_mode == "unusable":
					last_unusable_held_render = (
						held_render.get("diagnostic", {}) as Dictionary
					).duplicate(true)
					last_unusable_held_render["drawn_frame"] = drawn_frame
		if (
			_trace_keyframe_settled(last_stats, MID_URIS, 13)
			and int(
				(last_residency.get(
					"native_snapshot",
					{}
				) as Dictionary).get(
					"test_held_completion_proofs",
					-1
				)
			) == 0
		):
			settled = true
			break

	var held_count := held_drawn_frame_modes.size()
	var normal_held_count := 0
	var fallback_held_count := 0
	var unusable_held_count := 0
	for mode_value: Variant in held_drawn_frame_modes.values():
		var mode := String(mode_value)
		if mode == "normal":
			normal_held_count += 1
		elif mode == "fallback":
			fallback_held_count += 1
		else:
			unusable_held_count += 1
	var held_span := (
		0 if first_held_drawn_frame < 0
		else last_held_drawn_frame - first_held_drawn_frame + 1
	)
	var committed_after := _committed_sources(
		last_residency,
		Array(last_stats.get("content_events", []))
	)
	report["delayed_replacement"] = {
		"frames": refinement_frames,
		"held_rendered_frame_count": held_count,
		"held_rendered_frame_span": held_span,
		"normal_active_rendered_frame_count": normal_held_count,
		"retained_fallback_rendered_frame_count":
			fallback_held_count,
		"unusable_rendered_frame_count": unusable_held_count,
		"post_switch_held_rendered_frame_count":
			post_switch_held_drawn_frames.size(),
		"sampled_held_frames": sampled_held_frames,
		"sampled_post_switch_held_frames":
			sampled_post_switch_held_frames,
		"first_held_drawn_frame": first_held_drawn_frame,
		"last_held_drawn_frame": last_held_drawn_frame,
		"minimum_emitted_pairs": (
			0 if minimum_emitted_pairs == 0x7fffffff
			else minimum_emitted_pairs
		),
		"maximum_loading": maximum_loading,
		"maximum_request_concurrency": maximum_request_concurrency,
		"maximum_retained_submission_count":
			maximum_retained_submission_count,
		"parent_sources": FAR_URIS,
		"last_unusable_held_render":
			last_unusable_held_render,
		"native": _bounded_native(
			last_residency.get("native_snapshot", {})
		),
	}
	report["settled_replacement"] = {
		"settled": settled,
		"selected_g": _basenames(
			Array(last_stats.get("selected_g", []))
		),
		"committed_sources": committed_after,
		"retiring_g": _basenames(
			Array(last_stats.get("retiring_g", []))
		),
		"settlement_diagnostics":
			_settlement_diagnostics(last_stats),
		"residency": _bounded_residency(last_residency),
	}
	if held_span < REPLACEMENT_DELAY_FRAMES:
		failures.push_back(
			(
				"replacement retained the parent for only "
				+ "%d rendered frames"
			)
			% held_span
		)
	if unusable_held_count > 0:
		failures.push_back(
			(
				"usable parent submission was lost in "
				+ "%d delayed-replacement drawn frames"
			)
			% unusable_held_count
		)
	if maximum_request_concurrency > 8:
		failures.push_back(
			"replacement exceeded request concurrency: %d"
			% maximum_request_concurrency
		)
	if (
		not settled
		or committed_after != MID_URIS
		or int(last_stats.get("content_io_started_count", -1)) != 13
		or int(last_stats.get("successful_content_io_count", -1)) != 13
		or int(last_stats.get("converter_invocation_count", -1)) != 13
		or int(last_stats.get("converter_success_count", -1)) != 13
	):
		failures.push_back(
			"delayed replacement did not settle atomically to the mid set"
		)

	await _unload_and_finish(report, failures)


func _classify_held_parent_render(
	residency: Dictionary,
	events: Array
) -> Dictionary:
	var committed := _committed_sources(residency, events)
	var committed_views: Array = residency.get("committed_views", [])
	var committed_view_complete := (
		committed_views.size() == 1
		and bool(
			(committed_views[0] as Dictionary).get(
				"committed",
				false
			)
		)
		and bool(
			(committed_views[0] as Dictionary).get(
				"has_complete_submission",
				false
			)
		)
	)
	var telemetry: Dictionary = residency.get("latest_telemetry", {})
	var transition: Dictionary = residency.get("transition", {})
	var transition_current: Dictionary = transition.get("current", {})
	var native: Dictionary = residency.get("native_snapshot", {})
	var transition_inactive := (
		not bool(transition.get("active", false))
		and transition_current.is_empty()
		and not bool(native.get("transition_active", false))
		and int(native.get("active_transition_count", -1)) == 0
	)
	var retained_previous := bool(
		telemetry.get("retained_previous_submission", false)
	)
	var retained_refreshed := bool(
		telemetry.get("retained_render_refreshed", false)
	)
	var normal_requested := int(telemetry.get("requested_pairs", 0))
	var normal_admitted := int(telemetry.get("admitted_pairs", 0))
	var normal_emitted := int(telemetry.get("emitted_pairs", 0))
	var normal_rejected := int(telemetry.get("rejected_pairs", 0))
	var fallback_emitted := int(
		telemetry.get("retained_requested_pairs", 0)
	)

	# The upload-completion hook is observed on the native render side before
	# the main-thread selected-set publication is guaranteed to arrive. Until
	# it does, the exact FAR generation can still be rendered normally.
	var normal_active_render := (
		committed == FAR_URIS
		and committed_view_complete
		and transition_inactive
		and bool(telemetry.get("accepted", false))
		and String(telemetry.get("error_id", "")).is_empty()
		and not retained_previous
		and not retained_refreshed
		and normal_requested > 0
		and normal_admitted == normal_requested
		and normal_emitted == normal_requested
		and normal_rejected == 0
		and int(telemetry.get("flags", -1)) == 0
	)
	# After the renderer observes an incomplete replacement, it must refresh
	# the same complete FAR submission. retained_render_refreshed is emitted
	# only after that fallback render's admission was accepted.
	var retained_fallback := (
		committed == FAR_URIS
		and committed_view_complete
		and transition_inactive
		and not bool(telemetry.get("accepted", true))
		and not String(telemetry.get("error_id", "")).is_empty()
		and retained_previous
		and retained_refreshed
		and fallback_emitted > 0
	)
	var mode := "unusable"
	var emitted_pairs := 0
	if normal_active_render:
		mode = "normal"
		emitted_pairs = normal_emitted
	elif retained_fallback:
		mode = "fallback"
		emitted_pairs = fallback_emitted
	return {
		"mode": mode,
		"emitted_pairs": emitted_pairs,
		"committed_sources": committed,
		"committed_view_complete": committed_view_complete,
		"diagnostic": {
			"committed_sources": committed,
			"committed_view_complete": committed_view_complete,
			"telemetry_accepted":
				bool(telemetry.get("accepted", false)),
			"telemetry_error_id":
				String(telemetry.get("error_id", "")),
			"requested_pairs": normal_requested,
			"admitted_pairs": normal_admitted,
			"emitted_pairs": normal_emitted,
			"rejected_pairs": normal_rejected,
			"flags": int(telemetry.get("flags", -1)),
			"retained_previous_submission": retained_previous,
			"retained_render_refreshed": retained_refreshed,
			"retained_requested_pairs": fallback_emitted,
			"transition_active":
				bool(transition.get("active", false)),
			"transition_stage":
				String(transition_current.get("stage", "")),
			"native_transition_active":
				bool(native.get("transition_active", false)),
			"native_active_transition_count":
				int(native.get("active_transition_count", -1)),
		},
	}


func _wait_for_keyframe(
	expected: Array[String],
	expected_io: int,
	maximum_frames: int
) -> Dictionary:
	var stats: Dictionary = {}
	for frame in range(1, maximum_frames + 1):
		await get_tree().process_frame
		stats = _tileset.call("get_streaming_stats")
		if _trace_keyframe_settled(stats, expected, expected_io):
			return {
				"settled": true,
				"frames": frame,
				"stats": stats,
			}
	# The feature adapter publishes Tileset telemetry on the main thread and
	# the compositor commits the matching pages on the render thread. If the
	# final content finishes at the frame limit, give both snapshots one
	# bounded synchronization frame before classifying the run.
	await get_tree().process_frame
	stats = _tileset.call("get_streaming_stats")
	return {
		"settled":
			_trace_keyframe_settled(stats, expected, expected_io),
		"frames": maximum_frames + 1,
		"stats": stats,
	}


func _wait_for_committed_sources(
	expected: Array[String],
	events: Array,
	maximum_frames: int
) -> Dictionary:
	var residency: Dictionary = {}
	for frame in range(1, maximum_frames + 1):
		await get_tree().process_frame
		residency = _manager_residency()
		if _committed_sources(residency, events) == expected:
			return {
				"settled": true,
				"frames": frame,
				"residency": residency,
			}
	return {
		"settled": false,
		"frames": maximum_frames,
		"residency": residency,
	}


func _settlement_diagnostics(stats: Dictionary) -> Dictionary:
	var result := {
		"content_io_started_count":
			int(stats.get("content_io_started_count", -1)),
		"successful_content_io_count":
			int(stats.get("successful_content_io_count", -1)),
		"converter_invocation_count":
			int(stats.get("converter_invocation_count", -1)),
		"converter_success_count":
			int(stats.get("converter_success_count", -1)),
		"duplicate_content_request_count":
			int(stats.get("duplicate_content_request_count", -1)),
		"loading_tiles": int(stats.get("loading_tiles", -1)),
		"budget_denials": int(stats.get("budget_denials", -1)),
		"content_events": _canonical_events(
			Array(stats.get("content_events", []))
		),
	}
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
	return result


func _manager_residency() -> Dictionary:
	var manager = GaussianRenderManagerScript.get_instance()
	return (
		manager.get_residency_snapshot()
		if manager != null
		else {}
	)


func _committed_sources(
	residency: Dictionary,
	events: Array
) -> Array[String]:
	var source_by_identity: Dictionary = {}
	for value: Variant in events:
		var event := Dictionary(value)
		var identity := String(event.get("content_identity", ""))
		if not identity.is_empty():
			source_by_identity[identity] = String(
				event.get("source_uri", "")
			).get_file()
	var committed: Array[String] = []
	var views: Array = residency.get("committed_views", [])
	if views.size() != 1:
		return committed
	for identity_value: Variant in (
		(views[0] as Dictionary).get("content_identities", [])
	):
		var page_identity := String(identity_value)
		for source_identity_value: Variant in source_by_identity.keys():
			var source_identity := String(source_identity_value)
			if (
				page_identity == source_identity
				or page_identity.begins_with(source_identity + "-")
			):
				committed.push_back(
					String(source_by_identity[source_identity])
				)
				break
	committed.sort()
	return committed


func _bounded_residency(residency: Dictionary) -> Dictionary:
	var native: Dictionary = residency.get("native_snapshot", {})
	var transition: Dictionary = residency.get("transition", {})
	var current_transition: Dictionary = transition.get("current", {})
	return {
		"page_count": int(residency.get("page_count", -1)),
		"ready_page_count":
			int(residency.get("ready_page_count", -1)),
		"retiring_page_count":
			int(residency.get("retiring_page_count", -1)),
		"retiring_pages":
			Array(residency.get("retiring_pages", [])).duplicate(true),
		"retained_submission_count":
			int(residency.get("retained_submission_count", -1)),
		"committed_views":
			Array(residency.get("committed_views", [])).duplicate(true),
		"latest_telemetry":
			Dictionary(residency.get("latest_telemetry", {})).duplicate(true),
		"transition": {
			"active": bool(transition.get("active", false)),
			"stage": String(current_transition.get("stage", "")),
			"identity": String(current_transition.get("identity", "")),
			"selection_generation":
				int(current_transition.get("selection_generation", 0)),
			"incoming_page_ids": Array(
				Dictionary(
					current_transition.get("incoming_page_ids", {})
				).keys()
			),
			"outgoing_page_ids": Array(
				Dictionary(
					current_transition.get("outgoing_page_ids", {})
				).keys()
			),
			"retirement_keys": Array(
				Dictionary(
					current_transition.get("retirement_keys", {})
				).keys()
			),
			"reservation_count":
				int(transition.get("reservation_count", -1)),
			"commit_count":
				int(transition.get("commit_count", -1)),
			"completion_count":
				int(transition.get("completion_count", -1)),
			"cancellation_count":
				int(transition.get("cancellation_count", -1)),
			"failure_count":
				int(transition.get("failure_count", -1)),
		},
		"native": _bounded_native(native),
	}


func _bounded_native(native_value: Variant) -> Dictionary:
	var native := Dictionary(native_value)
	return {
		"page_count": int(native.get("page_count", -1)),
		"physical_resident_page_count":
			int(native.get("physical_resident_page_count", -1)),
		"physical_retiring_page_count":
			int(native.get("physical_retiring_page_count", -1)),
		"pending_completion_proofs":
			int(native.get("pending_completion_proofs", -1)),
		"queued_retirements":
			int(native.get("queued_retirements", -1)),
		"completion_callbacks":
			int(native.get("completion_callbacks", -1)),
		"rejected_completion_proofs":
			int(native.get("rejected_completion_proofs", -1)),
		"stale_completion_callbacks":
			int(native.get("stale_completion_callbacks", -1)),
		"test_held_completion_proofs":
			int(native.get("test_held_completion_proofs", -1)),
		"test_held_completion_entries":
			Array(
				native.get("test_held_completion_entries", [])
			).duplicate(true),
		"transition_active":
			bool(native.get("transition_active", false)),
		"transition_identity":
			String(native.get("transition_identity", "")),
		"active_transition_count":
			int(native.get("active_transition_count", -1)),
		"staging_committed_bytes":
			int(native.get("staging_committed_bytes", -1)),
	}


func _run_render_test_operation(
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
		_execute_render_test_operation.bind(operation, frames)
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


func _execute_render_test_operation(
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


func _unload_and_finish(
	report: Dictionary,
	failures: Array[String]
) -> void:
	var accepted := bool(_tileset.call("unload"))
	var frames := 0
	while (
		frames < MAX_UNLOAD_FRAMES
	):
		await get_tree().process_frame
		frames += 1
		var pump := await _run_render_test_operation(
			"pump_completion_delay",
			0
		)
		if not bool(pump.get("accepted", false)):
			failures.push_back(
				"unload completion-delay pump rejected: %s"
				% JSON.stringify(pump)
			)
			break
		var current_residency := _manager_residency()
		var current_native: Dictionary = current_residency.get(
			"native_snapshot",
			{}
		)
		if (
			int(_tileset.call("get_streaming_state")) == 0
			and (
				current_residency.is_empty()
				or (
					int(current_residency.get("page_count", -1)) == 0
					and int(
						current_residency.get(
							"retiring_page_count",
							-1
						)
					) == 0
					and int(current_native.get("page_count", -1)) == 0
					and int(
						current_native.get(
							"physical_retiring_page_count",
							-1
						)
					) == 0
					and int(
						current_native.get(
							"pending_completion_proofs",
							-1
						)
					) == 0
				)
			)
		):
			break
	var stats: Dictionary = _tileset.call("get_streaming_stats")
	var residency := _manager_residency()
	report["unload"] = {
		"accepted": accepted,
		"frames": frames,
		"state": int(_tileset.call("get_streaming_state")),
		"renderer_manager_present": not residency.is_empty(),
		"stats": {
			"resident_tiles": int(stats.get("resident_tiles", -1)),
			"loading_tiles": int(stats.get("loading_tiles", -1)),
			"cpu_bytes": int(stats.get("cpu_bytes", -1)),
			"gpu_bytes": int(stats.get("gpu_bytes", -1)),
			"staging_bytes": int(stats.get("staging_bytes", -1)),
			"transition_bytes":
				int(stats.get("transition_bytes", -1)),
			"reserved_content_tickets":
				int(stats.get("reserved_content_tickets", -1)),
			"bound_content_tickets":
				int(stats.get("bound_content_tickets", -1)),
		},
		"residency": _bounded_residency(residency),
	}
	if not accepted or int(_tileset.call("get_streaming_state")) != 0:
		failures.push_back("refinement unload did not reach UNLOADED")
	var native: Dictionary = residency.get("native_snapshot", {})
	if (
		not residency.is_empty()
		and (
			int(residency.get("page_count", -1)) != 0
			or int(residency.get("retiring_page_count", -1)) != 0
			or int(native.get("page_count", -1)) != 0
			or int(native.get("physical_retiring_page_count", -1)) != 0
			or int(native.get("pending_completion_proofs", -1)) != 0
		)
	):
		failures.push_back(
			"refinement unload did not drain renderer residency"
		)
	for key: String in [
		"resident_tiles",
		"loading_tiles",
		"cpu_bytes",
		"gpu_bytes",
		"staging_bytes",
		"transition_bytes",
		"reserved_content_tickets",
		"bound_content_tickets",
	]:
		if int((report["unload"]["stats"] as Dictionary)[key]) != 0:
			failures.push_back(
				"refinement unload did not drain " + key
			)
	await _finish(report, failures)
