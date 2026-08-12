[CmdletBinding()]
param(
    [string]$OutputDirectory = ""
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $repositoryRoot "tests\.artifacts\dg5a-final-gate"
}

function Read-Json {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "Required evidence is missing: $Path"
    }
    return Get-Content -LiteralPath $Path -Raw -Encoding UTF8 |
        ConvertFrom-Json
}

$script:checks = 0
function Assert-Condition {
    param([bool]$Condition, [string]$Message)
    $script:checks++
    if (-not $Condition) {
        throw $Message
    }
}

function Write-Utf8File {
    param([string]$Path, [string]$Content)
    [IO.File]::WriteAllText(
        $Path,
        $Content,
        [Text.UTF8Encoding]::new($false)
    )
}

$pageAHash = "150f080698b476d2ad54433f722d66258f25a7d73d6a87d48ef2f2c43f50d3a4"
$completionSource = Join-Path $repositoryRoot "native\tests\godot_gaussian_completion_smoke.cpp"
$completionSourceHash = (
    Get-FileHash -LiteralPath $completionSource -Algorithm SHA256
).Hash.ToLowerInvariant()

$windowsComposite = Read-Json (
    Join-Path $repositoryRoot "tests\.artifacts\composite-prepare-smoke\summary.json"
)
$linuxComposite = Read-Json (
    Join-Path $repositoryRoot "tests\.artifacts\composite-prepare-smoke\linux\summary.json"
)
$windowsCompletion = Read-Json (
    Join-Path $repositoryRoot "tests\.artifacts\gaussian-completion\summary.json"
)
$linuxCompletion = Read-Json (
    Join-Path $repositoryRoot "tests\.artifacts\gaussian-completion\linux\summary.json"
)
$transitionEvidence = Read-Json (
    Join-Path $repositoryRoot "docs\reviews\evidence\2026-07-24-dg5a-transition-budget-proof.json"
)

