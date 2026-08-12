[CmdletBinding()]
param(
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$AssetDirectory = "",
    [string]$OutputDirectory = ""
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (
    Resolve-Path (Join-Path $PSScriptRoot "..\..\..")
).Path
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path `
        $repositoryRoot `
        "tests\.artifacts\legacy-ldg\budget-cap-matrix"
}
New-Item -ItemType Directory -Path $OutputDirectory -Force |
    Out-Null
$OutputDirectory = (Resolve-Path $OutputDirectory).Path

$runtimeScript = Join-Path `
    $PSScriptRoot `
    "run_windows_runtime_smoke.ps1"
$scenarios = @(
    "request_concurrency",
    "decoded_cpu",
    "physical_gpu",
    "staging",
    "core_transition",
    "upload_frame",
    "overlap",
    "workspace",
    "renderer_transition",
    "renderer_resident"
)
$rows = @()
$startedAt = [DateTimeOffset]::UtcNow

foreach ($scenario in $scenarios) {
    $scenarioDirectory = Join-Path $OutputDirectory $scenario
    Write-Host (
        "[gdspatial-legacy-ldg-budget] Running {0}" -f
            $scenario
    )
    $arguments = @{
        ScenePath = "res://budget_cap.tscn"
        BudgetCapScenario = $scenario
        OutputDirectory = $scenarioDirectory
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
    if ($scenario -eq "request_concurrency") {
        $arguments.TestResAccessorDelayMs = 250
    }
    & $runtimeScript @arguments
    $reportPath = Join-Path `
        $scenarioDirectory `
        "runtime-report.json"
    $report = Get-Content `
        -LiteralPath $reportPath `
        -Raw `
        -Encoding UTF8 | ConvertFrom-Json
    if ($report.passed -ne $true -or
        $report.scenario -ne $scenario) {
        throw "Independent budget report failed: $scenario"
    }
    $reportFile = Get-Item -LiteralPath $reportPath
    $rows += [ordered]@{
        scenario = $scenario
        status = "PASS"
        runtime_process_id = [int64]$report.runtime_process_id
        runtime_run_id = [string]$report.runtime_run_id
        root_content_io_started = [int64](
            $report.root_baseline.content_io_started_count
        )
        far_content_io_started = [int64](
            $report.far.stats.content_io_started_count
        )
        far_converter_invocations = [int64](
            $report.far.stats.converter_invocation_count
        )
        forced_content_io_started = [int64](
            $report.forced_cap.stats.content_io_started_count
        )
        forced_converter_invocations = [int64](
            $report.forced_cap.stats.converter_invocation_count
        )
        observed = $report.observed
        report_path = (
            Resolve-Path -Relative $reportPath
        ).Replace("\", "/")
        report_bytes = [int64]$reportFile.Length
        report_sha256 = (
            Get-FileHash `
                -LiteralPath $reportPath `
                -Algorithm SHA256
        ).Hash.ToLowerInvariant()
        stdout_sha256 = (
            Get-FileHash `
                -LiteralPath (
                    Join-Path $scenarioDirectory "godot.stdout.log"
                ) `
                -Algorithm SHA256
        ).Hash.ToLowerInvariant()
        stderr_bytes = [int64](
            Get-Item -LiteralPath (
                Join-Path $scenarioDirectory "godot.stderr.log"
            )
        ).Length
        stderr_sha256 = (
            Get-FileHash `
                -LiteralPath (
                    Join-Path $scenarioDirectory "godot.stderr.log"
                ) `
                -Algorithm SHA256
        ).Hash.ToLowerInvariant()
    }
}

$summaryPath = Join-Path $OutputDirectory "matrix-summary.json"
$summary = [ordered]@{
    schema = "gdspatial-legacy-ldg-independent-budget-matrix-v1"
    status = "PASS"
    started_at_utc = $startedAt.ToString("o")
    completed_at_utc = [DateTimeOffset]::UtcNow.ToString("o")
    scenario_count = $rows.Count
    passed_count = @(
        $rows | Where-Object { $_.status -eq "PASS" }
    ).Count
    scenarios = $rows
}
[IO.File]::WriteAllText(
    $summaryPath,
    ($summary | ConvertTo-Json -Depth 32),
    [Text.UTF8Encoding]::new($false))
Write-Host (
    "[gdspatial-legacy-ldg-budget] PASS {0}/{1}; summary: {2}" -f
        $summary.passed_count,
        $summary.scenario_count,
        $summaryPath
)
