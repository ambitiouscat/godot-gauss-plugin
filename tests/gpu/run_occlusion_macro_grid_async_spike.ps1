param(
    [string]$GodotExecutable = "",
    [string]$OutputDirectory = ""
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $repoRoot "tests\.artifacts\occlusion-macro-grid-async-spike"
}
New-Item -ItemType Directory -Force -Path $OutputDirectory | Out-Null

if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $GodotExecutable = $env:GDGS_GODOT
}
if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    throw "Godot executable is required. Pass -GodotExecutable or set GDGS_GODOT."
}
if (-not (Test-Path -LiteralPath $GodotExecutable -PathType Leaf)) {
    throw "Godot executable not found: $GodotExecutable"
}

$shaderPath = Join-Path $repoRoot "tests\gpu\shaders\gaussian_occlusion_macro_grid_spike.glsl"
$probePath = Join-Path $repoRoot "tests\gpu\occlusion_macro_grid_async_spike.gd"
$shaderText = Get-Content -LiteralPath $shaderPath -Raw
$probeText = Get-Content -LiteralPath $probePath -Raw
if ($shaderText -notmatch "RESULT_COMPLETE" -or $shaderText -notmatch "memoryBarrierBuffer\(\)") {
    throw "Occlusion spike shader lost its body-before-completion publication marker."
}
if ($probeText -notmatch "buffer_get_data_async\s*\(") {
    throw "Occlusion spike lost its bounded asynchronous readback."
}
if ($probeText -match "\.sync\s*\(" -or $probeText -match "\.buffer_get_data\s*\(") {
    throw "Occlusion spike contains a blocking GPU synchronization or readback."
}
$callbackBody = [regex]::Match(
    $probeText,
    "(?s)func _on_async_readback\(.*?(?=func _gpu_cleanup\()"
).Value
if ([string]::IsNullOrWhiteSpace($callbackBody) -or $callbackBody -match "_published") {
    throw "Asynchronous callback must stage bytes only and cannot mutate publication state."
}

$reportPath = Join-Path $OutputDirectory "report.json"
$stdoutPath = Join-Path $OutputDirectory "stdout.log"
$stderrPath = Join-Path $OutputDirectory "stderr.log"
if (Test-Path -LiteralPath $reportPath -PathType Leaf) {
    Remove-Item -LiteralPath $reportPath -Force
}
$arguments = @(
    "--path", $repoRoot,
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "--audio-driver", "Dummy",
    "--gpu-validation",
    "--resolution", "64x64",
    "--script", "res://tests/gpu/occlusion_macro_grid_async_spike.gd",
    "--",
    "--output=$reportPath"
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
    $_ -match "(?i)validation.*(error|out.of.bounds|uninitialized|use.after.free)" -or
    $_ -match "OpArrayLength is not supported yet"
})
$scriptErrors = @($combinedLog -split "`r?`n" | Where-Object {
    $_ -match "^SCRIPT ERROR:" -or $_ -match "^ERROR:"
})
if ($processExit -ne 0) {
    throw "Occlusion macro-grid async spike exited with $processExit. See $stdoutPath and $stderrPath"
}
if (-not (Test-Path -LiteralPath $reportPath -PathType Leaf)) {
    throw "Occlusion macro-grid async spike did not write $reportPath"
}
$report = Get-Content -LiteralPath $reportPath -Raw | ConvertFrom-Json
if (-not $report.ok) {
    throw "Occlusion macro-grid async spike report failed: $($report.failures -join '; ')"
}
if ($report.blocking_syncs -ne 0 -or $report.blocking_buffer_readbacks -ne 0) {
    throw "Occlusion macro-grid async spike reported a blocking GPU operation."
}
$complete = @($report.batches | Where-Object { $_.id -eq "complete" })[0]
$incomplete = @($report.batches | Where-Object { $_.id -eq "incomplete_record" })[0]
$stale = @($report.batches | Where-Object { $_.id -eq "stale_generation" })[0]
$capacity = @($report.batches | Where-Object { $_.id -eq "capacity_denied" })[0]
if (-not $complete.accepted -or -not $complete.published) {
    throw "Complete occlusion batch was not atomically published."
}
foreach ($rejected in @($incomplete, $stale, $capacity)) {
    if ($rejected.accepted -or $rejected.published) {
        throw "Rejected occlusion batch '$($rejected.id)' leaked a partial publication."
    }
    if ($rejected.publication_serial_after -ne $rejected.publication_serial_before) {
        throw "Rejected occlusion batch '$($rejected.id)' changed publication state."
    }
}
if ($validationErrors.Count -ne 0 -or $scriptErrors.Count -ne 0) {
    $validationErrors | Select-Object -First 20 | ForEach-Object { Write-Warning $_ }
    $scriptErrors | Select-Object -First 20 | ForEach-Object { Write-Warning $_ }
    throw "Occlusion macro-grid async spike emitted validation/script errors."
}
Write-Host "[gdgs-occlusion-macro-grid-async-spike] PASS: $reportPath"
