[CmdletBinding()]
param(
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$OutputDirectory = ""
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$workspaceRoot = Split-Path -Parent $repositoryRoot
$sourcePath = Join-Path $repositoryRoot "native\tests\godot_gaussian_completion_smoke.cpp"
$cmakePath = Join-Path $repositoryRoot "native\CMakeLists.txt"

if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $GodotExecutable = Join-Path $workspaceRoot "godot_work\bin\godot.windows.editor.x86_64.mono.console.exe"
}
if ([string]::IsNullOrWhiteSpace($BuildDirectory)) {
    $BuildDirectory = Join-Path $workspaceRoot "g\build\w-native-complete"
}
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $repositoryRoot "tests\.artifacts\gaussian-completion"
}

foreach ($requiredFile in @($GodotExecutable, $sourcePath, $cmakePath)) {
    if (-not (Test-Path -LiteralPath $requiredFile -PathType Leaf)) {
        throw "Required file not found: $requiredFile"
    }
}
if (-not (Test-Path -LiteralPath $BuildDirectory -PathType Container)) {
    throw "Build directory not found: $BuildDirectory"
}

function Write-Utf8File {
    param([string]$Path, [string]$Content)
    [IO.File]::WriteAllText($Path, $Content, [Text.UTF8Encoding]::new($false))
}

function Assert-Condition {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) {
        throw $Message
    }
}

$sourceText = Get-Content -LiteralPath $sourcePath -Raw -Encoding UTF8
$cmakeText = Get-Content -LiteralPath $cmakePath -Raw -Encoding UTF8
Assert-Condition $sourceText.Contains("stress_cycles = 1000") `
    "The mandatory 1,000-cycle stress count changed."
Assert-Condition $sourceText.Contains("topology_cycles = 100") `
    "The mandatory 100-cycle topology count changed."
Assert-Condition $sourceText.Contains("expected_rid_sets") `
    "The mandatory RID lifecycle proof is missing."
Assert-Condition $sourceText.Contains("buffer_get_data_async") `
    "The completion-backed asynchronous readback is missing."
Assert-Condition $sourceText.Contains("compute_list_dispatch") `
    "The real RD consumer dispatch is missing."
Assert-Condition (-not $sourceText.Contains("->buffer_get_data(")) `
    "The spike regressed to blocking buffer_get_data."
Assert-Condition (-not $sourceText.Contains("->sync(")) `
    "The spike regressed to blocking RenderingDevice.sync."
Assert-Condition $cmakeText.Contains("gdspatial_gaussian_completion_smoke") `
    "The Gaussian completion smoke target is absent."

& cmake --build $BuildDirectory `
    --config Release `
    --target gdspatial_gaussian_completion_smoke `
    --parallel 16
if ($LASTEXITCODE -ne 0) {
    throw "Failed to build gdspatial_gaussian_completion_smoke."
}

$sourceLibrary = Join-Path $BuildDirectory "gdspatial_gaussian_completion_smoke.dll"
if (-not (Test-Path -LiteralPath $sourceLibrary -PathType Leaf)) {
    throw "Gaussian completion smoke DLL not found: $sourceLibrary"
}

$runId = "{0}-{1}" -f (Get-Date -Format "yyyyMMdd-HHmmss"), $PID
$runDirectory = Join-Path $OutputDirectory $runId
$projectDirectory = Join-Path $runDirectory "project"
$binDirectory = Join-Path $projectDirectory "bin"
New-Item -ItemType Directory -Path $binDirectory -Force | Out-Null

$libraryName = "gdspatial_gaussian_completion_smoke.windows.editor.x86_64.dll"
Copy-Item `
    -LiteralPath $sourceLibrary `
    -Destination (Join-Path $binDirectory $libraryName) `
    -Force

Write-Utf8File -Path (Join-Path $projectDirectory "project.godot") -Content @"
[application]
config/name="GDSpatial Gaussian completion smoke"
run/main_scene="res://main.tscn"

[display]
window/size/viewport_width=320
window/size/viewport_height=180
window/size/window_width_override=320
window/size/window_height_override=180

[rendering]
renderer/rendering_method="forward_plus"
renderer/rendering_method.mobile="forward_plus"
"@

