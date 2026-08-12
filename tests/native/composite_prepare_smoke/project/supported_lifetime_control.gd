extends SceneTree

const CLASS_NAME := "GdgsCompositeBridgeEffect"
const EXTENSION_SUFFIX := "gdgs_composite_bridge_smoke.gdextension"
const GLB_PATH := "res://fixtures/generated_triangle.glb"


func _initialize() -> void:
	call_deferred("_run_control")


func _run_control() -> void:
	var result_path := OS.get_environment("GDGS_SUPPORTED_LIFETIME_RESULT")
	var target_path := ""
	for extension_path: String in GDExtensionManager.get_loaded_extensions():
		if extension_path.ends_with(EXTENSION_SUFFIX):
			target_path = extension_path
			break

	if target_path.is_empty():
		_write_result(result_path, {
			"schema": "gdgs-supported-lifetime-control-v1",
			"ok": false,
			"error": "GDGS_SUPPORTED_LIFETIME_EXTENSION_NOT_LOADED",
		})
		quit(2)
		return

	var extension_ref: GDExtension = GDExtensionManager.get_extension(target_path)
	var effect := GdgsCompositeBridgeEffect.new()
	var before := effect.get_lifetime_policy_state()
	var disable_status := effect.request_feature_disable()
	var after := effect.get_lifetime_policy_state()
	var start_after_disable := effect.start_glb(ProjectSettings.globalize_path(GLB_PATH), 41)
	var unload_policy := effect.request_in_process_unload("native_unload")
	var reload_policy := effect.request_in_process_unload("hot_reload")
	var unknown_policy := effect.request_in_process_unload("external_manager_call")

	var result := {
		"schema": "gdgs-supported-lifetime-control-v1",
		"target_path": target_path,
		"before": before,
		"after": after,
		"disable_status": disable_status,
		"start_after_disable": start_after_disable,
		"unload_policy": unload_policy,
		"reload_policy": reload_policy,
		"unknown_policy": unknown_policy,
		"manager_loaded_after_disable": GDExtensionManager.is_extension_loaded(target_path),
		"library_open_after_disable": extension_ref != null and extension_ref.is_library_open(),
		"class_exists_after_disable": ClassDB.class_exists(CLASS_NAME),
	}
	result["ok"] = (
		str(before.get("policy", "")) == "gdgs.stock-godot.restart-only.v1"
		and bool(before.get("feature_enabled", false))
		and int(before.get("initializer_calls", 0)) == 1
		and str(before.get("first_registration", "")) == "registered"
		and str(before.get("second_registration", "")) == "already_registered"
		and bool(before.get("registration_ready", false))
		and bool(before.get("exact_ply_owner_installed", false))
		and not bool(before.get("safe_unregister_available", true))
		and not bool(before.get("manifest_reloadable", true))
		and not bool(before.get("direct_manager_unload_supported", true))
		and bool(before.get("native_change_requires_restart", false))
		and int(before.get("instance_live_payloads", -1)) == 0
		and disable_status == "GDGS_FEATURE_DISABLED_NATIVE_RESTART_REQUIRED"
		and not bool(after.get("feature_enabled", true))
		and bool(after.get("registration_ready", false))
		and bool(after.get("exact_ply_owner_installed", false))
		and int(after.get("instance_live_payloads", -1)) == 0
		and not start_after_disable
		and unload_policy == "GDGS_NATIVE_RESTART_REQUIRED"
		and reload_policy == "GDGS_NATIVE_RESTART_REQUIRED"
		and unknown_policy == "GDGS_NATIVE_OPERATION_UNSUPPORTED"
		and bool(result.manager_loaded_after_disable)
		and bool(result.library_open_after_disable)
		and bool(result.class_exists_after_disable)
	)

	_write_result(result_path, result)
	print("GDGS_SUPPORTED_LIFETIME_RESULT:", JSON.stringify(result))
	quit(0 if bool(result.ok) else 1)


func _write_result(path: String, result: Dictionary) -> void:
	if path.is_empty():
		push_error("GDGS_SUPPORTED_LIFETIME_RESULT_PATH_MISSING")
		return
	var output := FileAccess.open(path, FileAccess.WRITE)
	if output == null:
		push_error("GDGS_SUPPORTED_LIFETIME_RESULT_WRITE_FAILED")
		return
	output.store_string(JSON.stringify(result, "  "))
	output.close()
