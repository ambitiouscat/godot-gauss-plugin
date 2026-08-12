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
$workspaceRoot = Split-Path -Parent $repositoryRoot
if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $GodotExecutable = Join-Path `
        $workspaceRoot `
        "godot_work\bin\godot.windows.editor.x86_64.mono.console.exe"
}
if ([string]::IsNullOrWhiteSpace($BuildDirectory)) {
    $BuildDirectory = Join-Path `
        $repositoryRoot `
        "tests\.artifacts\legacy-ldg\windows-gaussian-build"
}
if ([string]::IsNullOrWhiteSpace($AssetDirectory)) {
    $AssetDirectory = [Environment]::GetEnvironmentVariable("GDGS_LDG_ASSET_DIRECTORY")
}
if ([string]::IsNullOrWhiteSpace($AssetDirectory)) {
    throw "Pass -AssetDirectory or set GDGS_LDG_ASSET_DIRECTORY."
}
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path `
        $repositoryRoot `
        "tests\.artifacts\legacy-ldg\depth-failure-matrix"
}
New-Item -ItemType Directory -Path $OutputDirectory -Force |
    Out-Null
$OutputDirectory = (Resolve-Path $OutputDirectory).Path

$runtimeRunner = Join-Path `
    $PSScriptRoot `
    "run_windows_runtime_smoke.ps1"
$modes = @(
    "decode",
    "malformed",
    "budget",
    "upload",
    "cancellation"
)
$depths = 1..4
$cases = [Collections.Generic.List[object]]::new()
$failureCount = 0
$startedAt = [DateTimeOffset]::UtcNow

foreach ($mode in $modes) {
    foreach ($depth in $depths) {
        $caseName = "$mode-depth-$depth"
        $caseDirectory = Join-Path $OutputDirectory $caseName
        $stopwatch = [Diagnostics.Stopwatch]::StartNew()
        $casePassed = $false
        $diagnostic = ""
        Write-Host "[gdspatial-legacy-ldg-depth] Running $caseName"
        try {
            & $runtimeRunner `
                -GodotExecutable $GodotExecutable `
                -BuildDirectory $BuildDirectory `
                -AssetDirectory $AssetDirectory `
                -OutputDirectory $caseDirectory `
                -ScenePath "res://depth_failure.tscn" `
                -DepthFailureMode $mode `
                -TreeDepth $depth
            $casePassed = $true
        }
        catch {
            $diagnostic = $_.Exception.Message
            ++$failureCount
            Write-Warning (
                "[gdspatial-legacy-ldg-depth] FAIL ${caseName}: " +
                $diagnostic
            )
        }
        finally {
            $stopwatch.Stop()
        }

        $reportPath = Join-Path `
            $caseDirectory `
            "runtime-report.json"
        $report = if (
            Test-Path -LiteralPath $reportPath -PathType Leaf
        ) {
            Get-Content `
                -LiteralPath $reportPath `
                -Raw `
                -Encoding UTF8 | ConvertFrom-Json
        }
        else {
            $null
        }
        $reportHash = if ($null -ne $report) {
            (
                Get-FileHash `
                    -LiteralPath $reportPath `
                    -Algorithm SHA256
            ).Hash.ToLowerInvariant()
        }
        else {
            ""
        }
        $cases.Add([ordered]@{
            case = $caseName
            mode = $mode
            tree_depth = $depth
            result = if ($casePassed) { "PASS" } else { "FAIL" }
            duration_ms = $stopwatch.ElapsedMilliseconds
            report = if ($null -ne $report) {
                "$caseName/runtime-report.json"
            }
            else {
                ""
            }
            report_sha256 = $reportHash
            report_passed = (
                $null -ne $report -and
                $report.passed -eq $true
            )
            first_content_failure_active = if ($null -ne $report) {
                [bool]$report.failure.stats.first_content_failure_active
            }
            else {
                $false
            }
            parent_was_continuous = if ($null -ne $report) {
                [bool]$report.failure.parent_was_continuous
            }
            else {
                $false
            }
            unload_bound_content_tickets = if ($null -ne $report) {
                [int64]$report.unload.stats.bound_content_tickets
            }
            else {
                -1
            }
            unload_page_count = if ($null -ne $report) {
                if ($report.unload.renderer_manager_present -eq $false) {
                    0
                }
                else {
                    [int64]$report.unload.residency.page_count
                }
            }
            else {
                -1
            }
            diagnostic = $diagnostic
        })
    }
}

$finishedAt = [DateTimeOffset]::UtcNow
$summary = [ordered]@{
    schema = "gdspatial-legacy-ldg-depth-failure-matrix-v1"
    change = "stream-legacy-ldg-gaussian-tileset"
    task = "5.2"
    result = if ($failureCount -eq 0) {
        "PASS"
    }
    else {
        "FAIL"
    }
    started_at_utc = $startedAt.ToString("o")
    finished_at_utc = $finishedAt.ToString("o")
    case_count = $cases.Count
    passed_count = $cases.Count - $failureCount
    failed_count = $failureCount
    modes = $modes
    tree_depths = $depths
    cases = $cases
}
$summaryPath = Join-Path $OutputDirectory "matrix-summary.json"
[IO.File]::WriteAllText(
    $summaryPath,
    ($summary | ConvertTo-Json -Depth 12),
    [Text.UTF8Encoding]::new($false))
Write-Host (
    "[gdspatial-legacy-ldg-depth] Summary: " +
    $summaryPath
)
if ($failureCount -ne 0) {
    throw (
        "Legacy LDG depth failure matrix failed " +
        "$failureCount/$($cases.Count) case(s)."
    )
}
Write-Host (
    "[gdspatial-legacy-ldg-depth] PASS " +
    "$($cases.Count)/$($cases.Count)"
)
