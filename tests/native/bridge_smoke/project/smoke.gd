extends Node

const MAX_FRAMES := 180
const RESULT_PATH := "res://bridge-smoke-result.json"


func _ready() -> void:
	call_deferred("_run_smoke")


func _run_smoke() -> void:
	var probe := GdgsBridgeSmoke.new()
	var host: Dictionary = probe.probe_host()
	var effect := GdgsBridgeSmokeEffect.new()
	var compositor := Compositor.new()
	compositor.compositor_effects = [effect]

	var world_environment := WorldEnvironment.new()
	world_environment.compositor = compositor
	add_child(world_environment)

	var camera := Camera3D.new()
	camera.current = true
	add_child(camera)

	var mesh_instance := MeshInstance3D.new()
	mesh_instance.mesh = BoxMesh.new()
	mesh_instance.position = Vector3(0.0, 0.0, -3.0)
	add_child(mesh_instance)

	var frames_waited := 0
	while effect.get_callback_count() == 0 and frames_waited < MAX_FRAMES:
		await get_tree().process_frame
		frames_waited += 1

	var result := {
		"schema": "gdgs-dg2a-bridge-smoke-v1",
		"host": host,
		"callback_count": effect.get_callback_count(),
		"rendering_device_available": effect.get_rendering_device_available(),
		"storage_buffer_round_trip": effect.get_storage_buffer_round_trip(),
		"frames_waited": frames_waited,
	}
	result["ok"] = (
		bool(host.get("rendering_server_available", false))
		and bool(host.get("rendering_device_available", false))
		and int(result.callback_count) > 0
		and bool(result.rendering_device_available)
		and bool(result.storage_buffer_round_trip)
	)

	compositor.compositor_effects = []
	await get_tree().process_frame

	var output := FileAccess.open(RESULT_PATH, FileAccess.WRITE)
	if output == null:
		push_error("GDGS_BRIDGE_SMOKE_WRITE_FAILED")
		get_tree().quit(2)
		return
	output.store_string(JSON.stringify(result, "  "))
	output.close()

	print("GDGS_BRIDGE_SMOKE_RESULT:", JSON.stringify(result))
	get_tree().quit(0 if bool(result.ok) else 1)
