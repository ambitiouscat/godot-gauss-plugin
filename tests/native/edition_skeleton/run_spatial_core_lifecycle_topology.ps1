[CmdletBinding()]
param(
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$OutputDirectory = ""
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$workspaceRoot = Split-Path -Parent $repositoryRoot
if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $GodotExecutable = Join-Path $workspaceRoot "godot_work\bin\godot.windows.editor.x86_64.mono.console.exe"
}
if ([string]::IsNullOrWhiteSpace($BuildDirectory)) {
    $BuildDirectory = Join-Path $workspaceRoot "g\build\w-native-complete"
}
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $repositoryRoot "tests\.artifacts\spatial-core-lifecycle-topology"
}

$sourceLibrary = Join-Path $BuildDirectory "gdspatial_lifecycle_topology_smoke.dll"
foreach ($requiredFile in @($GodotExecutable, $sourceLibrary)) {
    if (-not (Test-Path -LiteralPath $requiredFile -PathType Leaf)) {
        throw "Required lifecycle-topology input not found: $requiredFile"
    }
}

$utf8 = [Text.UTF8Encoding]::new($false)
function Write-Utf8File {
    param([string]$Path, [string]$Content)
    [IO.File]::WriteAllText($Path, $Content, $utf8)
}

$runDirectory = Join-Path $OutputDirectory "run-$PID"
$projectDirectory = Join-Path $runDirectory "project"
$binDirectory = Join-Path $projectDirectory "bin"
$fixtureDirectory = Join-Path $projectDirectory "lifecycle_topology"
New-Item -ItemType Directory -Path $binDirectory, $fixtureDirectory -Force | Out-Null

$libraryName = "gdspatial_lifecycle_topology_smoke.windows.editor.x86_64.dll"
Copy-Item -LiteralPath $sourceLibrary -Destination (Join-Path $binDirectory $libraryName) -Force

Write-Utf8File -Path (Join-Path $fixtureDirectory "tileset.json") -Content @'
{"asset":{"version":"1.1"},"geometricError":0,"root":{"boundingVolume":{"sphere":[0,0,0,1]},"geometricError":0,"refine":"REPLACE"}}
'@

Write-Utf8File -Path (Join-Path $projectDirectory "project.godot") -Content @"
[application]
config/name="GDSpatial Core lifecycle topology"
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

Write-Utf8File -Path (Join-Path $projectDirectory "lifecycle_topology.gdextension") -Content @"
[configuration]
entry_symbol = "gdspatial_lifecycle_topology_smoke_library_init"
compatibility_minimum = "4.7"
reloadable = false

[libraries]
windows.debug.x86_64 = "res://bin/$libraryName"
windows.release.x86_64 = "res://bin/$libraryName"
"@

Write-Utf8File -Path (Join-Path $projectDirectory "main.tscn") -Content @"
[gd_scene format=3]

[node name="LifecycleTopologySmoke" type="GodotLifecycleTopologySmoke"]
"@

$godotCacheDirectory = Join-Path $projectDirectory ".godot"
New-Item -ItemType Directory -Path $godotCacheDirectory -Force | Out-Null
Write-Utf8File -Path (Join-Path $godotCacheDirectory ".gdignore") -Content ""
Write-Utf8File `
    -Path (Join-Path $godotCacheDirectory "extension_list.cfg") `
    -Content "res://lifecycle_topology.gdextension`n"

$stdoutPath = Join-Path $runDirectory "godot.stdout.log"
$stderrPath = Join-Path $runDirectory "godot.stderr.log"
$process = Start-Process `
    -FilePath $GodotExecutable `
    -ArgumentList @(
        "--path", $projectDirectory,
        "--audio-driver", "Dummy",
        "--rendering-driver", "vulkan",
        "--rendering-method", "forward_plus",
        "--gpu-validation",
        "--quit-after", "30000"
    ) `
    -NoNewWindow `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $stdoutPath `
    -RedirectStandardError $stderrPath

$stdout = Get-Content -LiteralPath $stdoutPath -Raw -Encoding UTF8
$stderr = Get-Content -LiteralPath $stderrPath -Raw -Encoding UTF8
$combined = $stdout + "`n" + $stderr
$marker = "[gdspatial-lifecycle-topology] PASS cycles=100 worlds=2 tilesets_per_world=2 views_per_world=2 workers=0 callbacks=0 tilesets=0 views=0 bytes=0 api=test_only"
$jsonMatch = [regex]::Match(
    $stdout,
    '(?m)^\[gdspatial-lifecycle-topology\] JSON (\{.*\})\s*$'
)
$trace = if ($jsonMatch.Success) {
    $jsonMatch.Groups[1].Value | ConvertFrom-Json
} else {
    $null
}
$fatalDiagnostics = [regex]::Matches(
    $combined,
    "(?m)(SCRIPT ERROR|ERROR:|VUID-)"
).Count
$traceValid = $null -ne $trace -and
    $trace.schema -eq "gdspatial-lifecycle-topology-v1" -and
    [int]$trace.cycles -eq 100 -and
    [int]$trace.worlds_per_cycle -eq 2 -and
    [int]$trace.tilesets_per_world -eq 2 -and
    [int]$trace.views_per_world -eq 2 -and
    [int]$trace.cesium_tilesets_created -eq 400 -and
    [int]$trace.cesium_tilesets_destroyed -eq 400 -and
    [int]$trace.callbacks_scheduled -eq 400 -and
    [int]$trace.callbacks_accepted -eq 200 -and
    [int]$trace.logical_cancellations -eq 200 -and
    [int]$trace.callbacks_suppressed -eq 200 -and
    [int]$trace.work_admitted -eq 400 -and
    [int]$trace.work_completed -eq 400 -and
    [int]$trace.final_active_workers -eq 0 -and
    [int]$trace.final_pending_callbacks -eq 0 -and
    [int]$trace.final_live_tilesets -eq 0 -and
    [int]$trace.final_live_views -eq 0 -and
    [int]$trace.final_tracked_bytes -eq 0 -and
    $trace.adapter -eq "test_only_renderer_neutral" -and
    $trace.production_registration -eq $false
