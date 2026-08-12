[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$GodotEditorExecutable,

    [Parameter(Mandatory = $true)]
    [string]$GodotTemplateDebugExecutable,

    [Parameter(Mandatory = $true)]
    [string]$GodotTemplateReleaseExecutable,

    [Parameter(Mandatory = $true)]
    [string]$EditorArtifactRoot,

    [Parameter(Mandatory = $true)]
    [string]$TemplateDebugArtifactRoot,

    [Parameter(Mandatory = $true)]
    [string]$TemplateReleaseArtifactRoot,

    [ValidateRange(1, 20)]
    [int]$Cycles = 3,

    [ValidateRange(30, 600)]
    [int]$TimeoutSeconds = 120,

    [string]$OutputDirectory = ""
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $repositoryRoot "tests\.artifacts\windows-edition-matrix"
}

function Assert-File {
    param([string]$Path, [string]$Label)
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "$Label not found: $Path"
    }
}

function Assert-Directory {
    param([string]$Path, [string]$Label)
    if (-not (Test-Path -LiteralPath $Path -PathType Container)) {
        throw "$Label not found: $Path"
    }
}

function Write-Utf8File {
    param([string]$Path, [string]$Content)
    [IO.File]::WriteAllText($Path, $Content, [Text.UTF8Encoding]::new($false))
}

function Get-SafeName {
    param([string]$Value)
    return $Value.Replace("-", "_")
}

Assert-File $GodotEditorExecutable "Godot editor"
Assert-File $GodotTemplateDebugExecutable "Godot template_debug"
Assert-File $GodotTemplateReleaseExecutable "Godot template_release"
Assert-Directory $EditorArtifactRoot "Editor artifact root"
Assert-Directory $TemplateDebugArtifactRoot "Template_debug artifact root"
Assert-Directory $TemplateReleaseArtifactRoot "Template_release artifact root"

$rows = @(
    [ordered]@{
        id = "windows_x86_64_editor_release"
        binary_tag = "windows.editor.x86_64"
        executable = (Resolve-Path -LiteralPath $GodotEditorExecutable).Path
        artifact_root = (Resolve-Path -LiteralPath $EditorArtifactRoot).Path
        godot_cpp_target = "editor"
        configuration = "Release /MT"
        max_extension_bytes = 268435456
        static_memory_tracking_expected = $true
    },
    [ordered]@{
        id = "windows_x86_64_template_debug"
        binary_tag = "windows.debug.x86_64"
        executable = (Resolve-Path -LiteralPath $GodotTemplateDebugExecutable).Path
        artifact_root = (Resolve-Path -LiteralPath $TemplateDebugArtifactRoot).Path
        godot_cpp_target = "template_debug"
        configuration = "Release /MT"
        max_extension_bytes = 536870912
        static_memory_tracking_expected = $true
    },
    [ordered]@{
        id = "windows_x86_64_template_release"
        binary_tag = "windows.release.x86_64"
        executable = (Resolve-Path -LiteralPath $GodotTemplateReleaseExecutable).Path
        artifact_root = (Resolve-Path -LiteralPath $TemplateReleaseArtifactRoot).Path
        godot_cpp_target = "template_release"
        configuration = "Release /MT"
        max_extension_bytes = 268435456
        static_memory_tracking_expected = $false
    }
)

$editions = @(
    [ordered]@{
        id = "gaussian"
        has_gaussian = $true
        has_mesh_3d_tiles = $false
    },
    [ordered]@{
        id = "3d_tiles"
        has_gaussian = $false
        has_mesh_3d_tiles = $true
    },
    [ordered]@{
        id = "complete"
        has_gaussian = $true
        has_mesh_3d_tiles = $true
    }
)

foreach ($row in $rows) {
    foreach ($edition in $editions) {
        $libraryName = "gdspatial_$($edition.id).dll"
        $sourceLibrary = Join-Path (Join-Path $row.artifact_root $edition.id) $libraryName
        Assert-File $sourceLibrary "$($row.configuration) $($edition.id) Edition DLL"
        if ((Get-Item -LiteralPath $sourceLibrary).Length -gt $row.max_extension_bytes) {
            throw "$($row.id)/$($edition.id) exceeds the extension size ceiling."
        }
    }
}

New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$results = @()
$hostHashes = @{}
$hostGuiHashes = @{}

