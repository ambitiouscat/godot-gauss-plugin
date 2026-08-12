[CmdletBinding()]
param(
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$AssetDirectory = "",
    [string]$OutputDirectory = "",
    [switch]$Baseline,
    [ValidateSet("manual", "manual_v2", "manual_v3")]
    [string]$ProfileMode = "manual",
    [ValidateSet("near", "close")]
    [string]$CameraProfile = "near",
    [ValidateRange(320, 16384)]
    [int]$RuntimeWidth = 1920,
    [ValidateRange(240, 16384)]
    [int]$RuntimeHeight = 1080
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $leaf = if ($Baseline) {
        "near-motion-baseline"
    }
    else {
        "near-motion-acceptance"
    }
    $OutputDirectory = Join-Path `
        $repositoryRoot `
        "tests\.artifacts\legacy-ldg\$leaf"
}

$previousEnforce = $env:GDSPATIAL_NEAR_MOTION_ENFORCE
$previousCameraProfile =
    $env:GDSPATIAL_NEAR_MOTION_CAMERA_PROFILE
try {
    $env:GDSPATIAL_NEAR_MOTION_ENFORCE = if ($Baseline) {
        "0"
    }
    else {
        "1"
    }
    $env:GDSPATIAL_NEAR_MOTION_CAMERA_PROFILE = $CameraProfile
    $arguments = @{
        ScenePath = "res://near_motion.tscn"
        OutputDirectory = $OutputDirectory
        GaussianStreamingProfileMode = $ProfileMode
        RuntimeWidth = $RuntimeWidth
        RuntimeHeight = $RuntimeHeight
    }
    if (-not [string]::IsNullOrWhiteSpace($GodotExecutable)) {
        $arguments.GodotExecutable = $GodotExecutable
    }
    if (-not [string]::IsNullOrWhiteSpace($BuildDirectory)) {
        $arguments.BuildDirectory = $BuildDirectory
    }
    if (-not [string]::IsNullOrWhiteSpace($AssetDirectory)) {
        $arguments.AssetDirectory = $AssetDirectory
    }
    & (Join-Path $PSScriptRoot "run_windows_runtime_smoke.ps1") @arguments
}
finally {
    $env:GDSPATIAL_NEAR_MOTION_ENFORCE = $previousEnforce
    $env:GDSPATIAL_NEAR_MOTION_CAMERA_PROFILE =
        $previousCameraProfile
}

$resolvedOutput = (Resolve-Path $OutputDirectory).Path
$reportPath = Join-Path $resolvedOutput "runtime-report.json"
$report = Get-Content `
    -LiteralPath $reportPath `
    -Raw `
    -Encoding UTF8 | ConvertFrom-Json
$motion = $report.motion
$thresholds = $motion.thresholds
$selectedCount = @($motion.final_selected_g).Count
$settledSelectionCount = @($report.near_ready.selected_g).Count
$selectionUniverseCount = [int]$motion.selection_universe_count
$selectionCheck = if ($ProfileMode -eq "manual_v3") {
    $selectedCount -gt 0 -and
    $selectionUniverseCount -gt 0 -and
    $selectedCount -le $selectionUniverseCount
}
elseif ($ProfileMode -eq "manual_v2") {
    $selectedCount -gt 0 -and
    $selectionUniverseCount -gt 0 -and
    $selectedCount -lt $selectionUniverseCount
}
else {
    $selectedCount -gt 0 -and
    $selectedCount -eq $settledSelectionCount
}
$checks = [ordered]@{
    runtime_passed = $report.passed -eq $true
    exact_near_selection = $selectionCheck
    no_streaming_failure = @($report.failures).Count -eq 0
    average_fps = (
        $Baseline -or
        [double]$motion.average_fps -ge
            [double]$thresholds.average_fps_minimum
    )
    wall_p95 = (
        $Baseline -or
        [double]$motion.wall_frame.p95_msec -le
            [double]$thresholds.wall_p95_msec_maximum
    )
    wall_p99 = (
        $Baseline -or
        [double]$motion.wall_frame.p99_msec -le
            [double]$thresholds.wall_p99_msec_maximum
    )
    wall_maximum = (
        $Baseline -or
        [double]$motion.wall_frame.max_msec -le
            [double]$thresholds.wall_max_msec_maximum
    )
    speculative_target = (
        $Baseline -or
        $motion.speculative_render_target_enabled -eq $true
    )
    publication_pipeline_targets = (
        $Baseline -or
        [int]$motion.render_target_count -ge 3
    )
    publication_cadence = (
        $Baseline -or
        [int]$motion.speculative_publication_count -ge
            [int]$thresholds.publication_count_minimum
    )
    presented_camera_generation_lag = (
        $Baseline -or
        [int]$motion.maximum_presented_camera_generation_lag -le
            [int]$thresholds.presented_camera_generation_lag_maximum
    )
    publication_serial_lag = (
        $Baseline -or
        [int]$motion.maximum_publication_serial_lag -le
            [int]$thresholds.publication_serial_lag_maximum
    )
    pending_readback_bound = (
        $Baseline -or
        [int]$motion.maximum_pending_readback_count -le
            [int]$thresholds.pending_readback_count_maximum
    )
    no_speculative_rejection = (
        $Baseline -or
        [int]$motion.speculative_rejection_count -eq 0
    )
    unload_drained = (
        $report.unload.accepted -eq $true -and
        [int]$report.unload.state -eq 0 -and
        [int]$report.unload.page_count -eq 0 -and
        [int]$report.unload.native_page_count -eq 0
    )
}
$failed = @(
    $checks.GetEnumerator() |
        Where-Object { -not $_.Value } |
        ForEach-Object { $_.Key }
)
$summary = [ordered]@{
    schema = "gdspatial-legacy-ldg-near-motion-summary-v1"
    baseline = [bool]$Baseline
    profile_mode = $ProfileMode
    camera_profile = $CameraProfile
    runtime_resolution = "$($RuntimeWidth)x$($RuntimeHeight)"
    source_revision = (& git -C $repositoryRoot rev-parse HEAD).Trim()
    report_sha256 = (
        Get-FileHash -LiteralPath $reportPath -Algorithm SHA256
    ).Hash.ToLowerInvariant()
    motion = $motion
    checks = $checks
    failed_checks = $failed
    passed = $failed.Count -eq 0
}
$summaryPath = Join-Path $resolvedOutput "near-motion-summary.json"
[IO.File]::WriteAllText(
    $summaryPath,
    ($summary | ConvertTo-Json -Depth 64) + "`n",
    [Text.UTF8Encoding]::new($false))
if (-not $summary.passed) {
    throw (
        "Near-motion gate failed: {0}. See {1}" -f
            ($failed -join ", "),
            $resolvedOutput
    )
}
$message = (
    (
        "[gdspatial-near-motion] {0}; profile={1}; fps={2:N2}; p95={3:N2}ms; " +
        "p99={4:N2}ms; max={5:N2}ms; publications={6}; summary={7}"
    ) -f
        $(if ($Baseline) { "BASELINE" } else { "PASS" }),
        $CameraProfile,
        [double]$motion.average_fps,
        [double]$motion.wall_frame.p95_msec,
        [double]$motion.wall_frame.p99_msec,
        [double]$motion.wall_frame.max_msec,
        [int]$motion.speculative_publication_count,
        $summaryPath
)
Write-Host $message
