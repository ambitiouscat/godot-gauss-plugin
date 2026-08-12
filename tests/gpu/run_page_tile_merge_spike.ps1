param(
    [string]$GodotExecutable = "",
    [string]$OutputDirectory = "",
    [int]$BenchmarkWidth = 128,
    [int]$BenchmarkHeight = 128,
    [int]$BenchmarkPages = 8,
    [int]$BenchmarkIterations = 32,
    [int]$MotionFrames = 60,
    [switch]$RunRealDensityModel,
    [switch]$RunMainDeviceAsync
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $repoRoot "tests\.artifacts\page-tile-merge-spike"
}
New-Item -ItemType Directory -Force -Path $OutputDirectory | Out-Null

if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $workspaceRoot = Split-Path $repoRoot -Parent
    $GodotExecutable = @(
        (Join-Path $workspaceRoot "godot_work\bin\godot.windows.editor.x86_64.mono.console.exe"),
        (Join-Path $workspaceRoot "godot_work\bin\godot.windows.editor.x86_64.console.exe")
    ) | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
}
if ([string]::IsNullOrWhiteSpace($GodotExecutable) -or -not (Test-Path -LiteralPath $GodotExecutable -PathType Leaf)) {
    throw "Godot executable not found: $GodotExecutable"
}
if ($BenchmarkWidth -le 0 -or $BenchmarkHeight -le 0 -or $BenchmarkPages -le 0 -or $BenchmarkPages -gt 32 -or $BenchmarkIterations -le 0 -or $MotionFrames -le 0) {
    throw "Benchmark dimensions, iterations and motion frames must be positive; BenchmarkPages must be in [1, 32]."
}

$shaderPath = Join-Path $repoRoot "tests\gpu\shaders\gaussian_page_tile_merge_spike.glsl"
$probePath = Join-Path $repoRoot "tests\gpu\page_tile_merge_spike.gd"
$shaderText = Get-Content -LiteralPath $shaderPath -Raw
$probeText = Get-Content -LiteralPath $probePath -Raw
if ($shaderText -notmatch "page_tile_ranges" -or $shaderText -notmatch "pair_capacity_per_tile" -or $shaderText -notmatch "stats\.denied") {
    throw "Compact merge shader lost its page-local range or fail-closed capacity contract."
}
if ($shaderText -match "buffer_get_data|sync\s*\(") {
    throw "Compact merge shader unexpectedly contains a host readback primitive."
}
if ($probeText -notmatch "terminal spike evidence only") {
    throw "Compact merge probe no longer labels its terminal-only readback scope."
}
$mainDeviceAsyncMatch = [regex]::Match(
    $probeText,
    "(?s)func _run_main_device_async\(.*?func _pack_real_density_model\("
)
if (-not $mainDeviceAsyncMatch.Success) {
    throw "Compact merge probe lost its main-device asynchronous pressure path."
}
$mainDeviceAsyncText = $mainDeviceAsyncMatch.Value
if (
    $mainDeviceAsyncText -match "\.submit\s*\(" -or
    $mainDeviceAsyncText -match "\.sync\s*\(" -or
    $mainDeviceAsyncText -match "\.buffer_get_data\s*\("
) {
    throw "Main-device asynchronous pressure path contains a blocking or local-device-only primitive."
}

$reportPath = Join-Path $OutputDirectory "report.json"
$stdoutPath = Join-Path $OutputDirectory "stdout.log"
$stderrPath = Join-Path $OutputDirectory "stderr.log"
$arguments = @(
    "--path", $repoRoot,
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "--gpu-validation",
    "--resolution", "64x64",
    "--script", "res://tests/gpu/page_tile_merge_spike.gd",
    "--",
    "--output=$reportPath",
    "--benchmark_width=$BenchmarkWidth",
    "--benchmark_height=$BenchmarkHeight",
    "--benchmark_pages=$BenchmarkPages",
    "--benchmark_iterations=$BenchmarkIterations",
    "--motion_frames=$MotionFrames",
    "--run_real_density_model=$([int][bool]$RunRealDensityModel)",
    "--run_main_device_async=$([int][bool]$RunMainDeviceAsync)"
)

$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $GodotExecutable @arguments 1> $stdoutPath 2> $stderrPath
$processExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
$combinedLog = @(
    (Get-Content -LiteralPath $stdoutPath -Raw -ErrorAction SilentlyContinue),
    (Get-Content -LiteralPath $stderrPath -Raw -ErrorAction SilentlyContinue)
) -join "`n"
$validationErrors = @($combinedLog -split "`r?`n" | Where-Object {
    $_ -match "VUID-" -or
    $_ -match "(?i)validation.*(error|out.of.bounds|uninitialized|use.after.free)"
})
$scriptErrors = @($combinedLog -split "`r?`n" | Where-Object {
    $_ -match "^SCRIPT ERROR:" -or $_ -match "^ERROR:"
})
if ($processExit -ne 0) {
    throw "Compact page-tile merge spike exited with $processExit. See $stdoutPath and $stderrPath"
}
if (-not (Test-Path -LiteralPath $reportPath -PathType Leaf)) {
    throw "Compact page-tile merge spike did not write $reportPath"
}
$report = Get-Content -LiteralPath $reportPath -Raw | ConvertFrom-Json
if (-not $report.ok) {
    throw "Compact page-tile merge report failed: $($report.failures -join '; ')"
}
if ($validationErrors.Count -ne 0 -or $scriptErrors.Count -ne 0) {
    $validationErrors | Select-Object -First 20 | ForEach-Object { Write-Warning $_ }
    $scriptErrors | Select-Object -First 20 | ForEach-Object { Write-Warning $_ }
    throw "Compact page-tile merge spike emitted validation/script errors."
}
Write-Host "[gdgs-page-tile-merge-spike] PASS: $reportPath"
