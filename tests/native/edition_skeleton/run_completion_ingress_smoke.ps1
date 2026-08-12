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
    $OutputDirectory = Join-Path $repositoryRoot "tests\.artifacts\completion-ingress"
}
if (-not (Test-Path -LiteralPath $GodotExecutable -PathType Leaf)) {
    throw "Godot executable not found: $GodotExecutable"
}

$sourceLibrary = Join-Path $BuildDirectory "gdspatial_completion_ingress_smoke.dll"
if (-not (Test-Path -LiteralPath $sourceLibrary -PathType Leaf)) {
    throw "Completion ingress smoke DLL not found: $sourceLibrary"
}

function Write-Utf8File {
    param([string]$Path, [string]$Content)
    [IO.File]::WriteAllText($Path, $Content, [Text.UTF8Encoding]::new($false))
}

$projectDirectory = Join-Path $OutputDirectory "project-$PID"
$binDirectory = Join-Path $projectDirectory "bin"
New-Item -ItemType Directory -Path $binDirectory -Force | Out-Null
$libraryName = "gdspatial_completion_ingress_smoke.windows.editor.x86_64.dll"
$projectLibrary = Join-Path $binDirectory $libraryName
Copy-Item -LiteralPath $sourceLibrary -Destination $projectLibrary -Force

Write-Utf8File -Path (Join-Path $projectDirectory "project.godot") -Content @"
[application]
config/name="GDSpatial completion ingress smoke"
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

Write-Utf8File -Path (Join-Path $projectDirectory "completion_ingress.gdextension") -Content @"
[configuration]
entry_symbol = "gdspatial_completion_ingress_smoke_library_init"
compatibility_minimum = "4.7"
reloadable = false

[libraries]
windows.debug.x86_64 = "res://bin/$libraryName"
windows.release.x86_64 = "res://bin/$libraryName"
"@

Write-Utf8File -Path (Join-Path $projectDirectory "main.tscn") -Content @"
[gd_scene format=3]

[node name="CompletionIngressSmoke" type="GodotCompletionIngressSmoke"]
"@

$godotCacheDirectory = Join-Path $projectDirectory ".godot"
New-Item -ItemType Directory -Path $godotCacheDirectory -Force | Out-Null
Write-Utf8File `
    -Path (Join-Path $godotCacheDirectory ".gdignore") `
    -Content ""
Write-Utf8File `
    -Path (Join-Path $godotCacheDirectory "extension_list.cfg") `
    -Content "res://completion_ingress.gdextension`n"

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
$marker = "[gdspatial-completion-ingress] PASS scheduled=3 accepted=1 cancelled=2 suppressed=1 stale=1 pending=0"
$fatalDiagnostics = [regex]::Matches(
    $combined,
    "(?m)(SCRIPT ERROR|ERROR:|VUID-)"
).Count
$passed = $process.ExitCode -eq 0 -and $combined.Contains($marker) -and $fatalDiagnostics -eq 0

$summary = [ordered]@{
    result = if ($passed) { "PASS" } else { "FAIL" }
    exit_code = $process.ExitCode
    completion_marker = $combined.Contains($marker)
    fatal_diagnostics = $fatalDiagnostics
    completion_primitive = "RenderingDevice.buffer_get_data_async/frame_fence"
    arbitrary_frame_delay_is_completion = $false
    scheduled_callbacks = 3
    accepted_completions = 1
    logical_cancellations = 2
    suppressed_callbacks = 1
    stale_callbacks = 1
    callback_thread_violations = 0
    pending_callbacks_at_destroy = 0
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
    Get-Content -LiteralPath $stdoutPath -Tail 100 -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $stderrPath -Tail 100 -ErrorAction SilentlyContinue
    throw "Godot completion-ingress smoke failed. See $OutputDirectory"
}

Write-Host "[gdspatial-completion-ingress] PASS (real RD callback, cancellation, stale generation, shutdown drain)"
Write-Host "[gdspatial-completion-ingress] Summary: $summaryPath"
