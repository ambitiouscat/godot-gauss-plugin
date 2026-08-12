extends "res://probe.gd"

const PACK_PATH_ENV := "GDSPATIAL_LEGACY_LDG_PCK_PATH"
const EXPECTED_FILES_ENV := "GDSPATIAL_LEGACY_LDG_PCK_EXPECTED_FILES"


func _ready() -> void:
	call_deferred("_mount_pack_and_run")


func _mount_pack_and_run() -> void:
	var pack_path := OS.get_environment(PACK_PATH_ENV)
	var expected_files := _expected_files()
	var physical_root := ProjectSettings.globalize_path(
		"res://legacy_ldg_v1"
	)
	var virtual_manifest_before := FileAccess.file_exists(SOURCE_URI)
	var physical_root_before := DirAccess.dir_exists_absolute(physical_root)
	var mounted := false
	if pack_path.is_empty():
		_preflight_failures.push_back("PCK path environment is empty")
	elif expected_files.size() != 40:
		_preflight_failures.push_back(
			"expected PCK closure has %d entries, expected 40"
			% expected_files.size()
		)
	elif virtual_manifest_before:
		_preflight_failures.push_back(
			"manifest exists in the host project before PCK mount"
		)
	elif physical_root_before:
		_preflight_failures.push_back(
			"host project unexpectedly contains a physical asset root"
		)
	else:
		mounted = ProjectSettings.load_resource_pack(pack_path, true)
		if not mounted:
			_preflight_failures.push_back("Godot rejected the Legacy LDG PCK")

	var virtual_manifest_after := FileAccess.file_exists(SOURCE_URI)
	var physical_root_after := DirAccess.dir_exists_absolute(physical_root)
	var actual_files: Array[String] = []
	if mounted:
		for file_name: String in DirAccess.get_files_at(
			"res://legacy_ldg_v1"
		):
			actual_files.push_back(file_name)
		actual_files.sort()
	if mounted and actual_files != expected_files:
		_preflight_failures.push_back(
			"mounted PCK closure differs from the frozen 40-file inventory"
		)
	if mounted and not virtual_manifest_after:
		_preflight_failures.push_back(
			"manifest is absent from the mounted PCK"
		)
	if physical_root_after:
		_preflight_failures.push_back(
			"PCK mount created or exposed a physical asset root"
		)

	_source_delivery_report = {
		"mode": "mounted_pck",
		"pack_mounted": mounted,
		"pack_path_redacted": "<tests-artifact>/legacy-ldg-v1.pck",
		"mount_path_is_content_uri": false,
		"manifest_uri": SOURCE_URI,
		"manifest_virtual_exists_before_mount": virtual_manifest_before,
		"manifest_virtual_exists_after_mount": virtual_manifest_after,
		"physical_asset_root_exists_before_mount": physical_root_before,
		"physical_asset_root_exists_after_mount": physical_root_after,
		"closure_matches": actual_files == expected_files,
		"closure_file_count": actual_files.size(),
		"closure_ply_count": _count_ply(actual_files),
		"os_path_fallback_possible": physical_root_after,
	}
	await _run()


func _expected_files() -> Array[String]:
	var result: Array[String] = []
	var encoded := OS.get_environment(EXPECTED_FILES_ENV)
	for file_name: String in encoded.split(";", false):
		result.push_back(file_name)
	result.sort()
	return result


func _count_ply(files: Array[String]) -> int:
	var result := 0
	for file_name: String in files:
		if file_name.to_lower().ends_with(".ply"):
			result += 1
	return result