$windowsPageA = @(
    $windowsComposite.runtime_matrix.scenarios |
        Where-Object { $_.name -eq "success_ldg_ply" }
)
Assert-Condition ($windowsPageA.Count -eq 1) `
    "Windows CompositePrepare evidence must contain exactly one Page A scenario."
$windowsPageA = $windowsPageA[0]

Assert-Condition (
    $windowsComposite.ok -and
    $windowsComposite.verdict -eq "PASS" -and
    $windowsComposite.observations.checks -eq 66 -and
    $windowsComposite.observations.checks_passed -eq 66 -and
    $windowsComposite.observations.page_a_exercised -and
    $windowsComposite.observations.page_a_trace_valid -and
    $windowsComposite.observations.page_a_source_identity -eq "sha256:$pageAHash"
) "Windows CompositePrepare native Page A trace is incomplete."
Assert-Condition (
    $windowsComposite.runtime_matrix.rendering_driver -eq "vulkan" -and
    $windowsComposite.runtime_matrix.validation_layer_loaded -and
    $windowsComposite.runtime_matrix.validation_error_count -eq 0 -and
    $windowsPageA.ok -and
    $windowsPageA.validation_layer_loaded -and
    $windowsPageA.validation_error_count -eq 0 -and
    $windowsPageA.source_sha256 -eq $pageAHash
) "Windows Page A Vulkan validation evidence is incomplete."
Assert-Condition (
    $windowsPageA.result.outcome_state.ticket_gpu_completion_observed -and
    $windowsPageA.result.outcome_state.ticket_replacement_committed -and
    $windowsPageA.result.final_state.retired -and
    $windowsPageA.result.final_state.live_payloads -eq 0 -and
    $windowsPageA.result.final_state.completion_latency_us -gt 0
) "Windows Page A completion/readiness/teardown did not close."

Assert-Condition (
    $linuxComposite.ok -and
    $linuxComposite.verdict -eq "PASS" -and
    $linuxComposite.platform -eq "linux_x86_64" -and
    $linuxComposite.validation_layer_loaded -and
    $linuxComposite.native_sequence.checks -eq 66 -and
    $linuxComposite.native_sequence.checks_passed -eq 66 -and
    $linuxComposite.native_sequence.page_a_exercised -and
    $linuxComposite.native_sequence.page_a_trace_valid -and
    $linuxComposite.inputs.page_a_sha256 -eq $pageAHash
) "Linux CompositePrepare native Page A trace is incomplete."
Assert-Condition (
    $linuxComposite.runtime_sequence.ok -and
    $linuxComposite.runtime_sequence.outcome_state.ticket_gpu_completion_observed -and
    $linuxComposite.runtime_sequence.outcome_state.ticket_replacement_committed -and
    $linuxComposite.runtime_sequence.final_state.retired -and
    $linuxComposite.runtime_sequence.final_state.live_payloads -eq 0 -and
    $linuxComposite.runtime_sequence.final_state.completion_latency_us -gt 0
) "Linux Page A completion/readiness/teardown did not close."

foreach ($completion in @($windowsCompletion, $linuxCompletion)) {
    Assert-Condition (
        $completion.result -eq "PASS" -and
        $completion.completion_marker -and
        $completion.lifecycle_marker -and
        $completion.metrics_marker -and
        $completion.validation_layer_loaded -and
        $completion.fatal_diagnostics -eq 0 -and
        $completion.source_sha256 -eq $completionSourceHash
    ) "$($completion.platform) completion evidence is stale or failed."
    Assert-Condition (
        $completion.stress_cycles -eq 1000 -and
        $completion.uploads -eq 1000 -and
        $completion.upload_completions -eq 1000 -and
        $completion.consumer_dispatches -eq 1000 -and
        $completion.retirement_completions -eq 1000 -and
        $completion.page_b_observations -eq 500 -and
        $completion.page_c_observations -eq 500 -and
        $completion.early_reuse_attempts -eq 0 -and
        $completion.wrong_payload_observations -eq 0
    ) "$($completion.platform) B/C completion stress counters do not close."
    Assert-Condition (
        $completion.topology_cycles -eq 100 -and
        $completion.rid_lifecycle_cycles -eq 100 -and
        $completion.rid_sets_created -eq 100 -and
        $completion.rid_sets_destroyed -eq 100 -and
        $completion.loader_leases -eq 100
    ) "$($completion.platform) 100-cycle topology/RID proof is incomplete."
    Assert-Condition (
        $completion.final_prototype_pages -eq 0 -and
        $completion.final_rids -eq 0 -and
        $completion.pending_callbacks_at_destroy -eq 0 -and
        $completion.final_reservations -eq 0 -and
        $completion.final_pending_retirement_bytes -eq 0 -and
        $completion.final_loader_leases -eq 0
    ) "$($completion.platform) terminal ownership counters are not zero."
    Assert-Condition (
        $completion.topology_page_upload_bytes -eq 1223232000 -and
        $completion.topology_metadata_bytes -eq 3200 -and
        $completion.topology_overlap_entries -eq 51200 -and
        $completion.view_a_workspace_bytes -eq 409600 -and
        $completion.view_b_workspace_bytes -eq 921600 -and
        $completion.upload_completion_total_us -gt 0 -and
        $completion.upload_completion_max_us -gt 0 -and
        $completion.consumer_completion_total_us -gt 0 -and
        $completion.consumer_completion_max_us -gt 0
    ) "$($completion.platform) measured lifecycle/timing telemetry is incomplete."
    Assert-Condition (
        -not $completion.blocking_sync_used -and
        -not $completion.arbitrary_frame_delay_is_completion -and
        $completion.completion_primitive -eq "RenderingDevice.buffer_get_data_async/frame_fence"
    ) "$($completion.platform) used an unapproved completion mechanism."
}

Assert-Condition (
    $transitionEvidence.verdict -eq "PASS" -and
    $transitionEvidence.boundaries.exact_result -eq "ACCEPTED" -and
    $transitionEvidence.boundaries.total_minus_one_result -eq "BUDGET_EXCEEDED" -and
    $transitionEvidence.boundaries.reserve_minus_one_result -eq "BUDGET_EXCEEDED" -and
    $transitionEvidence.teardown.reserved_bytes -eq 0 -and
    $transitionEvidence.teardown.pending_retirement_bytes -eq 0 -and
    $transitionEvidence.teardown.device_bytes -eq 0
) "Section 5 transition evidence is absent or failed."

$nativeCMake = Get-Content -LiteralPath (
    Join-Path $repositoryRoot "native\CMakeLists.txt"
) -Raw -Encoding UTF8
$bootstrap = Get-Content -LiteralPath (
    Join-Path $repositoryRoot "native\src\bootstrap\extension_bootstrap.cpp"
) -Raw -Encoding UTF8
Assert-Condition (
    $nativeCMake.Contains("gaussian_residency_prototype_status=experimental_spike_only") -and
    $nativeCMake.Contains("gaussian_residency_prototype_public_classdb_api=OFF") -and
    $nativeCMake.Contains("gaussian_residency_prototype_edition_linkage=OFF") -and
    $nativeCMake.Contains("gaussian_completion_smoke_status=experimental_spike_only") -and
    $nativeCMake.Contains("gaussian_completion_smoke_public_classdb_api=OFF") -and
    $nativeCMake.Contains("gaussian_completion_smoke_edition_linkage=OFF")
) "Experimental target-graph isolation declarations are incomplete."
Assert-Condition (
    -not $bootstrap.Contains("GaussianResidencyPrototype") -and
    -not $bootstrap.Contains("GaussianTransitionBudget") -and
    -not $bootstrap.Contains("GodotGaussianCompletionSmoke")
) "An experimental DG-5A type entered the production bootstrap."

$summary = [ordered]@{
    schema = "gdspatial-dg5a-final-gate-summary-v1"
    captured_at = [DateTime]::UtcNow.ToString("o")
    verdict = "PASS"
    checks = $script:checks
    required_platforms = @("windows_x86_64", "linux_x86_64")
    page_a_sha256 = $pageAHash
    composite_prepare = [ordered]@{
        windows = [ordered]@{
            result = "PASS"
            validation_layer_loaded = $true
            completion_latency_us = [uint64]$windowsPageA.result.final_state.completion_latency_us
            read_us = [uint64]$windowsPageA.result.final_state.read_us
            decode_us = [uint64]$windowsPageA.result.final_state.decode_us
            load_prepare_us = [uint64]$windowsPageA.result.final_state.load_prepare_us
            main_prepare_us = [uint64]$windowsPageA.result.final_state.main_prepare_us
            upload_submit_us = [uint64]$windowsPageA.result.final_state.upload_submit_us
        }
        linux = [ordered]@{
            result = "PASS"
            validation_layer_loaded = $true
            completion_latency_us = [uint64]$linuxComposite.runtime_sequence.final_state.completion_latency_us
            read_us = [uint64]$linuxComposite.runtime_sequence.final_state.read_us
            decode_us = [uint64]$linuxComposite.runtime_sequence.final_state.decode_us
            load_prepare_us = [uint64]$linuxComposite.runtime_sequence.final_state.load_prepare_us
            main_prepare_us = [uint64]$linuxComposite.runtime_sequence.final_state.main_prepare_us
            upload_submit_us = [uint64]$linuxComposite.runtime_sequence.final_state.upload_submit_us
        }
    }
    lifecycle = [ordered]@{
        topology_cycles_per_platform = 100
        rid_cycles_per_platform = 100
        stress_cycles_per_platform = 1000
        final_prototype_pages = 0
        final_rids = 0
        final_callbacks = 0
        final_reservations = 0
        final_pending_retirement_bytes = 0
        final_loader_leases = 0
    }
    isolation = [ordered]@{
        status = "experimental_spike_only"
        public_classdb_api = $false
        edition_linkage = $false
        production_bootstrap_registration = $false
        rollback = "stop_process_and_replace_whole_edition"
    }
}

New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$summaryPath = Join-Path $OutputDirectory "summary.json"
Write-Utf8File -Path $summaryPath -Content (
    ($summary | ConvertTo-Json -Depth 8) + "`n"
)

Write-Host "[gdspatial-dg5a-final] PASS ($($script:checks) checks)"
Write-Host "[gdspatial-dg5a-final] Summary: $summaryPath"