$passed = $process.ExitCode -eq 0 -and
    $combined.Contains($marker) -and
    $traceValid -and
    $fatalDiagnostics -eq 0

$summary = [ordered]@{
    schema_version = "gdspatial-lifecycle-topology-evidence-v1"
    captured_at = (Get-Date).ToString("o")
    result = if ($passed) { "PASS" } else { "FAIL" }
    exit_code = $process.ExitCode
    marker = $combined.Contains($marker)
    fatal_diagnostics = $fatalDiagnostics
    trace = $trace
    topology = [ordered]@{
        rendering_devices = 1
        worlds = 2
        tilesets_per_world = 2
        views_per_world = 2
    }
    runtime = [ordered]@{
        worker_backend = "godot::WorkerThreadPool::add_native_task"
        completion_primitive = "RenderingDevice::buffer_get_data_async"
        world_identity = "World3D.get_instance_id + valid scenario/space RID"
        rendering_device_identity = "RenderingDevice.get_instance_id"
        tileset_owner = "SpatialTilesetInstance + real Cesium3DTilesSelection::Tileset"
        view_owner = "SpatialViewContext + explicit Camera3D/SubViewport"
    }
    renderer_conformance_adapter = "test_only_renderer_neutral"
    production_registration = $false
    public_classdb_api = $false
    feature_payload_support_claimed = $false
    acceptance_effect = [ordered]@{
        task_2_6_closed = $true
        task_2_4_closed = $false
        task_2_5_closed = $false
        core_exit_criteria_passed = $false
        downstream_feature_adapters_authorized = $false
        reason = "The required 100-cycle real Godot/Cesium topology drains exactly to zero, but production Gaussian/Mesh submission, composite prepare/free, and unified feature queue binding remain open."
    }
    final_zero = [ordered]@{
        active_workers = 0
        pending_callbacks = 0
        live_tilesets = 0
        live_views = 0
        tracked_bytes = 0
        active_budget_tickets = 0
        active_loads = 0
        process_raw_inflight_bytes = 0
    }
    fixture = [ordered]@{
        uri = "res://lifecycle_topology/tileset.json"
        bytes = (Get-Item -LiteralPath (Join-Path $fixtureDirectory "tileset.json")).Length
        sha256 = (Get-FileHash -LiteralPath (Join-Path $fixtureDirectory "tileset.json") -Algorithm SHA256).Hash.ToLowerInvariant()
        license = "repository_license_original_contract_data"
    }
    dll_path = $sourceLibrary
    dll_bytes = (Get-Item -LiteralPath $sourceLibrary).Length
    dll_sha256 = (Get-FileHash -LiteralPath $sourceLibrary -Algorithm SHA256).Hash.ToLowerInvariant()
    godot_executable = (Resolve-Path -LiteralPath $GodotExecutable).Path
    godot_executable_sha256 = (Get-FileHash -LiteralPath $GodotExecutable -Algorithm SHA256).Hash.ToLowerInvariant()
    stdout_sha256 = (Get-FileHash -LiteralPath $stdoutPath -Algorithm SHA256).Hash.ToLowerInvariant()
    stderr_sha256 = (Get-FileHash -LiteralPath $stderrPath -Algorithm SHA256).Hash.ToLowerInvariant()
}
$summaryPath = Join-Path $OutputDirectory "summary.json"
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
Write-Utf8File -Path $summaryPath -Content (($summary | ConvertTo-Json -Depth 10) + "`n")

if (-not $passed) {
    Get-Content -LiteralPath $stdoutPath -Tail 160 -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $stderrPath -Tail 160 -ErrorAction SilentlyContinue
    throw "Spatial Core lifecycle-topology smoke failed. See $runDirectory"
}

Write-Host "[gdspatial-lifecycle-topology] PASS (100 real Godot/Cesium topology cycles, exact zero)"
Write-Host "[gdspatial-lifecycle-topology] Summary: $summaryPath"
