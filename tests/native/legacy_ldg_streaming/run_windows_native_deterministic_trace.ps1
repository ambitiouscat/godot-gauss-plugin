[CmdletBinding()]
param(
    [string]$BuildDirectory = "",
    [string]$OutputDirectory = ""
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (
    Resolve-Path (Join-Path $PSScriptRoot "..\..\..")
).Path
if ([string]::IsNullOrWhiteSpace($BuildDirectory)) {
    $BuildDirectory = Join-Path `
        $repositoryRoot `
        "tests\.artifacts\legacy-ldg\windows-gaussian-build"
}
$BuildDirectory = (Resolve-Path $BuildDirectory).Path

if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path `
        $repositoryRoot `
        "tests\.artifacts\legacy-ldg\native-deterministic-trace"
}
New-Item -ItemType Directory -Path $OutputDirectory -Force |
    Out-Null

$executableCandidates = @(
    (Join-Path `
        $BuildDirectory `
        "gdspatial_legacy_ldg_trace_probe_test.exe"),
    (Join-Path `
        $BuildDirectory `
        "Release\gdspatial_legacy_ldg_trace_probe_test.exe")
)
$executable = $executableCandidates |
    Where-Object { Test-Path -LiteralPath $_ } |
    Select-Object -First 1
if ([string]::IsNullOrWhiteSpace($executable)) {
    throw (
        "Deterministic trace executable is missing under {0}" -f
            $BuildDirectory
    )
}

$partitions = @(
    "legacy-ldg-v1-cold-001",
    "legacy-ldg-v1-cold-002",
    "legacy-ldg-v1-cold-003"
)
$reports = @()
$processIds = @()

for ($index = 0; $index -lt $partitions.Count; ++$index) {
    $partition = $partitions[$index]
    $runDirectory = Join-Path `
        $OutputDirectory `
        ("run-{0:d3}" -f ($index + 1))
    New-Item -ItemType Directory -Path $runDirectory -Force |
        Out-Null
    $stdoutPath = Join-Path $runDirectory "stdout.log"
    $stderrPath = Join-Path $runDirectory "stderr.log"

    Write-Host (
        "[gdspatial-legacy-ldg-native-trace] Running {0}" -f
            $partition
    )
    $process = Start-Process `
        -FilePath $executable `
        -ArgumentList ("--cold-partition={0}" -f $partition) `
        -RedirectStandardOutput $stdoutPath `
        -RedirectStandardError $stderrPath `
        -WindowStyle Hidden `
        -Wait `
        -PassThru
    $processIds += [int64]$process.Id
    if ($process.ExitCode -ne 0) {
        $stderr = Get-Content `
            -LiteralPath $stderrPath `
            -Raw `
            -ErrorAction SilentlyContinue
        throw (
            "Cold trace {0} failed with exit code {1}: {2}" -f
                $partition,
                $process.ExitCode,
                $stderr
        )
    }

    $jsonLine = Get-Content -LiteralPath $stdoutPath |
        Where-Object { -not [string]::IsNullOrWhiteSpace($_) } |
        Select-Object -Last 1
    if ([string]::IsNullOrWhiteSpace($jsonLine)) {
        throw "Cold trace $partition emitted no machine report."
    }
    $report = $jsonLine | ConvertFrom-Json
    if ($report.schema -ne
            "gdspatial-legacy-ldg-deterministic-trace-v1" -or
        $report.cold_partition -ne $partition -or
        $report.keyframes -ne 5 -or
        (@($report.selected_counts) -join ",") -ne
            "5,8,22,8,5" -or
        (@($report.prefetch_counts) -join ",") -ne
            "0,0,0,0,0" -or
        $report.content_io -ne 35 -or
        $report.body_materializations -ne 35 -or
        $report.converter_invocations -ne 35 -or
        $report.prepare_invocations -ne 35 -or
        $report.prepared_points -ne 8315632 -or
        $report.maximum_pending -gt 8 -or
        $report.repeated_io -ne 0 -or
        $report.real_network_enabled -or
        @($report.generations).Count -ne 5) {
        throw "Cold trace $partition violates the frozen contract."
    }
    $expectedNewIo = @(5, 8, 22, 0, 0)
    $expectedRequestedPeaks = @(5, 8, 8, 0, 0)
    $expectedRetiringCounts = @(0, 5, 8, 22, 8)
    for ($generationIndex = 0;
        $generationIndex -lt 5;
        ++$generationIndex) {
        $generation = $report.generations[$generationIndex]
        $selected = @($generation.selected_g)
        if (@($generation.prefetch_g).Count -ne 0 -or
            (@($generation.eligible_g) -join "`n") -ne
                ($selected -join "`n") -or
            @($generation.requested_g).Count -ne 0 -or
            (@($generation.decoded_g) -join "`n") -ne
                ($selected -join "`n") -or
            (@($generation.ready_g) -join "`n") -ne
                ($selected -join "`n") -or
            (@($generation.resident_g) -join "`n") -ne
                ($selected -join "`n") -or
            @($generation.retiring_g).Count -ne
                $expectedRetiringCounts[$generationIndex] -or
            $generation.new_content_io -ne
                $expectedNewIo[$generationIndex] -or
            $generation.requested_peak -ne
                $expectedRequestedPeaks[$generationIndex] -or
            @($generation.completed_content).Count -ne
                $expectedNewIo[$generationIndex] -or
            $generation.cumulative_content_io -ne
                $generation.cumulative_converter_invocations -or
            $generation.cumulative_content_io -ne
                $generation.cumulative_prepare_invocations) {
            throw (
                "Cold trace {0} generation {1} violates set accounting." -f
                    $partition,
                    ($generationIndex + 1)
            )
        }
    }
    $reports += $report
}

