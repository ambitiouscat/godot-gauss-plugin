[CmdletBinding()]
param(
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$AssetDirectory = "",
    [string]$OutputDirectory = "",
    [ValidateRange(30, 7200)]
    [int]$DurationSeconds = 1800,
    [switch]$Formal
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path `
        $repositoryRoot `
        "tests\.artifacts\legacy-ldg\stress-task-5-5-v1"
}
if ($Formal -and $DurationSeconds -lt 1800) {
    throw "Formal Task 5.5 evidence requires at least 1800 seconds."
}

$runnerArguments = @{
    ScenePath = "res://stress.tscn"
    OutputDirectory = $OutputDirectory
    StressDurationSeconds = $DurationSeconds
    GaussianStreamingProfileMode = "manual"
}
if (-not [string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $runnerArguments.GodotExecutable = $GodotExecutable
}
if (-not [string]::IsNullOrWhiteSpace($BuildDirectory)) {
    $runnerArguments.BuildDirectory = $BuildDirectory
}
if (-not [string]::IsNullOrWhiteSpace($AssetDirectory)) {
    $runnerArguments.AssetDirectory = $AssetDirectory
}

& (Join-Path $PSScriptRoot "run_windows_runtime_smoke.ps1") `
    @runnerArguments

$OutputDirectory = (Resolve-Path $OutputDirectory).Path
$reportPath = Join-Path $OutputDirectory "runtime-report.json"
$report = Get-Content `
    -LiteralPath $reportPath `
    -Raw `
    -Encoding UTF8 | ConvertFrom-Json
$stress = $report.stress
$unload = $report.unload
$requiredDuration = if ($Formal) { 1800.0 } else {
    [double]$DurationSeconds
}
$checks = [ordered]@{
    report_passed = $report.passed -eq $true
    duration_met = [double]$stress.actual_duration_seconds -ge `
        $requiredDuration
    full_round_trip = (
        [int]$stress.completed_cycles -ge 1 -and
        [int]$stress.completed_forward_paths -eq
            [int]$stress.completed_cycles -and
        [int]$stress.completed_reverse_paths -eq
            [int]$stress.completed_cycles
    )
    attribution_bounded = (
        [int]$stress.attribution_violation_count -eq 0 -and
        [int]$stress.bound_violation_count -eq 0
    )
    no_stuck_states = [int]$stress.stuck_state_count -eq 0
    no_live_growth = [int]$stress.endpoint_mismatch_count -eq 0
    bounded_retirement_batching = (
        [int]$stress.retirement_capacity_deferral_total -gt 0 -and
        [int]$stress.retirement_capacity_transition_count -gt 0 -and
        [int]$stress.retirement_capacity_max_per_transition -gt 0 -and
        [int]$stress.transition_retirement_error_count -eq 0
    )
    one_io_decode_path = (
        [int]$stress.final_content_io_started_count -eq 35 -and
        [int]$stress.final_successful_content_io_count -eq 35 -and
        [int]$stress.final_content_io_started_count -eq
            [int]$stress.warmup_final_content_io_count -and
        [int]$stress.final_converter_invocation_count -gt 0 -and
        [int]$stress.final_converter_invocation_count -le 35 -and
        [int]$stress.final_converter_invocation_count -eq
            [int]$stress.warmup_final_converter_invocation_count -and
        [int]$stress.final_converter_success_count -eq
            [int]$stress.final_converter_invocation_count -and
        [int]$stress.duplicate_content_request_count -eq 0
    )
    unload_drained = (
        $unload.accepted -eq $true -and
        [int]$unload.state -eq 0 -and
        [int]$unload.resident_tiles -eq 0 -and
        [int]$unload.loading_tiles -eq 0 -and
        [int]$unload.live_renderer_resources -eq 0 -and
        [int]$unload.page_count -eq 0 -and
        [int]$unload.native_page_count -eq 0 -and
        [int]$unload.native_pending_completion_proofs -eq 0
    )
}
$failedChecks = @(
    $checks.GetEnumerator() |
        Where-Object { -not $_.Value } |
        ForEach-Object { $_.Key }
)
$commit = (& git -C $repositoryRoot rev-parse HEAD).Trim()
$resolvedGodotExecutable = if (
    [string]::IsNullOrWhiteSpace($GodotExecutable)
) {
    "runner-default"
}
else {
    (Resolve-Path $GodotExecutable).Path
}
$summary = [ordered]@{
    schema = "gdspatial-legacy-ldg-stress-matrix-v1"
    task = "stream-legacy-ldg-gaussian-tileset/5.5"
    formal = [bool]$Formal
    source_revision = $commit
    requested_duration_seconds = $DurationSeconds
    actual_duration_seconds = [double]$stress.actual_duration_seconds
    completed_cycles = [int]$stress.completed_cycles
    retirement_capacity_deferral_total = [int](
        $stress.retirement_capacity_deferral_total)
    retirement_capacity_transition_count = [int](
        $stress.retirement_capacity_transition_count)
    retirement_capacity_max_per_transition = [int](
        $stress.retirement_capacity_max_per_transition)
    runtime_process_id = [int64]$report.runtime_process_id
    runtime_run_id = [string]$report.runtime_run_id
    rendering_driver = [string]$report.rendering_driver
    rendering_method = [string]$report.rendering_method
    godot_executable = $resolvedGodotExecutable
    runtime_report = "runtime-report.json"
    runtime_report_sha256 = (
        Get-FileHash -LiteralPath $reportPath -Algorithm SHA256
    ).Hash.ToLowerInvariant()
    checks = $checks
    failed_checks = $failedChecks
    passed = $failedChecks.Count -eq 0
}
$summaryPath = Join-Path $OutputDirectory "stress-summary.json"
[IO.File]::WriteAllText(
    $summaryPath,
    ($summary | ConvertTo-Json -Depth 32) + "`n",
    [Text.UTF8Encoding]::new($false))
if (-not $summary.passed) {
    throw (
        "Legacy LDG stress matrix failed: {0}. See {1}" -f
            ($failedChecks -join ", "),
            $OutputDirectory
    )
}

Write-Host (
    "[gdspatial-legacy-ldg-stress] PASS; cycles={0}; seconds={1:N3}; summary={2}" -f
        $summary.completed_cycles,
        $summary.actual_duration_seconds,
        $summaryPath
)
