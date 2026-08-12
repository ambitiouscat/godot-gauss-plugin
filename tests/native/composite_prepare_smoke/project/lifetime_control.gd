extends SceneTree

const CLASS_NAME := "GdgsCompositeBridgeEffect"
const EXTENSION_SUFFIX := "gdgs_composite_bridge_smoke.gdextension"


func _initialize() -> void:
	call_deferred("_run_probe")


func _run_probe() -> void:
	# Let the editor's initial filesystem scan finish before the probe removes
	# the extension from the manager; otherwise the scan can immediately add it
	# again and obscure the direct unload result.
	if Engine.is_editor_hint():
		for _frame in range(120):
			await process_frame
	var result_path := OS.get_environment("GDGS_LIFETIME_RESULT")
	var target_path := ""
	for extension_path: String in GDExtensionManager.get_loaded_extensions():
		if extension_path.ends_with(EXTENSION_SUFFIX):
			target_path = extension_path
			break

	if target_path.is_empty():
		_write_result(result_path, {
			"schema": "gdgs-extension-lifetime-probe-v1",
			"probe_ok": false,
			"gate_pass": false,
			"error": "GDGS_LIFETIME_EXTENSION_NOT_LOADED",
		})
		quit(2)
		return

	var extension_ref: GDExtension = GDExtensionManager.get_extension(target_path)
	var before_loaded := GDExtensionManager.is_extension_loaded(target_path)
	var before_library_open := extension_ref != null and extension_ref.is_library_open()
	var before_class_exists := ClassDB.class_exists(CLASS_NAME)

	var reload_status := GDExtensionManager.reload_extension(target_path)
	var after_reload_loaded := GDExtensionManager.is_extension_loaded(target_path)
	var after_reload_library_open := extension_ref != null and extension_ref.is_library_open()
	var after_reload_class_exists := ClassDB.class_exists(CLASS_NAME)

	var unload_status := GDExtensionManager.unload_extension(target_path)
	var after_unload_loaded := GDExtensionManager.is_extension_loaded(target_path)
	var after_unload_library_open_with_held_ref := extension_ref != null and extension_ref.is_library_open()
	var after_unload_class_exists := ClassDB.class_exists(CLASS_NAME)

	var reload_rejected := reload_status == GDExtensionManager.LOAD_STATUS_FAILED
	var unload_rejected := unload_status != GDExtensionManager.LOAD_STATUS_OK
	var unload_state_consistent := (
		(
			unload_rejected
			and after_unload_loaded
			and after_unload_class_exists
			and after_unload_library_open_with_held_ref
		)
		or (
			not unload_rejected
			and not after_unload_loaded
			and not after_unload_class_exists
			and after_unload_library_open_with_held_ref
		)
	)
	var probe_ok := (
		before_loaded
		and before_library_open
		and before_class_exists
		and reload_rejected
		and after_reload_loaded
		and after_reload_library_open
		and after_reload_class_exists
		and unload_state_consistent
	)
	var result := {
		"schema": "gdgs-extension-lifetime-probe-v1",
		"probe_ok": probe_ok,
		"gate_pass": probe_ok and unload_rejected,
		"target_path": target_path,
		"reload_status": reload_status,
		"reload_rejected": reload_rejected,
		"unload_status": unload_status,
		"unload_rejected": unload_rejected,
		"unload_state_consistent": unload_state_consistent,
		"editor_hint": Engine.is_editor_hint(),
		"before_loaded": before_loaded,
		"before_library_open": before_library_open,
		"before_class_exists": before_class_exists,
		"after_reload_loaded": after_reload_loaded,
		"after_reload_library_open": after_reload_library_open,
		"after_reload_class_exists": after_reload_class_exists,
		"after_unload_loaded": after_unload_loaded,
		"after_unload_library_open_with_held_ref": after_unload_library_open_with_held_ref,
		"after_unload_class_exists": after_unload_class_exists,
		"decision": "PASS" if unload_rejected else "BLOCKED_DIRECT_UNLOAD_ACCEPTED",
	}
	_write_result(result_path, result)
	print("GDGS_LIFETIME_RESULT:", JSON.stringify(result))
	quit(0 if probe_ok else 1)


func _write_result(path: String, result: Dictionary) -> void:
	if path.is_empty():
		push_error("GDGS_LIFETIME_RESULT_PATH_MISSING")
		return
	var output := FileAccess.open(path, FileAccess.WRITE)
	if output == null:
		push_error("GDGS_LIFETIME_RESULT_WRITE_FAILED")
		return
	output.store_string(JSON.stringify(result, "  "))
	output.close()