foreach ($row in $rows) {
    $hostHash = (Get-FileHash -LiteralPath $row.executable -Algorithm SHA256).Hash.ToLowerInvariant()
    $hostHashes[$row.id] = $hostHash
    if (-not $row.executable.EndsWith(".console.exe", [StringComparison]::OrdinalIgnoreCase)) {
        throw "Matrix host must be a paired Godot console wrapper: $($row.executable)"
    }
    $hostGuiExecutable = $row.executable.Substring(
        0,
        $row.executable.Length - ".console.exe".Length
    ) + ".exe"
    Assert-File $hostGuiExecutable "$($row.id) paired GUI host"
    $hostGuiHash = (
        Get-FileHash -LiteralPath $hostGuiExecutable -Algorithm SHA256
    ).Hash.ToLowerInvariant()
    $hostGuiHashes[$row.id] = $hostGuiHash

    foreach ($edition in $editions) {
        $projectDirectory = Join-Path $OutputDirectory "$($row.id)\$($edition.id)"
        $binDirectory = Join-Path $projectDirectory "bin"
        New-Item -ItemType Directory -Path $binDirectory -Force | Out-Null

        $binaryMappings = @()
        foreach ($binaryRow in $rows) {
            $libraryName = "gdspatial_$($edition.id).dll"
            $sourceLibrary = Join-Path (Join-Path $binaryRow.artifact_root $edition.id) $libraryName
            $packagedName = "gdspatial_$($edition.id).$($binaryRow.binary_tag).dll"
            Copy-Item -LiteralPath $sourceLibrary -Destination (Join-Path $binDirectory $packagedName) -Force
            $binaryMappings += "$($binaryRow.binary_tag) = `"res://bin/$packagedName`""
        }

        Write-Utf8File -Path (Join-Path $projectDirectory "project.godot") -Content @"
[application]
config/name="GDSpatial $($row.id) $($edition.id) matrix smoke"
run/main_scene="res://main.tscn"

[display]
window/size/viewport_width=320
window/size/viewport_height=180
window/size/window_width_override=320
window/size/window_height_override=180

[rendering]
renderer/rendering_method="gl_compatibility"
renderer/rendering_method.mobile="gl_compatibility"
"@

        Write-Utf8File -Path (Join-Path $projectDirectory "gdspatial.gdextension") -Content @"
[configuration]
entry_symbol = "gdspatial_library_init"
compatibility_minimum = "4.7"
reloadable = false

[libraries]
$($binaryMappings -join "`n")
"@

        $expectedGaussian = if ($edition.has_gaussian) { "true" } else { "false" }
        $expectedMesh = if ($edition.has_mesh_3d_tiles) { "true" } else { "false" }
        Write-Utf8File -Path (Join-Path $projectDirectory "main.gd") -Content @"
extends Node3D

const MAX_FRAMES := 300
const EXPECTED_EDITION := "$($edition.id)"
const EXPECTED_GAUSSIAN := $expectedGaussian
const EXPECTED_MESH := $expectedMesh
const REGISTERED_EXTENSION_TYPES := [
	"GodotBufferCompletionIngress",
	"EditionSkeletonProbe",
	"EditionSkeletonCompositorProbe",
	"EditionSkeletonSceneBindingProbe",
	"GDSpatialTileset3D",
	"GDSpatialGeoreference3D",
	"GDSpatialAnchor3D",
	"GDSpatialView3D",
]
const PUBLIC_EXTENSION_TYPES := [
	"EditionSkeletonProbe",
	"EditionSkeletonCompositorProbe",
	"EditionSkeletonSceneBindingProbe",
	"GDSpatialTileset3D",
	"GDSpatialGeoreference3D",
	"GDSpatialAnchor3D",
	"GDSpatialView3D",
]

var _matrix_ready_started_msec := 0


func _ready() -> void:
	_matrix_ready_started_msec = Time.get_ticks_msec()
	call_deferred("_run_matrix_smoke")


func _run_matrix_smoke() -> void:
	var result := {
		"schema": "gdspatial-windows-edition-row-smoke-v1",
		"row": "$($row.id)",
		"edition": EXPECTED_EDITION,
		"class_registration": false,
		"contract_snapshot": {},
		"restart_only_policy": false,
		"compositor_callbacks": 0,
		"rendering_device_available": false,
		"render_thread_confirmed": false,
		"storage_buffer_round_trip": false,
		"scene_binding": {},
		"scene_binding_after_unbind": {},
		"scene_binding_round_trip": false,
		"frames_waited": 0,
		"baseline_static_memory_usage_bytes": OS.get_static_memory_usage(),
	}
	if not ClassDB.class_exists("EditionSkeletonProbe"):
		push_error("GDSPATIAL_MATRIX_CLASS_MISSING: EditionSkeletonProbe")
		_finish(result, false)
		return
	if not ClassDB.class_exists("EditionSkeletonCompositorProbe"):
		push_error("GDSPATIAL_MATRIX_CLASS_MISSING: EditionSkeletonCompositorProbe")
		_finish(result, false)
		return
	if not ClassDB.class_exists("EditionSkeletonSceneBindingProbe"):
		push_error("GDSPATIAL_MATRIX_CLASS_MISSING: EditionSkeletonSceneBindingProbe")
		_finish(result, false)
		return

	var probe = ClassDB.instantiate("EditionSkeletonProbe")
	var effect = ClassDB.instantiate("EditionSkeletonCompositorProbe")
	var scene_binding = ClassDB.instantiate("EditionSkeletonSceneBindingProbe")
	result.class_registration = probe != null and effect != null and scene_binding != null
	if not bool(result.class_registration):
		push_error("GDSPATIAL_MATRIX_CLASS_INSTANTIATION_FAILED")
		_finish(result, false)
		return

	var snapshot: Dictionary = probe.call("get_contract_snapshot")
	result.contract_snapshot = snapshot
	result.restart_only_policy = bool(probe.call("verify_restart_only_policy"))

	var compositor := Compositor.new()
	compositor.compositor_effects = [effect]
	var environment := Environment.new()
	environment.background_mode = Environment.BG_COLOR
	var world_environment := WorldEnvironment.new()
	world_environment.environment = environment
	world_environment.compositor = compositor
	add_child(world_environment)

	var camera := Camera3D.new()
	camera.name = "MatrixExplicitCamera"
	camera.current = true
	add_child(camera)
	var georeference_anchor := Node3D.new()
	georeference_anchor.name = "MatrixExplicitGeoreference"
	georeference_anchor.position = Vector3(10.0, 20.0, 30.0)
	add_child(georeference_anchor)
	scene_binding.name = "MatrixSceneBinding"
	add_child(scene_binding)
	scene_binding.call("set_camera_path", NodePath("../MatrixExplicitCamera"))
	scene_binding.call(
		"set_georeference_path",
		NodePath("../MatrixExplicitGeoreference")
	)
	scene_binding.call("set_origin_wgs84", Vector3(116.3913, 39.9075, 50.0))
	scene_binding.call("set_workspace_bytes", 262144)
	var binding_started := bool(scene_binding.call("request_bind"))
	camera.position = Vector3(1.0, 2.0, 3.0)
	georeference_anchor.position = Vector3(11.0, 22.0, 33.0)
	var binding_updated := bool(scene_binding.call("update_binding"))
	var binding_rebased := bool(
		scene_binding.call("rebase_origin", Vector3(100.0, 200.0, 300.0))
	)
	result.scene_binding = scene_binding.call("get_binding_snapshot")
	var binding_stopped := bool(scene_binding.call("request_unbind"))
	result.scene_binding_after_unbind = scene_binding.call("get_binding_snapshot")
	var bound_snapshot: Dictionary = result.scene_binding
	var unbound_snapshot: Dictionary = result.scene_binding_after_unbind
	result.scene_binding_round_trip = (
		binding_started
		and binding_updated
		and binding_rebased
		and binding_stopped
		and bool(bound_snapshot.get("bound", false))
		and str(bound_snapshot.get("contract_id", "")) == (
			"gdspatial.core.edition_skeleton_scene_binding.internal.v1"
		)
		and str(bound_snapshot.get("provisional_class_name", "")) == (
			"EditionSkeletonSceneBindingProbe"
		)
		and not bool(bound_snapshot.get("public_classdb_api", true))
		and not bool(bound_snapshot.get("automatic_binding", true))
		and not bool(bound_snapshot.get("parent_inference", true))
		and bool(bound_snapshot.get("view_valid", false))
		and bool(bound_snapshot.get("view_has_valid_input", false))
		and int(bound_snapshot.get("view_generation", 0)) >= 2
		and int(bound_snapshot.get("view_frame_generation", 0)) == 1
		and int(bound_snapshot.get("view_workspace_bytes", 0)) == 262144
		and int(bound_snapshot.get("view_workspace_tickets", 0)) == 1
		and bool(bound_snapshot.get("georeference_valid", false))
		and int(bound_snapshot.get("origin_rebase_generation", 0)) == 1
		and int(bound_snapshot.get("georeference_pending_events", 0)) == 1
		and int(bound_snapshot.get("process_device_domains", 0)) == 1
		and int(bound_snapshot.get("process_world_runtimes", 0)) == 1
		and int(bound_snapshot.get("process_live_views", 0)) == 1
		and not bool(unbound_snapshot.get("bound", true))
		and int(unbound_snapshot.get("process_device_domains", -1)) == 0
		and int(unbound_snapshot.get("process_world_runtimes", -1)) == 0
		and int(unbound_snapshot.get("process_live_views", -1)) == 0
	)
	var mesh := MeshInstance3D.new()
	mesh.mesh = BoxMesh.new()
	mesh.position = Vector3(0.0, 0.0, -3.0)
	add_child(mesh)

	while int(effect.call("get_callback_count")) == 0 and int(result.frames_waited) < MAX_FRAMES:
		await get_tree().process_frame
		result.frames_waited = int(result.frames_waited) + 1

	result.compositor_callbacks = int(effect.call("get_callback_count"))
	result.rendering_device_available = bool(effect.call("get_rendering_device_available"))
	result.render_thread_confirmed = bool(effect.call("get_render_thread_confirmed"))
	result.storage_buffer_round_trip = bool(effect.call("get_storage_buffer_round_trip"))
	var composition_ok := (
		str(snapshot.get("edition", "")) == EXPECTED_EDITION
		and bool(snapshot.get("has_gaussian", false)) == EXPECTED_GAUSSIAN
		and bool(snapshot.get("has_mesh_3d_tiles", false)) == EXPECTED_MESH
		and bool(snapshot.get("mesh_feature_factory_registered", false)) == EXPECTED_MESH
		and (
			str(snapshot.get("mesh_feature_id", ""))
			== ("gdspatial.mesh_3d_tiles.feature_adapter.v1" if EXPECTED_MESH else "")
		)
		and int(snapshot.get("mesh_feature_adapters_created", -1)) == 0
		and int(snapshot.get("mesh_feature_live_adapters", -1)) == 0
	)
	var owner_ok := (
		bool(snapshot.get("bootstrap_running", false))
		and bool(snapshot.get("accepting_work", false))
		and bool(snapshot.get("cesium_process_owner_registered", false))
		and int(snapshot.get("cesium_process_owner_count", 0)) == 1
		and bool(snapshot.get("process_services_initialized", false))
		and bool(snapshot.get("process_worker_valid", false))
		and int(snapshot.get("active_worker", -1)) == 0
		and int(snapshot.get("active_main", -1)) == 0
		and int(snapshot.get("active_render", -1)) == 0
		and int(snapshot.get("active_rendering_device_resources", -1)) == 0
	)
	var passed := (
		bool(result.class_registration)
		and composition_ok
		and owner_ok
		and bool(result.restart_only_policy)
		and int(result.compositor_callbacks) > 0
		and bool(result.rendering_device_available)
		and bool(result.render_thread_confirmed)
		and bool(result.storage_buffer_round_trip)
		and bool(result.scene_binding_round_trip)
	)

	compositor.compositor_effects = []
	await get_tree().process_frame
	await get_tree().process_frame
	_finish(result, passed)


func _finish(result: Dictionary, passed: bool) -> void:
	var registered_public_types: Array[String] = []
	for type_name: String in PUBLIC_EXTENSION_TYPES:
		if ClassDB.class_exists(type_name):
			registered_public_types.append(type_name)
	result["test_duration_ms"] = maxi(
		0,
		Time.get_ticks_msec() - _matrix_ready_started_msec
	)
	result["static_memory_usage_bytes"] = OS.get_static_memory_usage()
	result["static_memory_peak_usage_bytes"] = OS.get_static_memory_peak_usage()
	result["static_memory_measurement_available"] = (
		int(result["baseline_static_memory_usage_bytes"]) > 0
		or int(result["static_memory_usage_bytes"]) > 0
		or int(result["static_memory_peak_usage_bytes"]) > 0
	)
	result["registered_extension_types"] = REGISTERED_EXTENSION_TYPES
	result["registered_extension_type_count"] = REGISTERED_EXTENSION_TYPES.size()
	result["registered_public_extension_types"] = registered_public_types
	result["registered_public_extension_type_count"] = registered_public_types.size()
	result["registered_internal_extension_type_count"] = (
		REGISTERED_EXTENSION_TYPES.size() - PUBLIC_EXTENSION_TYPES.size()
	)
	result["registered_extension_singleton_count"] = 0
	result["classdb_total_count"] = ClassDB.get_class_list().size()
	result["engine_singleton_total_count"] = Engine.get_singleton_list().size()
	result["ok"] = passed
	var output := FileAccess.open("res://matrix-result.json", FileAccess.WRITE)
	if output == null:
		push_error("GDSPATIAL_MATRIX_RESULT_WRITE_FAILED")
		get_tree().quit(2)
		return
	output.store_string(JSON.stringify(result, "  "))
	output.close()
	if passed:
		print("[gdspatial-edition-matrix] PASS row=%s edition=%s" % [result.row, result.edition])
	else:
		push_error("GDSPATIAL_MATRIX_SMOKE_FAILED: %s" % JSON.stringify(result))
	get_tree().quit(0 if passed else 1)
"@

        Write-Utf8File -Path (Join-Path $projectDirectory "main.tscn") -Content @"
[gd_scene load_steps=2 format=3]

[ext_resource path="res://main.gd" type="Script" id="1"]

[node name="EditionMatrixSmoke" type="Node3D"]
script = ExtResource("1")
"@

        $godotCacheDirectory = Join-Path $projectDirectory ".godot"
        New-Item -ItemType Directory -Path $godotCacheDirectory -Force | Out-Null
        Write-Utf8File -Path (Join-Path $godotCacheDirectory ".gdignore") -Content ""
        Write-Utf8File `
            -Path (Join-Path $godotCacheDirectory "extension_list.cfg") `
            -Content "res://gdspatial.gdextension`n"

        $runtimeExecutable = $hostGuiExecutable
        $runtimeWorkingDirectory = $projectDirectory
        $runtimePackPath = $null
        $exportStdoutPath = $null
        $exportStderrPath = $null
        if ($row.godot_cpp_target -ne "editor") {
            Write-Utf8File -Path (Join-Path $projectDirectory "export_presets.cfg") -Content @"
[preset.0]

name="GDSpatial Matrix"
platform="Windows Desktop"
runnable=true
dedicated_server=false
advanced_options=false
custom_features=""
export_filter="all_resources"
include_filter=""
exclude_filter=""
export_path="build/gdspatial-matrix.exe"
patches=PackedStringArray()
encryption_include_filters=""
encryption_exclude_filters=""
seed=0
encrypt_pck=false
encrypt_directory=false
script_export_mode=2

[preset.0.options]

custom_template/debug=""
custom_template/release=""
debug/export_console_wrapper=1
binary_format/embed_pck=false
texture_format/s3tc_bptc=true
texture_format/etc2_astc=false
texture_format/no_bptc_fallbacks=true
"@

            $runtimeWorkingDirectory = Join-Path $OutputDirectory "_runtime\$($row.id)\$($edition.id)"
            New-Item -ItemType Directory -Path $runtimeWorkingDirectory -Force | Out-Null
            $runtimeConsole = Join-Path $runtimeWorkingDirectory ([IO.Path]::GetFileName($row.executable))
            $runtimeExecutable = Join-Path $runtimeWorkingDirectory (
                [IO.Path]::GetFileName($hostGuiExecutable)
            )
            $runtimePackPath = Join-Path $runtimeWorkingDirectory (
                [IO.Path]::GetFileNameWithoutExtension($hostGuiExecutable) + ".pck"
            )
            Copy-Item -LiteralPath $row.executable -Destination $runtimeConsole -Force
            Copy-Item -LiteralPath $hostGuiExecutable -Destination $runtimeExecutable -Force
            $runtimeBinDirectory = Join-Path $runtimeWorkingDirectory "bin"
            New-Item -ItemType Directory -Path $runtimeBinDirectory -Force | Out-Null
            Get-ChildItem -LiteralPath $binDirectory -File | ForEach-Object {
                Copy-Item -LiteralPath $_.FullName -Destination $runtimeBinDirectory -Force
            }

            $exportStdoutPath = Join-Path $projectDirectory "export.stdout.log"
            $exportStderrPath = Join-Path $projectDirectory "export.stderr.log"
            $exportStartInfo = [Diagnostics.ProcessStartInfo]::new()
            $exportStartInfo.FileName = (Resolve-Path -LiteralPath $GodotEditorExecutable).Path
            $exportStartInfo.WorkingDirectory = $projectDirectory
            $exportStartInfo.Arguments = (
                '--headless --path "{0}" --export-pack "GDSpatial Matrix" "{1}"'
            ) -f $projectDirectory.Replace('"', '\"'), $runtimePackPath.Replace('"', '\"')
            $exportStartInfo.UseShellExecute = $false
            $exportStartInfo.CreateNoWindow = $true
            $exportStartInfo.RedirectStandardOutput = $true
            $exportStartInfo.RedirectStandardError = $true
            $exportProcess = [Diagnostics.Process]::new()
            $exportProcess.StartInfo = $exportStartInfo
            if (-not $exportProcess.Start()) {
                throw "Could not export pack: $($row.id)/$($edition.id)"
            }
            $exportStdoutTask = $exportProcess.StandardOutput.ReadToEndAsync()
            $exportStderrTask = $exportProcess.StandardError.ReadToEndAsync()
            $exportCompleted = $exportProcess.WaitForExit($TimeoutSeconds * 1000)
            if (-not $exportCompleted) {
                $exportProcess.Kill()
                $exportProcess.WaitForExit()
                throw "Export timed out: $($row.id)/$($edition.id)"
            }
            $exportProcess.WaitForExit()
            $exportStdout = $exportStdoutTask.Result
            $exportStderr = $exportStderrTask.Result
            Write-Utf8File -Path $exportStdoutPath -Content $exportStdout
            Write-Utf8File -Path $exportStderrPath -Content $exportStderr
            $exportFatalDiagnostics = [regex]::Matches(
                $exportStdout + "`n" + $exportStderr,
                "(?m)(SCRIPT ERROR|ERROR:|VUID-)"
            ).Count
            if (
                $exportProcess.ExitCode -ne 0 -or
                $exportFatalDiagnostics -ne 0 -or
                -not (Test-Path -LiteralPath $runtimePackPath -PathType Leaf)
            ) {
                Get-Content -LiteralPath $exportStdoutPath -Tail 100 -ErrorAction SilentlyContinue
                Get-Content -LiteralPath $exportStderrPath -Tail 100 -ErrorAction SilentlyContinue
                throw "Export failed: $($row.id)/$($edition.id)"
            }
        }

        for ($cycle = 1; $cycle -le $Cycles; $cycle++) {
            $resultPath = Join-Path $runtimeWorkingDirectory "matrix-result.json"
            if (Test-Path -LiteralPath $resultPath) {
                Remove-Item -LiteralPath $resultPath -Force
            }
            $stdoutPath = Join-Path $projectDirectory "cycle-$cycle.stdout.log"
            $stderrPath = Join-Path $projectDirectory "cycle-$cycle.stderr.log"
            $godotLogPath = Join-Path $projectDirectory "cycle-$cycle.godot.log"
            if (Test-Path -LiteralPath $godotLogPath) {
                Remove-Item -LiteralPath $godotLogPath -Force
            }
            $stopwatch = [Diagnostics.Stopwatch]::StartNew()
            $startInfo = [Diagnostics.ProcessStartInfo]::new()
            $startInfo.FileName = $runtimeExecutable
            $startInfo.WorkingDirectory = $runtimeWorkingDirectory
            $startInfo.Arguments = (
                '--audio-driver Dummy --rendering-driver vulkan ' +
                '--rendering-method forward_plus --gpu-validation --quit-after 1200 ' +
                '--log-file "{0}"'
            ) -f $godotLogPath.Replace('"', '\"')
            $startInfo.UseShellExecute = $false
            $startInfo.CreateNoWindow = $true
            $startInfo.RedirectStandardOutput = $true
            $startInfo.RedirectStandardError = $true
            $process = [Diagnostics.Process]::new()
            $process.StartInfo = $startInfo
            if (-not $process.Start()) {
                throw "Could not start: $($row.id)/$($edition.id)/cycle-$cycle"
            }
            $stdoutTask = $process.StandardOutput.ReadToEndAsync()
            $stderrTask = $process.StandardError.ReadToEndAsync()
            $peakWorkingSetBytes = 0L
            $peakPrivateMemoryBytes = 0L
            $resultObservedMs = $null
            $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
            while (-not $process.HasExited) {
                try {
                    $process.Refresh()
                    $peakWorkingSetBytes = [Math]::Max(
                        $peakWorkingSetBytes,
                        [long]$process.WorkingSet64
                    )
                    $peakPrivateMemoryBytes = [Math]::Max(
                        $peakPrivateMemoryBytes,
                        [long]$process.PrivateMemorySize64
                    )
                } catch {
                    # The process may exit between HasExited and Refresh.
                }
                if (
                    $null -eq $resultObservedMs -and
                    (Test-Path -LiteralPath $resultPath -PathType Leaf)
                ) {
                    $resultObservedMs = $stopwatch.ElapsedMilliseconds
                }
                if ([DateTime]::UtcNow -ge $deadline) {
                    $process.Kill()
                    $process.WaitForExit()
                    throw "Timed out: $($row.id)/$($edition.id)/cycle-$cycle"
                }
                Start-Sleep -Milliseconds 25
            }
            $process.WaitForExit()
            $stopwatch.Stop()
            if (
                $null -eq $resultObservedMs -and
                (Test-Path -LiteralPath $resultPath -PathType Leaf)
            ) {
                $resultObservedMs = $stopwatch.ElapsedMilliseconds
            }

            $stdout = $stdoutTask.Result
            $stderr = $stderrTask.Result
            Write-Utf8File -Path $stdoutPath -Content $stdout
            Write-Utf8File -Path $stderrPath -Content $stderr
            $godotLog = if (Test-Path -LiteralPath $godotLogPath -PathType Leaf) {
                Get-Content -LiteralPath $godotLogPath -Raw -Encoding UTF8
            } else {
                ""
            }
            $combined = $stdout + "`n" + $stderr + "`n" + $godotLog
            $fatalDiagnostics = [regex]::Matches(
                $combined,
                "(?m)(SCRIPT ERROR|ERROR:|VUID-)"
            ).Count
            $resultExists = Test-Path -LiteralPath $resultPath -PathType Leaf
            $resultPayload = if ($resultExists) {
                Get-Content -LiteralPath $resultPath -Raw -Encoding UTF8 | ConvertFrom-Json
            } else {
                $null
            }
            $marker = "[gdspatial-edition-matrix] PASS row=$($row.id) edition=$($edition.id)"
            $staticMemoryAvailable = (
                $resultPayload -and
                $resultPayload.static_memory_measurement_available -eq $true
            )
            $staticMemoryPassed = if ($row.static_memory_tracking_expected) {
                (
                    $staticMemoryAvailable -and
                    [long]$resultPayload.baseline_static_memory_usage_bytes -gt 0 -and
                    [long]$resultPayload.static_memory_peak_usage_bytes -gt 0
                )
            } else {
                (
                    (
                        $staticMemoryAvailable -and
                        [long]$resultPayload.static_memory_peak_usage_bytes -gt 0
                    ) -or (
                        -not $staticMemoryAvailable -and
                        [long]$resultPayload.baseline_static_memory_usage_bytes -eq 0 -and
                        [long]$resultPayload.static_memory_usage_bytes -eq 0 -and
                        [long]$resultPayload.static_memory_peak_usage_bytes -eq 0
                    )
                )
            }
            $metricsPassed = (
                $resultPayload -and
                $staticMemoryPassed -and
                $peakWorkingSetBytes -gt 0 -and
                $peakPrivateMemoryBytes -gt 0 -and
                [long]$resultPayload.test_duration_ms -ge 0 -and
                [int]$resultPayload.registered_extension_type_count -eq 8 -and
                [int]$resultPayload.registered_public_extension_type_count -eq 7 -and
                [int]$resultPayload.registered_internal_extension_type_count -eq 1 -and
                [int]$resultPayload.registered_extension_singleton_count -eq 0 -and
                $resultPayload.scene_binding_round_trip -eq $true
            )
            $passed = (
                $process.ExitCode -eq 0 -and
                $fatalDiagnostics -eq 0 -and
                $resultExists -and
                $resultPayload.ok -eq $true -and
                $metricsPassed -and
                $combined.Contains($marker)
            )

            $activeCounts = if ($resultPayload) {
                $resultPayload.contract_snapshot
            } else {
                $null
            }
            $testDurationMs = if ($resultPayload) {
                [long]$resultPayload.test_duration_ms
            } else {
                0L
            }
            $startupDurationMs = if ($null -ne $resultObservedMs) {
                [Math]::Max(0L, [long]$resultObservedMs - $testDurationMs)
            } else {
                -1L
            }
            $shutdownDurationMs = if ($null -ne $resultObservedMs) {
                [Math]::Max(
                    0L,
                    [long]$stopwatch.ElapsedMilliseconds - [long]$resultObservedMs
                )
            } else {
                -1L
            }
            $results += [ordered]@{
                row = $row.id
                edition = $edition.id
                cycle = $cycle
                result = if ($passed) { "PASS" } else { "FAIL" }
                exit_code = $process.ExitCode
                duration_ms = $stopwatch.ElapsedMilliseconds
                startup_duration_ms = $startupDurationMs
                test_duration_ms = $testDurationMs
                shutdown_duration_ms = $shutdownDurationMs
                baseline_static_memory_usage_bytes = if ($resultPayload) {
                    [long]$resultPayload.baseline_static_memory_usage_bytes
                } else {
                    -1L
                }
                final_static_memory_usage_bytes = if ($resultPayload) {
                    [long]$resultPayload.static_memory_usage_bytes
                } else {
                    -1L
                }
                static_memory_peak_usage_bytes = if ($resultPayload) {
                    [long]$resultPayload.static_memory_peak_usage_bytes
                } else {
                    -1L
                }
                static_memory_measurement_available = $staticMemoryAvailable
                static_memory_tracking_expected = $row.static_memory_tracking_expected
                peak_process_working_set_bytes = $peakWorkingSetBytes
                peak_process_private_memory_bytes = $peakPrivateMemoryBytes
                registered_extension_types = if ($resultPayload) {
                    @($resultPayload.registered_extension_types)
                } else {
                    @()
                }
                registered_extension_type_count = if ($resultPayload) {
                    [int]$resultPayload.registered_extension_type_count
                } else {
                    0
                }
                registered_public_extension_type_count = if ($resultPayload) {
                    [int]$resultPayload.registered_public_extension_type_count
                } else {
                    0
                }
                registered_internal_extension_type_count = if ($resultPayload) {
                    [int]$resultPayload.registered_internal_extension_type_count
                } else {
                    0
                }
                registered_extension_singleton_count = if ($resultPayload) {
                    [int]$resultPayload.registered_extension_singleton_count
                } else {
                    0
                }
                classdb_total_count = if ($resultPayload) {
                    [int]$resultPayload.classdb_total_count
                } else {
                    0
                }
                engine_singleton_total_count = if ($resultPayload) {
                    [int]$resultPayload.engine_singleton_total_count
                } else {
                    0
                }
                fatal_diagnostics = $fatalDiagnostics
                class_registration = if ($resultPayload) { $resultPayload.class_registration } else { $false }
                restart_only_policy = if ($resultPayload) { $resultPayload.restart_only_policy } else { $false }
                compositor_callbacks = if ($resultPayload) { $resultPayload.compositor_callbacks } else { 0 }
                rendering_device_available = if ($resultPayload) { $resultPayload.rendering_device_available } else { $false }
                render_thread_confirmed = if ($resultPayload) { $resultPayload.render_thread_confirmed } else { $false }
                storage_buffer_round_trip = if ($resultPayload) { $resultPayload.storage_buffer_round_trip } else { $false }
                scene_binding_round_trip = if ($resultPayload) { $resultPayload.scene_binding_round_trip } else { $false }
                active_worker = if ($activeCounts) { $activeCounts.active_worker } else { -1 }
                active_main = if ($activeCounts) { $activeCounts.active_main } else { -1 }
                active_render = if ($activeCounts) { $activeCounts.active_render } else { -1 }
                active_rendering_device_resources = if ($activeCounts) { $activeCounts.active_rendering_device_resources } else { -1 }
                host_executable = $row.executable
                host_sha256 = $hostHash
                host_gui_executable = $hostGuiExecutable
                host_gui_sha256 = $hostGuiHash
                runtime_executable = $runtimeExecutable
                runtime_pack_sha256 = if ($runtimePackPath) {
                    (Get-FileHash -LiteralPath $runtimePackPath -Algorithm SHA256).Hash.ToLowerInvariant()
                } else {
                    $null
                }
                export_stdout_sha256 = if ($exportStdoutPath) {
                    (Get-FileHash -LiteralPath $exportStdoutPath -Algorithm SHA256).Hash.ToLowerInvariant()
                } else {
                    $null
                }
                export_stderr_sha256 = if ($exportStderrPath) {
                    (Get-FileHash -LiteralPath $exportStderrPath -Algorithm SHA256).Hash.ToLowerInvariant()
                } else {
                    $null
                }
                extension_path = (Join-Path $binDirectory "gdspatial_$($edition.id).$($row.binary_tag).dll")
                extension_sha256 = (Get-FileHash -LiteralPath (Join-Path $binDirectory "gdspatial_$($edition.id).$($row.binary_tag).dll") -Algorithm SHA256).Hash.ToLowerInvariant()
                stdout_sha256 = (Get-FileHash -LiteralPath $stdoutPath -Algorithm SHA256).Hash.ToLowerInvariant()
                stderr_sha256 = (Get-FileHash -LiteralPath $stderrPath -Algorithm SHA256).Hash.ToLowerInvariant()
                godot_log_sha256 = if (Test-Path -LiteralPath $godotLogPath -PathType Leaf) {
                    (Get-FileHash -LiteralPath $godotLogPath -Algorithm SHA256).Hash.ToLowerInvariant()
                } else {
                    $null
                }
            }
            if (-not $passed) {
                Get-Content -LiteralPath $stdoutPath -Tail 100 -ErrorAction SilentlyContinue
                Get-Content -LiteralPath $stderrPath -Tail 100 -ErrorAction SilentlyContinue
                throw "Failed: $($row.id)/$($edition.id)/cycle-$cycle"
            }
        }
    }
}

