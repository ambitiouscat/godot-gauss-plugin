extends Node

const BACKGROUND := Color(0.015, 0.02, 0.04, 1.0)
const ANCESTOR_COLOR := Color(0.1, 0.95, 0.3, 1.0)
const CHILD_COLOR := Color(0.12, 0.35, 1.0, 1.0)
const GENERATION := 31
const COMPLETION_PROBE_DELAY_CALLBACKS := 8


func _ready() -> void:
	call_deferred("_run_control")


func _make_material(color: Color, points := false) -> StandardMaterial3D:
	var material := StandardMaterial3D.new()
	material.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	material.cull_mode = BaseMaterial3D.CULL_DISABLED
	material.albedo_color = color
	if points:
		material.set_flag(BaseMaterial3D.FLAG_USE_POINT_SIZE, true)
		material.point_size = 4.0
	return material


func _make_ancestor() -> MeshInstance3D:
	var ancestor := MeshInstance3D.new()
	var quad := QuadMesh.new()
	quad.size = Vector2(1.6, 1.6)
	ancestor.mesh = quad
	ancestor.material_override = _make_material(ANCESTOR_COLOR)
	ancestor.visible = true
	add_child(ancestor)
	return ancestor


func _make_child(mesh: ArrayMesh, content_kind: String) -> MeshInstance3D:
	var child := MeshInstance3D.new()
	child.mesh = mesh
	child.material_override = _make_material(CHILD_COLOR, content_kind == "gaussian")
	var bounds := mesh.get_aabb()
	var largest := maxf(bounds.size.x, maxf(bounds.size.y, bounds.size.z))
	if largest > 0.000001:
		var preview_scale := 1.5 / largest
		child.scale = Vector3.ONE * preview_scale
		child.position = -bounds.get_center() * preview_scale
	child.visible = false
	add_child(child)
	return child


func _capture(path: String) -> Dictionary:
	var image := get_viewport().get_texture().get_image()
	var green_pixels := 0
	var blue_pixels := 0
	for y in range(0, image.get_height(), 2):
		for x in range(0, image.get_width(), 2):
			var pixel := image.get_pixel(x, y)
			if pixel.g > 0.45 and pixel.g > pixel.r * 1.5 and pixel.g > pixel.b * 1.5:
				green_pixels += 1
			if pixel.b > 0.45 and pixel.b > pixel.r * 1.5 and pixel.b > pixel.g * 1.25:
				blue_pixels += 1
	var center := image.get_pixel(int(image.get_width() / 2), int(image.get_height() / 2))
	var save_error := OK
	if not path.is_empty():
		save_error = image.save_png(path)
	return {
		"width": image.get_width(),
		"height": image.get_height(),
		"green_pixels_sampled": green_pixels,
		"blue_pixels_sampled": blue_pixels,
		"center_rgba": [center.r, center.g, center.b, center.a],
		"save_error": save_error,
	}


func _apply_overlay(
		ancestor: MeshInstance3D,
		child: MeshInstance3D,
		state: Dictionary) -> Array[int]:
	ancestor.visible = bool(state.get("ancestor_displayable", true))
	if child != null:
		child.visible = bool(state.get("child_displayable", false))
	var visible_count := int(ancestor.visible) + int(child != null and child.visible)
	var early_child := int(
		child != null
		and child.visible
		and not bool(state.get("ticket_gpu_completion_observed", false))
	)
	return [visible_count, early_child]


