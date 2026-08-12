[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$GodotExecutable,

    [string]$BuildDirectory = "",

    [string]$OutputDirectory = "",

    [int]$TimeoutSeconds = 120
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$workspaceRoot = (Resolve-Path (Join-Path $repositoryRoot "..")).Path
if ([string]::IsNullOrWhiteSpace($BuildDirectory)) {
    $BuildDirectory = Join-Path $workspaceRoot "g\build\w-native-complete"
}
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $repositoryRoot "tests\.artifacts\spatial-public-classdb"
}
if (-not (Test-Path -LiteralPath $GodotExecutable -PathType Leaf)) {
    throw "Godot executable not found: $GodotExecutable"
}
if (-not (Test-Path -LiteralPath (Join-Path $BuildDirectory "CMakeCache.txt") -PathType Leaf)) {
    throw "Complete Edition build directory not found: $BuildDirectory"
}

& cmake --build $BuildDirectory --target gdspatial_extension_bootstrap --parallel
if ($LASTEXITCODE -ne 0) {
    throw "Complete Edition public ClassDB build failed."
}

$sourceLibrary = Join-Path $BuildDirectory "gdspatial_complete.dll"
if (-not (Test-Path -LiteralPath $sourceLibrary -PathType Leaf)) {
    throw "Complete Edition DLL not found: $sourceLibrary"
}

$projectDirectory = Join-Path $OutputDirectory "project"
New-Item -ItemType Directory -Path $projectDirectory -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $projectDirectory "fixtures") -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $projectDirectory ".godot") -Force | Out-Null

function Write-Utf8File {
    param(
        [string]$Path,
        [string]$Content
    )
    [IO.File]::WriteAllText(
        $Path,
        $Content,
        [Text.UTF8Encoding]::new($false)
    )
}

