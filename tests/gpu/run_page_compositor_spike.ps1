param(
    [string]$GodotExecutable = "",
    [string]$OutputDirectory = "",
    [int]$BenchmarkPixels = 16384,
    [int]$BenchmarkPages = 8,
    [int]$BenchmarkIterations = 32
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $repoRoot "tests\.artifacts\page-compositor-spike"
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
if ($BenchmarkPixels -le 0 -or $BenchmarkPages -le 0 -or $BenchmarkPages -gt 32 -or $BenchmarkIterations -le 0) {
    throw "BenchmarkPixels/BenchmarkIterations must be positive and BenchmarkPages must be in [1, 32]."
}

$shaderPath = Join-Path $repoRoot "tests\gpu\shaders\gaussian_page_compositor_spike.glsl"
$probePath = Join-Path $repoRoot "tests\gpu\page_compositor_spike.gd"
$shaderText = Get-Content -LiteralPath $shaderPath -Raw
$probeText = Get-Content -LiteralPath $probePath -Raw
if ($shaderText -notmatch "record_capacity_per_pixel" -or $shaderText -notmatch "atomicOr\(stats.denied") {
    throw "Compositor spike shader lost its explicit fail-closed capacity gate."
}
if ($shaderText -match "buffer_get_data|sync\s*\(") {
    throw "GPU shader unexpectedly contains a host readback primitive."
}
if ($probeText -notmatch "terminal spike evidence only") {
    throw "Probe no longer labels its terminal-only blocking readback scope."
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
    "--script", "res://tests/gpu/page_compositor_spike.gd",
    "--",
    "--output=$reportPath",
    "--benchmark_pixels=$BenchmarkPixels",
    "--benchmark_pages=$BenchmarkPages",
    "--benchmark_iterations=$BenchmarkIterations"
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
    throw "Page compositor spike exited with $processExit. See $stdoutPath and $stderrPath"
}
if (-not (Test-Path -LiteralPath $reportPath -PathType Leaf)) {
    throw "Page compositor spike did not write $reportPath"
}
$report = Get-Content -LiteralPath $reportPath -Raw | ConvertFrom-Json
if (-not $report.ok) {
    throw "Page compositor spike report failed: $($report.failures -join '; ')"
}
if ($validationErrors.Count -ne 0 -or $scriptErrors.Count -ne 0) {
    $validationErrors | Select-Object -First 20 | ForEach-Object { Write-Warning $_ }
    $scriptErrors | Select-Object -First 20 | ForEach-Object { Write-Warning $_ }
    throw "Page compositor spike emitted validation/script errors."
}
Write-Host "[gdgs-page-compositor-spike] PASS: $reportPath"