func _run_control() -> void:
	var scenario := OS.get_environment("GDGS_BRIDGE_SCENARIO")
	if scenario.is_empty():
		scenario = "success"
	var expected_content_kind := OS.get_environment("GDGS_BRIDGE_CONTENT_KIND")
	if expected_content_kind.is_empty():
		expected_content_kind = "mesh"
	var source_path := OS.get_environment("GDGS_BRIDGE_CONTENT_PATH")
	if source_path.is_empty():
		source_path = ProjectSettings.globalize_path("res://fixtures/generated_triangle.glb")
	var result_path := OS.get_environment("GDGS_GLB_CONTROL_RESULT")
	var pre_png_path := OS.get_environment("GDGS_GLB_PRE_READY_PNG")
	var post_png_path := OS.get_environment("GDGS_GLB_CONTROL_PNG")

	var effect := GdgsCompositeBridgeEffect.new()
	var compositor := Compositor.new()
	compositor.compositor_effects = [effect]
	var configured_mode := "upload_failure" if scenario == "upload_failure" else "success"
	var configure_ok := effect.configure_test_scenario(
		configured_mode,
		COMPLETION_PROBE_DELAY_CALLBACKS
	)

	var environment := Environment.new()
	environment.background_mode = Environment.BG_COLOR
	environment.background_color = BACKGROUND
	var world_environment := WorldEnvironment.new()
	world_environment.environment = environment
	world_environment.compositor = compositor
	add_child(world_environment)

	var camera := Camera3D.new()
	camera.position = Vector3(0.0, 0.0, 3.0)
	camera.current = true
	add_child(camera)
	camera.look_at(Vector3.ZERO, Vector3.UP)

	var ancestor := _make_ancestor()
	var child: MeshInstance3D = null
	var start_ok := effect.start_content(source_path, GENERATION)
	var state: Dictionary = {}
	var outcome_state: Dictionary = {}
	var operation_status := ""
	var hole_frames := 0
	var double_visible_frames := 0
	var early_child_frames := 0
	var parent_after_upload_frames := 0
	var pre_capture: Dictionary = {}
	var post_capture: Dictionary = {}
	var pre_capture_done := false
	var scenario_observed := false

	for _frame in range(1200):
		effect.pump_main_thread()
		state = effect.get_bridge_state()
		if _frame % 120 == 0:
			print("GDGS_RENDER_READY_TRACE:", JSON.stringify({
				"loop_frame": _frame,
				"callback_count": state.get("callback_count", -1),
				"worker_done": state.get("worker_done", false),
				"main_prepared": state.get("main_prepared", false),
				"upload_submitted": state.get("upload_submitted", false),
				"probe_requested": state.get("completion_probe_requested", false),
				"completion_received": state.get("completion_callback_received", false),
				"render_ready": state.get("ticket_render_ready", false),
				"committed": state.get("ticket_replacement_committed", false),
				"error": state.get("error", ""),
			}))
		if child == null and bool(state.get("main_prepared", false)):
			var native_mesh: ArrayMesh = effect.get_mesh()
			if native_mesh != null:
				child = _make_child(native_mesh, str(state.get("content_kind", "")))
		var visibility := _apply_overlay(ancestor, child, state)
		if visibility[0] == 0:
			hole_frames += 1
		elif visibility[0] > 1:
			double_visible_frames += 1
		early_child_frames += visibility[1]

		if (
			bool(state.get("upload_submitted", false))
			and not bool(state.get("ticket_gpu_completion_observed", false))
			and bool(state.get("ancestor_displayable", false))
		):
			parent_after_upload_frames += 1
		if (
			not pre_capture_done
			and bool(state.get("upload_submitted", false))
			and int(state.get("callback_count", 0)) - int(state.get("upload_submit_callback", 0)) >= 2
			and not bool(state.get("ticket_gpu_completion_observed", false))
		):
			await RenderingServer.frame_post_draw
			pre_capture = _capture(pre_png_path)
			pre_capture_done = true

		if (
			scenario in ["cancel", "unload", "scene_exit", "process_shutdown"]
			and operation_status.is_empty()
			and bool(state.get("completion_probe_requested", false))
		):
			operation_status = effect.request_content_operation(GENERATION, scenario)

		if scenario == "success" and bool(state.get("ticket_replacement_committed", false)):
			outcome_state = state.duplicate(true)
			scenario_observed = true
			break
		if scenario == "upload_failure" and bool(state.get("ticket_failed", false)):
			effect.request_retire()
		if (
			scenario == "upload_failure"
			and bool(state.get("ticket_failed", false))
			and bool(state.get("retired", false))
		):
			outcome_state = state.duplicate(true)
			scenario_observed = true
			break
		if (
			scenario in ["cancel", "unload", "scene_exit", "process_shutdown"]
			and not operation_status.is_empty()
			and int(state.get("ignored_completion_count", 0)) >= 1
			and bool(state.get("retired", false))
		):
			outcome_state = state.duplicate(true)
			scenario_observed = true
			break
		await get_tree().process_frame

	if scenario == "success" and scenario_observed:
		_apply_overlay(ancestor, child, outcome_state)
		await get_tree().process_frame
		await RenderingServer.frame_post_draw
		post_capture = _capture(post_png_path)
		effect.request_retire()
		for _frame in range(240):
			await get_tree().process_frame
			state = effect.get_bridge_state()
			if bool(state.get("retired", false)):
				break
	else:
		state = effect.get_bridge_state()
		_apply_overlay(ancestor, child, state)
		await get_tree().process_frame
		await RenderingServer.frame_post_draw
		post_capture = _capture(post_png_path)

	if scenario in ["scene_exit", "process_shutdown"]:
		compositor.compositor_effects = []
		await get_tree().process_frame
	state = effect.get_bridge_state()
	var lifetime_before_disable := effect.get_lifetime_policy_state()
	var disable_policy := effect.request_feature_disable()
	var lifetime_after_disable := effect.get_lifetime_policy_state()
	var unload_policy := effect.request_in_process_unload("native_unload")
	var reload_policy := effect.request_in_process_unload("hot_reload")

	var common_ok := (
		configure_ok
		and start_ok
		and scenario_observed
		and child != null
		and str(outcome_state.get("content_kind", "")) == expected_content_kind
		and bool(outcome_state.get("worker_thread_confirmed", false))
		and bool(outcome_state.get("main_thread_confirmed", false))
		and bool(outcome_state.get("render_thread_confirmed", false))
		and str(outcome_state.get("completion_primitive", "")) == "RenderingDevice.buffer_get_data_async/frame_fence"
		and str(outcome_state.get("load_owner", "")).begins_with("gdgs.")
		and str(outcome_state.get("main_owner", "")) == str(outcome_state.get("load_owner", ""))
		and str(outcome_state.get("render_owner", "")) == str(outcome_state.get("load_owner", ""))
		and int(outcome_state.get("generation", -1)) == GENERATION
		and int(outcome_state.get("source_bytes", 0)) > 0
		and int(outcome_state.get("model_payload_bytes", 0)) > 0
		and int(outcome_state.get("renderer_payload_bytes", 0)) > 0
		and int(outcome_state.get("tracked_cpu_peak_bytes", 0)) >= int(outcome_state.get("source_bytes", 0))
		and hole_frames == 0
		and double_visible_frames == 0
		and early_child_frames == 0
		and bool(state.get("retired", false))
		and int(state.get("live_payloads", -1)) == 0
		and bool(lifetime_before_disable.get("feature_enabled", false))
		and disable_policy == "GDGS_FEATURE_DISABLED_NATIVE_RESTART_REQUIRED"
		and not bool(lifetime_after_disable.get("feature_enabled", true))
		and bool(lifetime_after_disable.get("exact_ply_owner_installed", false))
		and unload_policy == "GDGS_NATIVE_RESTART_REQUIRED"
		and reload_policy == "GDGS_NATIVE_RESTART_REQUIRED"
	)
	var scenario_ok := false
	if scenario == "success":
		scenario_ok = (
			bool(outcome_state.get("ticket_gpu_completion_observed", false))
			and bool(outcome_state.get("ticket_render_ready", false))
			and bool(outcome_state.get("ticket_replacement_committed", false))
			and bool(outcome_state.get("completion_callback_received", false))
			and bool(outcome_state.get("completion_callback_on_render_thread", false))
			and bool(outcome_state.get("completion_proof_bytes_valid", false))
			and int(outcome_state.get("completion_callback", 0)) - int(outcome_state.get("upload_submit_callback", 0)) >= COMPLETION_PROBE_DELAY_CALLBACKS
			and int(outcome_state.get("commit_callback", 0)) > int(outcome_state.get("completion_callback", 0))
			and parent_after_upload_frames >= 2
			and int(pre_capture.get("green_pixels_sampled", 0)) > 100
			and int(pre_capture.get("blue_pixels_sampled", 0)) == 0
			and int(post_capture.get("blue_pixels_sampled", 0)) > 10
			and int(pre_capture.get("save_error", FAILED)) == OK
			and int(post_capture.get("save_error", FAILED)) == OK
		)
	elif scenario == "upload_failure":
		scenario_ok = (
			bool(outcome_state.get("ticket_failed", false))
			and not bool(outcome_state.get("ticket_render_ready", true))
			and bool(outcome_state.get("ancestor_displayable", false))
			and not bool(outcome_state.get("child_displayable", true))
			and str(outcome_state.get("error", "")) == "GDGS_BRIDGE_TEST_UPLOAD_FAILURE"
		)
	else:
		var terminal_key: String = str({
			"cancel": "ticket_cancelled",
			"unload": "ticket_unloaded",
			"scene_exit": "ticket_scene_exited",
			"process_shutdown": "ticket_process_shutdown",
		}.get(scenario, ""))
		scenario_ok = (
			operation_status == "GDGS_CONTENT_OPERATION_ACCEPTED"
			and bool(outcome_state.get(terminal_key, false))
			and int(outcome_state.get("ignored_completion_count", 0)) >= 1
			and not bool(outcome_state.get("ticket_render_ready", true))
			and bool(outcome_state.get("ancestor_displayable", false))
			and not bool(outcome_state.get("child_displayable", true))
		)

	var result := {
		"schema": "gdgs-render-ready-control-v1",
		"scenario": scenario,
		"expected_content_kind": expected_content_kind,
		"configure_ok": configure_ok,
		"start_ok": start_ok,
		"scenario_observed": scenario_observed,
		"operation_status": operation_status,
		"hole_frames": hole_frames,
		"double_visible_frames": double_visible_frames,
		"early_child_frames": early_child_frames,
		"parent_after_upload_frames": parent_after_upload_frames,
		"pre_capture": pre_capture,
		"post_capture": post_capture,
		"outcome_state": outcome_state,
		"final_state": state,
		"lifetime_before_disable": lifetime_before_disable,
		"lifetime_after_disable": lifetime_after_disable,
		"disable_policy": disable_policy,
		"unload_policy": unload_policy,
		"reload_policy": reload_policy,
		"ok": common_ok and scenario_ok,
	}
	var output := FileAccess.open(result_path, FileAccess.WRITE)
	if output == null:
		push_error("GDGS_GLB_CONTROL_WRITE_FAILED")
		get_tree().quit(2)
		return
	output.store_string(JSON.stringify(result, "  "))
	output.close()
	print("GDGS_GLB_CONTROL_RESULT:", JSON.stringify(result))
	get_tree().quit(0 if bool(result.ok) else 1)