Copy-Item `
    -LiteralPath $sourceLibrary `
    -Destination (Join-Path $projectDirectory "gdspatial_complete.dll") `
    -Force

Write-Utf8File -Path (Join-Path $projectDirectory "project.godot") -Content @'
[application]
config/name="GDSpatial public ClassDB smoke"
run/main_scene="res://main.tscn"

[display]
window/size/viewport_width=640
window/size/viewport_height=360
window/size/window_width_override=640
window/size/window_height_override=360

[rendering]
renderer/rendering_method="forward_plus"
renderer/rendering_method.mobile="forward_plus"
'@

Write-Utf8File -Path (Join-Path $projectDirectory "gdspatial.gdextension") -Content @'
[configuration]
entry_symbol = "gdspatial_library_init"
compatibility_minimum = "4.7"
reloadable = false

[libraries]
windows.debug.x86_64 = "res://gdspatial_complete.dll"
windows.release.x86_64 = "res://gdspatial_complete.dll"
'@

Write-Utf8File -Path (Join-Path $projectDirectory ".godot\extension_list.cfg") -Content @'
res://gdspatial.gdextension
'@

Write-Utf8File -Path (Join-Path $projectDirectory "fixtures\tileset.json") -Content @'
{
  "asset": {"version": "1.1"},
  "geometricError": 100.0,
  "root": {
    "boundingVolume": {
      "region": [
        2.031538,
        0.696514,
        2.031540,
        0.696516,
        0.0,
        100.0
      ]
    },
    "geometricError": 0.0,
    "refine": "ADD"
  }
}
'@

Write-Utf8File -Path (Join-Path $projectDirectory "main.tscn") -Content @'
[gd_scene load_steps=2 format=3]

[ext_resource path="res://main.gd" type="Script" id="1"]

[node name="PublicClassDBSmoke" type="Node3D"]
script = ExtResource("1")
'@

Write-Utf8File -Path (Join-Path $projectDirectory "main.gd") -Content @'
extends Node3D

const PUBLIC_CLASSES := {
	"GDSpatialTileset3D": {
		"base": "Node3D",
		"properties": {
			"source_uri": TYPE_STRING,
			"georeference_path": TYPE_NODE_PATH,
			"streaming_state": TYPE_INT,
			"generation": TYPE_INT,
			"root_ready": TYPE_BOOL,
			"first_content_ready": TYPE_BOOL,
			"streaming_paused": TYPE_BOOL,
		},
		"methods": {
			"request_load": 0,
			"pause_streaming": 0,
			"resume_streaming": 0,
			"unload": 0,
			"get_streaming_state": 0,
			"get_generation": 0,
			"is_root_ready": 0,
			"is_first_content_ready": 0,
			"is_streaming_paused": 0,
			"get_streaming_stats": 0,
			"get_last_error": 0,
		},
		"signals": {
			"streaming_state_changed": 3,
			"streaming_paused_changed": 2,
			"root_ready": 1,
			"first_content_ready": 1,
			"view_quiescent": 2,
			"streaming_stats_changed": 1,
			"streaming_failed": 1,
			"unloaded": 1,
		},
	},
	"GDSpatialGeoreference3D": {
		"base": "Node3D",
		"properties": {
			"origin_longitude_degrees": TYPE_FLOAT,
			"origin_latitude_degrees": TYPE_FLOAT,
			"origin_ellipsoidal_height_m": TYPE_FLOAT,
			"configured": TYPE_BOOL,
			"georeference_generation": TYPE_INT,
			"origin_rebase_generation": TYPE_INT,
			"world_transform_generation": TYPE_INT,
		},
		"methods": {
			"apply_origin": 0,
			"rebase_origin": 3,
			"get_origin_snapshot": 0,
			"get_last_error": 0,
		},
		"signals": {
			"origin_configured": 1,
			"origin_rebased": 1,
			"georeference_transform_changed": 1,
			"georeference_failed": 1,
		},
	},
	"GDSpatialAnchor3D": {
		"base": "Node3D",
		"properties": {
			"georeference_path": TYPE_NODE_PATH,
			"coordinate_space": TYPE_INT,
			"longitude_degrees": TYPE_FLOAT,
			"latitude_degrees": TYPE_FLOAT,
			"ellipsoidal_height_m": TYPE_FLOAT,
			"ecef_x_m": TYPE_FLOAT,
			"ecef_y_m": TYPE_FLOAT,
			"ecef_z_m": TYPE_FLOAT,
			"registered": TYPE_BOOL,
		},
		"methods": {
			"register_anchor": 0,
			"unregister_anchor": 0,
			"get_anchor_snapshot": 0,
			"get_last_error": 0,
		},
		"signals": {
			"anchor_registration_changed": 2,
			"anchor_updated": 1,
			"anchor_failed": 1,
		},
	},
	"GDSpatialView3D": {
		"base": "Node",
		"properties": {
			"camera_path": TYPE_NODE_PATH,
			"registered": TYPE_BOOL,
			"valid_input": TYPE_BOOL,
			"generation": TYPE_INT,
		},
		"methods": {
			"register_view": 0,
			"unregister_view": 0,
			"get_view_snapshot": 0,
			"get_last_error": 0,
		},
		"signals": {
			"view_registration_changed": 1,
			"view_input_changed": 1,
			"view_invalid": 1,
		},
	},
}

const ERROR_CONSTANTS := {
	"NONE": 0,
	"INVALID_INPUT": 1,
	"UNSUPPORTED_CONTENT": 2,
	"BUDGET_FAILURE": 3,
	"NETWORK_FAILURE": 4,
	"MISSING_FEATURE": 5,
	"DEVICE_FAILURE": 6,
	"SECURITY_POLICY": 7,
	"RESOURCE_LIMIT": 8,
	"CANCELLED": 9,
	"INTERNAL_FAILURE": 10,
}

var _failures: Array[String] = []
var _origin_rebase_events: Array[Dictionary] = []


func _ready() -> void:
	call_deferred("_run")


func _check(condition: bool, label: String) -> void:
	if not condition:
		_failures.append(label)


func _named_types(entries: Array) -> Dictionary:
	var result := {}
	for entry: Dictionary in entries:
		result[str(entry.get("name", ""))] = int(entry.get("type", TYPE_NIL))
	return result


func _signal_argument_count(type_name: String, event_name: String) -> int:
	var signal_info: Dictionary = ClassDB.class_get_signal(type_name, event_name)
	return (signal_info.get("args", []) as Array).size()


func _verify_classdb_shape() -> void:
	for type_name: String in PUBLIC_CLASSES:
		var expected: Dictionary = PUBLIC_CLASSES[type_name]
		_check(ClassDB.class_exists(type_name), "missing_class:%s" % type_name)
		if not ClassDB.class_exists(type_name):
			continue
		_check(
			str(ClassDB.get_parent_class(type_name)) == str(expected.base),
			"wrong_base:%s" % type_name
		)
		var properties := _named_types(
			ClassDB.class_get_property_list(type_name, true)
		)
		for property_name: String in expected.properties:
			_check(
				properties.has(property_name),
				"missing_property:%s.%s" % [type_name, property_name]
			)
			if properties.has(property_name):
				_check(
					int(properties[property_name]) == int(expected.properties[property_name]),
					"wrong_property_type:%s.%s" % [type_name, property_name]
				)
		for method_name: String in expected.methods:
			_check(
				ClassDB.class_has_method(type_name, method_name, true),
				"missing_method:%s.%s" % [type_name, method_name]
			)
			if ClassDB.class_has_method(type_name, method_name, true):
				_check(
					ClassDB.class_get_method_argument_count(
						type_name,
						method_name,
						true
					) == int(expected.methods[method_name]),
					"wrong_method_arity:%s.%s" % [type_name, method_name]
				)
		for event_name: String in expected.signals:
			_check(
				not ClassDB.class_get_signal(type_name, event_name).is_empty(),
				"missing_signal:%s.%s" % [type_name, event_name]
			)
			_check(
				_signal_argument_count(type_name, event_name) == (
					int(expected.signals[event_name])
				),
				"wrong_signal_arity:%s.%s" % [type_name, event_name]
			)
		for constant_name: String in ERROR_CONSTANTS:
			_check(
				ClassDB.class_has_integer_constant(type_name, constant_name),
				"missing_error_constant:%s.%s" % [type_name, constant_name]
			)
			_check(
				ClassDB.class_get_integer_constant(type_name, constant_name) == (
					int(ERROR_CONSTANTS[constant_name])
				),
				"wrong_error_constant:%s.%s" % [type_name, constant_name]
			)

	if ClassDB.class_exists("GDSpatialTileset3D"):
		_check(
			ClassDB.class_get_integer_constant("GDSpatialTileset3D", "UNLOADED") == 0,
			"wrong_streaming_enum:UNLOADED"
		)
		_check(
			ClassDB.class_get_integer_constant("GDSpatialTileset3D", "FAILED") == 4,
			"wrong_streaming_enum:FAILED"
		)
	if ClassDB.class_exists("GDSpatialAnchor3D"):
		_check(
			ClassDB.class_get_integer_constant("GDSpatialAnchor3D", "WGS84") == 0,
			"wrong_coordinate_enum:WGS84"
		)
		_check(
			ClassDB.class_get_integer_constant("GDSpatialAnchor3D", "ECEF") == 1,
			"wrong_coordinate_enum:ECEF"
		)
	for excluded_name: String in [
		"SpatialGeoreference3D",
		"SpatialTileset3D",
		"SpatialProcessServices3D",
		"SpatialWorldRuntime3D",
		"SpatialViewContext3D",
	]:
		_check(
			not ClassDB.class_exists(excluded_name),
			"quarantined_class_registered:%s" % excluded_name
		)


func _has_error_schema(value: Dictionary) -> bool:
	for key: String in [
		"category",
		"code",
		"message",
		"retryable",
		"generation",
	]:
		if not value.has(key):
			return false
	return true


func _has_stats_schema(value: Dictionary) -> bool:
	for key: String in [
		"generation",
		"state",
		"paused",
		"registered_views",
		"selected_tiles",
		"resident_tiles",
		"loading_tiles",
		"failed_tiles",
		"cpu_bytes",
		"gpu_bytes",
		"pending_retirement_bytes",
	]:
		if not value.has(key):
			return false
	return true


func _has_rebase_schema(value: Dictionary) -> bool:
	for key: String in [
		"sequence",
		"origin_rebase_generation",
		"previous_east_m",
		"previous_up_m",
		"previous_south_m",
		"current_east_m",
		"current_up_m",
		"current_south_m",
		"delta_east_m",
		"delta_up_m",
		"delta_south_m",
		"affected_anchors",
	]:
		if not value.has(key):
			return false
	return true


func _on_origin_rebased(event: Dictionary) -> void:
	_origin_rebase_events.append(event.duplicate(true))


func _run() -> void:
	_verify_classdb_shape()
	var process_probe = ClassDB.instantiate("EditionSkeletonProbe")
	_check(process_probe != null, "process_probe_instantiate")
	var process_before: Dictionary = (
		process_probe.call("get_contract_snapshot")
		if process_probe != null
		else {}
	)
	_check(
		int(process_before.get("process_device_domains", -1)) == 0,
		"process_initial_device_domains"
	)
	_check(
		int(process_before.get("process_world_runtimes", -1)) == 0,
		"process_initial_world_runtimes"
	)
	_check(
		int(process_before.get("process_live_tilesets", -1)) == 0,
		"process_initial_tilesets"
	)
	_check(
		int(process_before.get("process_live_views", -1)) == 0,
		"process_initial_views"
	)

	var camera = Camera3D.new()
	camera.name = "Camera"
	camera.current = true
	camera.position = Vector3(0.0, 0.0, 10.0)
	add_child(camera)

	var georeference = ClassDB.instantiate("GDSpatialGeoreference3D")
	_check(georeference != null, "georeference_instantiate")
	if georeference == null:
		_finish()
		return
	georeference.name = "Georeference"
	add_child(georeference)
	georeference.connect("origin_rebased", _on_origin_rebased)
	georeference.set("origin_longitude_degrees", 116.3913)
	georeference.set("origin_latitude_degrees", 39.9075)
	georeference.set("origin_ellipsoidal_height_m", 50.0)
	_check(bool(georeference.call("apply_origin")), "georeference_apply")
	_check(bool(georeference.get("configured")), "georeference_configured")
	_check(
		_has_error_schema(georeference.call("get_last_error")),
		"georeference_error_schema"
	)

	var anchor = ClassDB.instantiate("GDSpatialAnchor3D")
	anchor.name = "Anchor"
	add_child(anchor)
	anchor.set("georeference_path", NodePath("../Georeference"))
	anchor.set("coordinate_space", 0)
	anchor.set("longitude_degrees", 116.3913)
	anchor.set("latitude_degrees", 39.9075)
	anchor.set("ellipsoidal_height_m", 50.0)
	_check(bool(anchor.call("register_anchor")), "anchor_register")
	_check(bool(anchor.get("registered")), "anchor_registered_property")
	_check(
		_has_error_schema(anchor.call("get_last_error")),
		"anchor_error_schema"
	)

	var view = ClassDB.instantiate("GDSpatialView3D")
	view.name = "View"
	add_child(view)
	view.set("camera_path", NodePath("../Camera"))
	_check(bool(view.call("register_view")), "view_register")
	_check(bool(view.get("registered")), "view_registered_property")
	_check(bool(view.get("valid_input")), "view_valid_input")
	_check(int(view.get("generation")) > 0, "view_generation")
	_check(
		_has_error_schema(view.call("get_last_error")),
		"view_error_schema"
	)
	var process_with_view: Dictionary = process_probe.call("get_contract_snapshot")
	_check(
		int(process_with_view.get("process_device_domains", 0)) == 1,
		"process_view_device_domain"
	)
	_check(
		int(process_with_view.get("process_world_runtimes", 0)) == 1,
		"process_view_world_runtime"
	)
	_check(
		int(process_with_view.get("process_live_views", 0)) == 1,
		"process_live_view"
	)

	var tileset = ClassDB.instantiate("GDSpatialTileset3D")
	tileset.name = "Tileset"
	add_child(tileset)
	tileset.set("source_uri", "res://fixtures/tileset.json")
	tileset.set("georeference_path", NodePath("../Georeference"))
	await get_tree().process_frame
	await get_tree().process_frame
	_check(int(tileset.get("streaming_state")) == 0, "implicit_load_state")
	_check(int(tileset.get("generation")) == 0, "implicit_load_generation")
	_check(not bool(tileset.get("root_ready")), "implicit_load_root_ready")
	_check(
		_has_stats_schema(tileset.call("get_streaming_stats")),
		"streaming_stats_schema"
	)
	_check(
		_has_error_schema(tileset.call("get_last_error")),
		"tileset_error_schema"
	)

	_check(bool(tileset.call("request_load")), "tileset_request_load")
	_check(int(tileset.get("generation")) == 1, "load_generation")
	var process_with_tileset: Dictionary = process_probe.call("get_contract_snapshot")
	_check(
		int(process_with_tileset.get("process_device_domains", 0)) == 1,
		"process_shared_device_domain"
	)
	_check(
		int(process_with_tileset.get("process_world_runtimes", 0)) == 1,
		"process_shared_world_runtime"
	)
	_check(
		int(process_with_tileset.get("process_live_tilesets", 0)) == 1,
		"process_live_tileset"
	)
	var load_frames := 0
	while (
		int(tileset.get("streaming_state")) == 1
		and load_frames < 300
	):
		await get_tree().process_frame
		load_frames += 1
	_check(int(tileset.get("streaming_state")) == 2, "root_streaming_state")
	_check(bool(tileset.get("root_ready")), "root_ready_property")
	_check(not bool(tileset.get("first_content_ready")), "empty_root_content")

	var frozen_source: String = str(tileset.get("source_uri"))
	tileset.set("source_uri", "res://fixtures/other.json")
	_check(str(tileset.get("source_uri")) == frozen_source, "source_setter_frozen")
	var frozen_error: Dictionary = tileset.call("get_last_error")
	_check(
		str(frozen_error.get("code", "")) == "TILESET_CONFIGURATION_FROZEN",
		"source_setter_error"
	)
	_check(bool(tileset.call("pause_streaming")), "pause_streaming")
	_check(bool(tileset.get("streaming_paused")), "paused_property")
	_check(bool(tileset.call("pause_streaming")), "pause_idempotent")
	_check(bool(tileset.call("resume_streaming")), "resume_streaming")
	_check(not bool(tileset.get("streaming_paused")), "resumed_property")
	_check(bool(tileset.call("resume_streaming")), "resume_idempotent")

	_check(
		bool(georeference.call("rebase_origin", 10.0, 20.0, 30.0)),
		"georeference_rebase"
	)
	await get_tree().process_frame
	var anchor_snapshot: Dictionary = anchor.call("get_anchor_snapshot")
	_check(
		int(anchor_snapshot.get("origin_rebase_generation", 0)) == 1,
		"anchor_rebase_generation"
	)
	_check(_origin_rebase_events.size() == 1, "origin_rebase_event_count")
	if _origin_rebase_events.size() == 1:
		_check(
			_has_rebase_schema(_origin_rebase_events[0]),
			"origin_rebase_event_schema"
		)

	_check(bool(tileset.call("unload")), "tileset_unload")
	_check(int(tileset.get("generation")) == 2, "unload_generation")
	var unload_frames := 0
	while (
		int(tileset.get("streaming_state")) != 0
		and unload_frames < 300
	):
		await get_tree().process_frame
		unload_frames += 1
	_check(int(tileset.get("streaming_state")) == 0, "tileset_unloaded_state")
	_check(bool(tileset.call("unload")), "unload_idempotent")
	_check(int(tileset.get("generation")) == 2, "unload_idempotent_generation")
	var process_after_tileset: Dictionary = process_probe.call("get_contract_snapshot")
	_check(
		int(process_after_tileset.get("process_live_tilesets", -1)) == 0,
		"process_tileset_released"
	)
	_check(
		int(process_after_tileset.get("process_live_views", 0)) == 1,
		"process_view_survives_tileset"
	)
	_check(
		int(process_after_tileset.get("process_world_runtimes", 0)) == 1,
		"process_world_survives_tileset"
	)

	tileset.set("source_uri", "res://fixtures/missing.json")
	_check(bool(tileset.call("request_load")), "failed_retry_initial_load")
	_check(int(tileset.get("generation")) == 3, "failed_retry_load_generation")
	var failure_frames := 0
	while (
		int(tileset.get("streaming_state")) == 1
		and failure_frames < 300
	):
		await get_tree().process_frame
		failure_frames += 1
	_check(int(tileset.get("streaming_state")) == 4, "failed_retry_state")
	tileset.set("source_uri", "file:///unapproved/tileset.json")
	_check(
		not bool(tileset.call("request_load")),
		"failed_retry_rejects_unapproved_scheme"
	)
	_check(int(tileset.get("generation")) == 3, "failed_retry_generation_stable")
	_check(int(tileset.get("streaming_state")) == 4, "failed_retry_state_stable")
	_check(bool(tileset.call("unload")), "failed_ownerless_unload")
	_check(int(tileset.get("streaming_state")) == 0, "failed_ownerless_unloaded")
	_check(int(tileset.get("generation")) == 4, "failed_ownerless_generation")

	_check(bool(view.call("unregister_view")), "view_unregister")
	_check(not bool(view.get("registered")), "view_unregistered_property")
	_check(bool(anchor.call("unregister_anchor")), "anchor_unregister")
	_check(not bool(anchor.get("registered")), "anchor_unregistered_property")
	var process_after_release: Dictionary = process_probe.call("get_contract_snapshot")
	_check(
		int(process_after_release.get("process_device_domains", -1)) == 0,
		"process_device_released"
	)
	_check(
		int(process_after_release.get("process_world_runtimes", -1)) == 0,
		"process_world_released"
	)
	_check(
		int(process_after_release.get("process_live_tilesets", -1)) == 0,
		"process_tilesets_reconciled"
	)
	_check(
		int(process_after_release.get("process_live_views", -1)) == 0,
		"process_views_reconciled"
	)

	tileset.queue_free()
	view.queue_free()
	anchor.queue_free()
	georeference.queue_free()
	camera.queue_free()
	process_probe = null
	await get_tree().process_frame
	await get_tree().process_frame
	_finish()


func _finish() -> void:
	var result := {
		"schema": "gdspatial-public-classdb-smoke-v1",
		"candidate_id": "gdspatial-public-classdb-api-v1",
		"candidate_sha256": (
			"f997a65b245d512c0d1d6fe6113829eb2aa78569e477f06184060b20ef02f770"
		),
		"public_classes": PUBLIC_CLASSES.keys(),
		"failure_count": _failures.size(),
		"failures": _failures,
		"ok": _failures.is_empty(),
	}
	var output := FileAccess.open("res://result.json", FileAccess.WRITE)
	if output != null:
		output.store_string(JSON.stringify(result, "  ") + "\n")
		output.close()
	if _failures.is_empty():
		print("[gdspatial-public-classdb] PASS")
		get_tree().quit(0)
	else:
		push_error(
			"GDSPATIAL_PUBLIC_CLASSDB_FAILED: %s" % ", ".join(_failures)
		)
		get_tree().quit(1)
'@

$resultPath = Join-Path $projectDirectory "result.json"
if (Test-Path -LiteralPath $resultPath -PathType Leaf) {
    Remove-Item -LiteralPath $resultPath -Force
}
$stdoutPath = Join-Path $projectDirectory "godot.stdout.log"
$stderrPath = Join-Path $projectDirectory "godot.stderr.log"
$godotLogPath = Join-Path $projectDirectory "godot.log"

$startInfo = [Diagnostics.ProcessStartInfo]::new()
$startInfo.FileName = $GodotExecutable
$startInfo.WorkingDirectory = $projectDirectory
$startInfo.Arguments = (
    '--path "{0}" --audio-driver Dummy ' +
    '--rendering-driver vulkan --rendering-method forward_plus ' +
    '--log-file "{1}"'
) -f `
    $projectDirectory.Replace('"', '\"'), `
    $godotLogPath.Replace('"', '\"')
$startInfo.UseShellExecute = $false
$startInfo.CreateNoWindow = $true
$startInfo.RedirectStandardOutput = $true
$startInfo.RedirectStandardError = $true

$process = [Diagnostics.Process]::new()
$process.StartInfo = $startInfo
if (-not $process.Start()) {
    throw "Could not start the Godot public ClassDB smoke."
}
$stdoutTask = $process.StandardOutput.ReadToEndAsync()
$stderrTask = $process.StandardError.ReadToEndAsync()
if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
    $process.Kill()
    $process.WaitForExit()
    throw "Godot public ClassDB smoke timed out."
}
$process.WaitForExit()
Write-Utf8File -Path $stdoutPath -Content $stdoutTask.Result
Write-Utf8File -Path $stderrPath -Content $stderrTask.Result

$combined = $stdoutTask.Result + "`n" + $stderrTask.Result
if (Test-Path -LiteralPath $godotLogPath -PathType Leaf) {
    $combined += "`n" + (
        Get-Content -LiteralPath $godotLogPath -Raw -Encoding UTF8
    )
}
$result = if (Test-Path -LiteralPath $resultPath -PathType Leaf) {
    Get-Content -LiteralPath $resultPath -Raw -Encoding UTF8 |
        ConvertFrom-Json
} else {
    $null
}
$fatalDiagnostics = [regex]::Matches(
    $combined,
    "(?m)(SCRIPT ERROR|ERROR:|VUID-)"
).Count
$passed = (
    $process.ExitCode -eq 0 -and
    $result -and
    $result.ok -eq $true -and
    [int]$result.failure_count -eq 0 -and
    $fatalDiagnostics -eq 0 -and
    $combined.Contains("[gdspatial-public-classdb] PASS")
)
if (-not $passed) {
    Get-Content -LiteralPath $stdoutPath -Tail 120 -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $stderrPath -Tail 120 -ErrorAction SilentlyContinue
    throw "Godot public ClassDB smoke failed. See $projectDirectory"
}

Write-Host "[gdspatial-public-classdb] PASS"
Write-Host "[gdspatial-public-classdb] Result: $resultPath"
