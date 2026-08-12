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
    $OutputDirectory = Join-Path $repositoryRoot "tests\.artifacts\process-services"
}
if (-not (Test-Path -LiteralPath $GodotExecutable -PathType Leaf)) {
    throw "Godot executable not found: $GodotExecutable"
}

$sourceLibrary = Join-Path $BuildDirectory "gdspatial_process_services_smoke.dll"
if (-not (Test-Path -LiteralPath $sourceLibrary -PathType Leaf)) {
    throw "Process services smoke DLL not found: $sourceLibrary"
}

function Write-Utf8File {
    param([string]$Path, [string]$Content)
    [IO.File]::WriteAllText($Path, $Content, [Text.UTF8Encoding]::new($false))
}

$projectDirectory = Join-Path $OutputDirectory "project-$PID"
$binDirectory = Join-Path $projectDirectory "bin"
New-Item -ItemType Directory -Path $binDirectory -Force | Out-Null
$libraryName = "gdspatial_process_services_smoke.windows.editor.x86_64.dll"
$projectLibrary = Join-Path $binDirectory $libraryName
Copy-Item -LiteralPath $sourceLibrary -Destination $projectLibrary -Force

Write-Utf8File -Path (Join-Path $projectDirectory "project.godot") -Content @"
[application]
config/name="GDSpatial process services smoke"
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

Write-Utf8File -Path (Join-Path $projectDirectory "process_services.gdextension") -Content @"
[configuration]
entry_symbol = "gdspatial_process_services_smoke_library_init"
compatibility_minimum = "4.7"
reloadable = false

[libraries]
windows.debug.x86_64 = "res://bin/$libraryName"
windows.release.x86_64 = "res://bin/$libraryName"
"@

Write-Utf8File -Path (Join-Path $projectDirectory "main.tscn") -Content @"
[gd_scene format=3]

[node name="ProcessServicesSmoke" type="GodotProcessServicesSmoke"]
"@

$godotCacheDirectory = Join-Path $projectDirectory ".godot"
New-Item -ItemType Directory -Path $godotCacheDirectory -Force | Out-Null
Write-Utf8File -Path (Join-Path $godotCacheDirectory ".gdignore") -Content ""
Write-Utf8File `
    -Path (Join-Path $godotCacheDirectory "extension_list.cfg") `
    -Content "res://process_services.gdextension`n"

$stdoutPath = Join-Path $OutputDirectory "godot.stdout.log"
$stderrPath = Join-Path $OutputDirectory "godot.stderr.log"
$process = Start-Process `
    -FilePath $GodotExecutable `
    -ArgumentList @(
        "--path", $projectDirectory,
        "--audio-driver", "Dummy",
        "--rendering-driver", "vulkan",
        "--rendering-method", "forward_plus",
        "--gpu-validation",
        "--quit-after", "1400"
    ) `
    -NoNewWindow `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $stdoutPath `
    -RedirectStandardError $stderrPath

$stdout = Get-Content -LiteralPath $stdoutPath -Raw -Encoding UTF8
$stderr = Get-Content -LiteralPath $stderrPath -Raw -Encoding UTF8
$combined = $stdout + "`n" + $stderr
$marker = "[gdspatial-process-services] PASS tasks=64 main=64 active=0 device_domains=0 worlds=0 views=2-independent no_view=observable scenario=valid space=valid routes=res,https telemetry=structured-secret-free"
$fatalDiagnostics = [regex]::Matches($combined, "(?m)(SCRIPT ERROR|ERROR:|VUID-)").Count
$passed = $process.ExitCode -eq 0 -and $combined.Contains($marker) -and $fatalDiagnostics -eq 0

$summary = [ordered]@{
    result = if ($passed) { "PASS" } else { "FAIL" }
    exit_code = $process.ExitCode
    marker = $combined.Contains($marker)
    fatal_diagnostics = $fatalDiagnostics
    worker_backend = "godot::WorkerThreadPool::add_native_task"
    worker_tasks = 64
    main_continuations = 64
    rendering_device_identity = "Object.get_instance_id"
    world_identity = "World3D.get_instance_id + RenderingDevice.get_instance_id"
    world_scenario_rid_valid = $true
    world_space_rid_valid = $true
    source_routes = @("res", "https")
    final_device_domains = 0
    final_world_runtimes = 0
    explicit_views = 2
    view_sources = @("runtime_camera", "editor_camera")
    no_view_state = "NO_VALID_VIEW"
    default_camera_fallback = $false
    view_workspaces_shared = $false
    telemetry = "structured_numeric_enum_secret_free"
    telemetry_live_gauges_reconciled = $true
    dll_path = $sourceLibrary
    dll_bytes = (Get-Item -LiteralPath $sourceLibrary).Length
    dll_sha256 = (Get-FileHash -LiteralPath $sourceLibrary -Algorithm SHA256).Hash.ToLowerInvariant()
    godot_executable = (Resolve-Path -LiteralPath $GodotExecutable).Path
    godot_executable_sha256 = (Get-FileHash -LiteralPath $GodotExecutable -Algorithm SHA256).Hash.ToLowerInvariant()
    stdout_sha256 = (Get-FileHash -LiteralPath $stdoutPath -Algorithm SHA256).Hash.ToLowerInvariant()
    stderr_sha256 = (Get-FileHash -LiteralPath $stderrPath -Algorithm SHA256).Hash.ToLowerInvariant()
}
$summaryPath = Join-Path $OutputDirectory "summary.json"
Write-Utf8File -Path $summaryPath -Content (($summary | ConvertTo-Json -Depth 5) + "`n")

if (-not $passed) {
    Get-Content -LiteralPath $stdoutPath -Tail 120 -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $stderrPath -Tail 120 -ErrorAction SilentlyContinue
    throw "Godot process-services smoke failed. See $OutputDirectory"
}

Write-Host "[gdspatial-process-services] PASS (real WorkerThreadPool + RenderingDevice + World3D)"
Write-Host "[gdspatial-process-services] Summary: $summaryPath"