Write-Utf8File -Path (Join-Path $projectDirectory "gaussian_completion.gdextension") -Content @"
[configuration]
entry_symbol = "gdspatial_gaussian_completion_smoke_library_init"
compatibility_minimum = "4.7"
reloadable = false

[libraries]
windows.debug.x86_64 = "res://bin/$libraryName"
windows.release.x86_64 = "res://bin/$libraryName"
"@

Write-Utf8File -Path (Join-Path $projectDirectory "main.tscn") -Content @"
[gd_scene format=3]

[node name="GaussianCompletionSmoke" type="GodotGaussianCompletionSmoke"]
"@

$godotCacheDirectory = Join-Path $projectDirectory ".godot"
New-Item -ItemType Directory -Path $godotCacheDirectory -Force | Out-Null
Write-Utf8File `
    -Path (Join-Path $godotCacheDirectory ".gdignore") `
    -Content ""
Write-Utf8File `
    -Path (Join-Path $godotCacheDirectory "extension_list.cfg") `
    -Content "res://gaussian_completion.gdextension`n"

$stdoutPath = Join-Path $runDirectory "godot.stdout.log"
$stderrPath = Join-Path $runDirectory "godot.stderr.log"
$timer = [Diagnostics.Stopwatch]::StartNew()
$process = Start-Process `
    -FilePath $GodotExecutable `
    -ArgumentList @(
        "--path", $projectDirectory,
        "--audio-driver", "Dummy",
        "--rendering-driver", "vulkan",
        "--rendering-method", "forward_plus",
        "--gpu-validation",
        "--quit-after", "12000"
    ) `
    -NoNewWindow `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $stdoutPath `
    -RedirectStandardError $stderrPath
$timer.Stop()

$stdout = Get-Content -LiteralPath $stdoutPath -Raw -Encoding UTF8
$stderr = Get-Content -LiteralPath $stderrPath -Raw -Encoding UTF8
$combined = $stdout + "`n" + $stderr
$marker = "[gdspatial-gaussian-completion] PASS cycles=1000 uploads=1000 consumers=1000 retirements=1000 page_b=500 page_c=500 early_reuse=0 wrong_payload=0 pending=0"
$lifecycleMarker = "[gdspatial-gaussian-completion] LIFECYCLE topology_cycles=100 rid_cycles=100 rid_sets_created=100 rid_sets_destroyed=100 loader_leases=100 final_pages=0 final_rids=0 final_callbacks=0 final_reservations=0 final_pending_retirement_bytes=0 final_loader_leases=0"
$metricsMatch = [regex]::Match(
    $combined,
    "\[gdspatial-gaussian-completion\] METRICS page_upload_bytes=(\d+) metadata_bytes=(\d+) overlap_entries=(\d+) view_a_workspace_bytes=(\d+) view_b_workspace_bytes=(\d+) upload_completion_total_us=(\d+) upload_completion_max_us=(\d+) consumer_completion_total_us=(\d+) consumer_completion_max_us=(\d+)"
)
$metricsValid = $metricsMatch.Success -and
    [uint64]$metricsMatch.Groups[1].Value -eq 1223232000 -and
    [uint64]$metricsMatch.Groups[2].Value -eq 3200 -and
    [uint64]$metricsMatch.Groups[3].Value -eq 51200 -and
    [uint64]$metricsMatch.Groups[4].Value -eq 409600 -and
    [uint64]$metricsMatch.Groups[5].Value -eq 921600
$validationLayerLoaded = $combined.Contains(
    'Insert instance layer "VK_LAYER_KHRONOS_validation"'
)
$fatalDiagnostics = [regex]::Matches(
    $combined,
    "(?m)(SCRIPT ERROR|ERROR:|VUID-)"
).Count
$passed = $process.ExitCode -eq 0 -and
    $combined.Contains($marker) -and
    $combined.Contains($lifecycleMarker) -and
    $metricsValid -and
    $validationLayerLoaded -and
    $fatalDiagnostics -eq 0