function ConvertTo-CanonicalReport {
    param([Parameter(Mandatory = $true)]$Report)

    return [ordered]@{
        schema = $Report.schema
        keyframes = $Report.keyframes
        selected_counts = @($Report.selected_counts)
        prefetch_counts = @($Report.prefetch_counts)
        content_io = $Report.content_io
        body_materializations = $Report.body_materializations
        converter_invocations = $Report.converter_invocations
        prepare_invocations = $Report.prepare_invocations
        prepared_points = $Report.prepared_points
        maximum_pending = $Report.maximum_pending
        repeated_io = $Report.repeated_io
        real_network_enabled = $Report.real_network_enabled
        generations = @($Report.generations)
    }
}

$canonicalJson = @(
    $reports |
        ForEach-Object {
            ConvertTo-CanonicalReport -Report $_ |
                ConvertTo-Json -Depth 20 -Compress
        }
)
if ($canonicalJson[0] -ne $canonicalJson[1] -or
    $canonicalJson[0] -ne $canonicalJson[2]) {
    throw "Three cold Legacy LDG native traces are not identical."
}
if (@($processIds | Sort-Object -Unique).Count -ne 3) {
    throw "Three cold traces did not run in distinct processes."
}

$summary = [ordered]@{
    schema =
        "gdspatial-legacy-ldg-native-deterministic-trace-summary-v1"
    passed = $true
    cold_runs = 3
    partitions = $partitions
    process_ids = $processIds
    distinct_processes = $true
    identical_canonical_traces = $true
    canonical_trace = ConvertTo-CanonicalReport -Report $reports[0]
}
$summaryPath = Join-Path $OutputDirectory "trace-summary.json"
[IO.File]::WriteAllText(
    $summaryPath,
    ($summary | ConvertTo-Json -Depth 30) + "`n",
    [Text.UTF8Encoding]::new($false)
)
Write-Host (
    "[gdspatial-legacy-ldg-native-trace] PASS 3/3; summary: {0}" -f
        $summaryPath
)