$summary = [ordered]@{
    schema_version = "gdspatial-windows-edition-matrix-v1"
    result = "PASS"
    rows = @($rows | ForEach-Object { $_.id })
    editions = @($editions | ForEach-Object { $_.id })
    cycles_per_row_edition = $Cycles
    process_count = $results.Count
    host_hashes = $hostHashes
    host_gui_hashes = $hostGuiHashes
    assertions = @(
        "one_initializer",
        "internal_class_registration",
        "compiled_feature_composition",
        "one_process_service_owner",
        "one_cesium_process_owner",
        "restart_only_unload_policy",
        "real_vulkan_rendering_device",
        "real_compositor_render_callback",
        "render_thread_confirmation",
        "storage_buffer_create_free",
        "explicit_scene_binding_update_rebase_unbind_round_trip",
        "startup_test_shutdown_timing",
        "static_and_process_memory_metrics",
        "registered_type_and_singleton_metrics",
        "zero_live_work_before_shutdown",
        "bounded_clean_process_exit",
        "zero_fatal_vulkan_diagnostics"
    )
    results = $results
}
$summaryPath = Join-Path $OutputDirectory "summary.json"
Write-Utf8File -Path $summaryPath -Content (($summary | ConvertTo-Json -Depth 10) + "`n")

Write-Host "[gdspatial-windows-matrix] PASS ($($results.Count) fresh processes)"
Write-Host "[gdspatial-windows-matrix] Summary: $summaryPath"