$summary = [ordered]@{
    schema = "gdspatial-gaussian-completion-smoke-summary-v1"
    captured_at = [DateTime]::UtcNow.ToString("o")
    platform = "windows_x86_64"
    result = if ($passed) { "PASS" } else { "FAIL" }
    exit_code = $process.ExitCode
    elapsed_milliseconds = $timer.ElapsedMilliseconds
    completion_marker = $combined.Contains($marker)
    lifecycle_marker = $combined.Contains($lifecycleMarker)
    metrics_marker = $metricsValid
    validation_layer_loaded = $validationLayerLoaded
    fatal_diagnostics = $fatalDiagnostics
    completion_primitive = "RenderingDevice.buffer_get_data_async/frame_fence"
    blocking_sync_used = $false
    arbitrary_frame_delay_is_completion = $false
    stress_cycles = 1000
    uploads = 1000
    upload_completions = 1000
    consumer_dispatches = 1000
    retirement_completions = 1000
    page_b_observations = 500
    page_c_observations = 500
    early_reuse_attempts = 0
    wrong_payload_observations = 0
    pending_callbacks_at_destroy = 0
    topology_cycles = 100
    rid_lifecycle_cycles = 100
    rid_sets_created = 100
    rid_sets_destroyed = 100
    loader_leases = 100
    final_prototype_pages = 0
    final_rids = 0
    final_reservations = 0
    final_pending_retirement_bytes = 0
    final_loader_leases = 0
    core_ready_before_callback = $false
    core_ready_after_callback = $true
    frame_boundary_commit_required = $true
    page_bytes = 3840
    topology_page_upload_bytes = if ($metricsMatch.Success) { [uint64]$metricsMatch.Groups[1].Value } else { 0 }
    topology_metadata_bytes = if ($metricsMatch.Success) { [uint64]$metricsMatch.Groups[2].Value } else { 0 }
    topology_overlap_entries = if ($metricsMatch.Success) { [uint64]$metricsMatch.Groups[3].Value } else { 0 }
    view_a_workspace_bytes = if ($metricsMatch.Success) { [uint64]$metricsMatch.Groups[4].Value } else { 0 }
    view_b_workspace_bytes = if ($metricsMatch.Success) { [uint64]$metricsMatch.Groups[5].Value } else { 0 }
    upload_completion_total_us = if ($metricsMatch.Success) { [uint64]$metricsMatch.Groups[6].Value } else { 0 }
    upload_completion_max_us = if ($metricsMatch.Success) { [uint64]$metricsMatch.Groups[7].Value } else { 0 }
    consumer_completion_total_us = if ($metricsMatch.Success) { [uint64]$metricsMatch.Groups[8].Value } else { 0 }
    consumer_completion_max_us = if ($metricsMatch.Success) { [uint64]$metricsMatch.Groups[9].Value } else { 0 }
    source_path = $sourcePath
    source_sha256 = (Get-FileHash -LiteralPath $sourcePath -Algorithm SHA256).Hash.ToLowerInvariant()
    dll_path = $sourceLibrary
    dll_bytes = (Get-Item -LiteralPath $sourceLibrary).Length
    dll_sha256 = (Get-FileHash -LiteralPath $sourceLibrary -Algorithm SHA256).Hash.ToLowerInvariant()
    godot_executable = (Resolve-Path -LiteralPath $GodotExecutable).Path
    godot_executable_sha256 = (Get-FileHash -LiteralPath $GodotExecutable -Algorithm SHA256).Hash.ToLowerInvariant()
    stdout_sha256 = (Get-FileHash -LiteralPath $stdoutPath -Algorithm SHA256).Hash.ToLowerInvariant()
    stderr_sha256 = (Get-FileHash -LiteralPath $stderrPath -Algorithm SHA256).Hash.ToLowerInvariant()
    run_directory = $runDirectory
}
$runSummaryPath = Join-Path $runDirectory "summary.json"
$summaryPath = Join-Path $OutputDirectory "summary.json"
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$summaryJson = ($summary | ConvertTo-Json -Depth 5) + "`n"
Write-Utf8File -Path $runSummaryPath -Content $summaryJson
Write-Utf8File -Path $summaryPath -Content $summaryJson

if (-not $passed) {
    Get-Content -LiteralPath $stdoutPath -Tail 100 -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $stderrPath -Tail 100 -ErrorAction SilentlyContinue
    throw "Gaussian completion smoke failed. See $runDirectory"
}

Write-Host "[gdspatial-gaussian-completion] PASS (1,000 completion-backed B/C reuse cycles)"
Write-Host "[gdspatial-gaussian-completion] Summary: $summaryPath"
