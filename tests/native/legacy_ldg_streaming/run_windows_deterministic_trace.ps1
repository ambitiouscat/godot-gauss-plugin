[CmdletBinding()]
param(
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$AssetDirectory = "",
    [string]$OutputDirectory = "",
    [ValidateSet("legacy", "manual")]
    [string]$GaussianStreamingProfileMode = "legacy"
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path `
        $repositoryRoot `
        "tests\.artifacts\legacy-ldg\deterministic-trace"
}
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null

$reports = @()
for ($run = 1; $run -le 3; ++$run) {
    $partition = "legacy-ldg-v1-cold-{0:d3}" -f $run
    $runDirectory = Join-Path $OutputDirectory ("run-{0:d3}" -f $run)
    Write-Host (
        "[gdspatial-legacy-ldg-trace] Running {0}" -f $partition
    )
    & (Join-Path $PSScriptRoot "run_windows_runtime_smoke.ps1") `
        -GodotExecutable $GodotExecutable `
        -BuildDirectory $BuildDirectory `
        -AssetDirectory $AssetDirectory `
        -OutputDirectory $runDirectory `
        -ScenePath "res://trace.tscn" `
        -ColdPartition $partition `
        -GaussianStreamingProfileMode $GaussianStreamingProfileMode
    $reportPath = Join-Path $runDirectory "runtime-report.json"
    $reports += Get-Content `
        -LiteralPath $reportPath `
        -Raw `
        -Encoding UTF8 | ConvertFrom-Json
}

function ConvertTo-CanonicalTrace {
    param([Parameter(Mandatory = $true)]$Report)

    $keyframes = @()
    foreach ($keyframe in $Report.keyframes) {
        $keyframes += [ordered]@{
            id = $keyframe.id
            selected_g = @($keyframe.selected_g)
            prefetch_g = @($keyframe.prefetch_g)
            eligible_g = @($keyframe.eligible_g)
            requested_g = @($keyframe.requested_g)
            decoded_g = @($keyframe.decoded_g)
            ready_g = @($keyframe.ready_g)
            resident_g = @($keyframe.resident_g)
            retiring_observed_g = @($keyframe.retiring_observed_g)
            content_io_started_count = $keyframe.content_io_started_count
            successful_content_io_count = $keyframe.successful_content_io_count
            converter_invocation_count = $keyframe.converter_invocation_count
            converter_success_count = $keyframe.converter_success_count
            maximum_loading = $keyframe.maximum_loading
            maximum_request_concurrency = $keyframe.maximum_request_concurrency
            maximum_resident = $keyframe.maximum_resident
            budgets = $keyframe.budgets
            content_events = @($keyframe.content_events)
        }
    }
    return [ordered]@{
        schema = "gdspatial-legacy-ldg-deterministic-trace-canonical-v1"
        source_uri = $Report.source_uri
        rendering_driver = $Report.rendering_driver
        rendering_method = $Report.rendering_method
        root_request_count = $Report.root_baseline.stats.root_request_count
        approved_content = @($Report.root_baseline.stats.approved_content)
        keyframes = $keyframes
        unload_state = $Report.unload.state
        unload_cpu_bytes = $Report.unload.stats.cpu_bytes
        unload_gpu_bytes = $Report.unload.stats.gpu_bytes
        unload_staging_bytes = $Report.unload.stats.staging_bytes
        unload_transition_bytes = $Report.unload.stats.transition_bytes
    }
}

$canonicals = @(
    $reports | ForEach-Object { ConvertTo-CanonicalTrace -Report $_ }
)
$expectedPartitions = @(
    1..3 | ForEach-Object {
        "legacy-ldg-v1-cold-{0:d3}" -f $_
    }
)
$actualPartitions = @(
    $reports | ForEach-Object { [string]$_.cold_partition }
)
if (($actualPartitions -join "`n") -ne
    ($expectedPartitions -join "`n")) {
    throw "Cold partition IDs differ from the frozen accessor contract."
}
$runtimeProcessIds = @(
    $reports | ForEach-Object { [int64]$_.runtime_process_id }
)
if (@($runtimeProcessIds | Sort-Object -Unique).Count -ne 3) {
    throw "Three cold traces did not execute in three distinct Godot processes."
}
$sourcePartitions = @(
    $reports |
        ForEach-Object {
            [string]$_.root_baseline.stats.source_security_partition_id
        } |
        Sort-Object -Unique
)
if ($sourcePartitions.Count -ne 1 -or
    -not $sourcePartitions[0].StartsWith("project-res-v1:res://")) {
    throw "Project-res security partition evidence is missing or unstable."
}
$rawCacheModes = @(
    $reports |
        ForEach-Object {
            [string]$_.root_baseline.stats.source_raw_cache_mode
        } |
        Sort-Object -Unique
)
if ($rawCacheModes.Count -ne 1 -or
    $rawCacheModes[0] -ne "none_project_res_process_local") {
    throw "Cold trace unexpectedly used a raw-cache-owning source accessor."
}
$canonicalJson = @(
    $canonicals |
        ForEach-Object { $_ | ConvertTo-Json -Depth 100 -Compress }
)
if ($canonicalJson[0] -ne $canonicalJson[1] -or
    $canonicalJson[0] -ne $canonicalJson[2]) {
    throw "Three cold Legacy LDG runtime traces are not identical."
}

$summary = [ordered]@{
    schema = "gdspatial-legacy-ldg-deterministic-trace-summary-v1"
    passed = $true
    cold_runs = 3
    partitions = $actualPartitions
    runtime_process_ids = $runtimeProcessIds
    cold_start_proof = [ordered]@{
        distinct_processes = $true
        source_security_partition = $sourcePartitions[0]
        source_raw_cache_mode = $rawCacheModes[0]
        cache_partition_labels_match_frozen_contract = $true
    }
    identical_canonical_traces = $true
    gaussian_streaming_profile_mode =
        $GaussianStreamingProfileMode
    keyframes = @($canonicals[0].keyframes | ForEach-Object { $_.id })
    selected_counts = @(
        $canonicals[0].keyframes |
            ForEach-Object { @($_.selected_g).Count }
    )
    prefetch_counts = @(
        $canonicals[0].keyframes |
            ForEach-Object { @($_.prefetch_g).Count }
    )
    unique_content_io = $canonicals[0].keyframes[-1].content_io_started_count
    repeated_content_io = 0
    canonical_trace = $canonicals[0]
}
$summaryPath = Join-Path $OutputDirectory "trace-summary.json"
[IO.File]::WriteAllText(
    $summaryPath,
    ($summary | ConvertTo-Json -Depth 100) + "`n",
    [Text.UTF8Encoding]::new($false))
Write-Host (
    "[gdspatial-legacy-ldg-trace] PASS 3/3; summary: {0}" -f
        $summaryPath
)
