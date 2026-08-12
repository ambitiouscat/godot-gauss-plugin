[CmdletBinding()]
param([string]$CMakeExecutable = "cmake")

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$manifestPath = Join-Path $repositoryRoot "native\contracts\spatial-core-readiness-contract.json"
$headerPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_tileset_lifecycle.h"
$sourcePath = Join-Path $repositoryRoot "native\src\core\spatial_tileset_lifecycle.cpp"
$ingressHeaderPath = Join-Path $repositoryRoot "native\include\gdspatial\core\godot_buffer_completion_ingress.h"
$ingressSourcePath = Join-Path $repositoryRoot "native\src\core\godot_buffer_completion_ingress.cpp"
$workHeaderPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_tileset_work_ledger.h"
$workSourcePath = Join-Path $repositoryRoot "native\src\core\spatial_tileset_work_ledger.cpp"
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\readiness"
$runRoot = Join-Path $artifactParent ([Guid]::NewGuid().ToString("N").Substring(0, 12))
$buildRoot = Join-Path $runRoot "build"
$checks = 0

function Assert-Condition {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) {
        throw $Message
    }
    $script:checks++
}

$manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding utf8 | ConvertFrom-Json
Assert-Condition ($manifest.schema_version -eq "gdspatial-spatial-readiness-contract-v1") "Unexpected readiness schema."
Assert-Condition ($manifest.contract_id -eq "gdspatial.spatial_core.readiness.internal.v1") "Unexpected readiness contract ID."
Assert-Condition ($manifest.status -eq "technical_preview_internal_contract") "Readiness contract must remain internal technical preview."
Assert-Condition ($manifest.public_classdb_api -eq $false) "Readiness contract must not expose public ClassDB API."
Assert-Condition ($manifest.explicit_load_required -eq $true) "Tileset load must remain explicit."
Assert-Condition (@($manifest.implicit_load_triggers).Count -eq 0) "No implicit load trigger is allowed."
Assert-Condition ((@($manifest.tileset_states) -join ",") -eq "UNLOADED,LOADING_ROOT,STREAMING,STOPPING,FAILED") "Tileset states changed."
Assert-Condition ($manifest.selection_authority -eq "cesium_native_current_selected_set") "Cesium selected-set authority changed."
Assert-Condition ((@($manifest.refinement_modes) -join ",") -eq "ADD,REPLACE") "Required refinement modes changed."
Assert-Condition ($manifest.gpu_completion_primitive -eq "rendering_device_fence_backed_completion") "GPU completion primitive changed."
Assert-Condition ($manifest.arbitrary_frame_delay_is_completion -eq $false) "Frame delay cannot establish completion."
Assert-Condition ($manifest.replace_policy -eq "retain_nearest_usable_ancestor_until_all_current_selected_content_is_ready") "REPLACE fallback policy changed."
Assert-Condition ($manifest.add_policy -eq "retain_parent_and_publish_only_current_ready_children") "ADD fallback policy changed."
Assert-Condition ($manifest.logical_cancellation -eq "invalidate_publication_without_claiming_transport_abort") "Logical cancellation policy changed."
Assert-Condition ($manifest.work_ledger.id -eq "gdspatial.spatial_core.tileset_work_ledger.internal.v1") "Tileset work-ledger identity changed."
Assert-Condition ($manifest.work_ledger.owns_threads -eq $false) "Core work ledger must not own worker threads."
Assert-Condition ($manifest.work_ledger.owns_payload_state -eq $false) "Core work ledger must not own feature payload state."
Assert-Condition ($manifest.work_ledger.admission_lane -eq "worker") "New content work must enter through the worker lane."
Assert-Condition ((@($manifest.work_ledger.continuation_order) -join ",") -eq "worker,main,render,rendering_device_resource") "Work continuation order changed."
Assert-Condition ($manifest.work_ledger.cancelled_render_work_may_allocate_device_resources -eq $false) "Cancelled render work must not create a new device resource."
Assert-Condition ($manifest.work_ledger.safe_release_requires_all_lanes_zero -eq $true) "Safe release must require every lane to drain."
Assert-Condition ((@($manifest.readiness_requirements) -join ",") -eq "exact_tileset_owner,current_tileset_generation,exact_adapter_owner,current_content_generation,upload_submitted,dg4_gpu_completion_proof,frame_boundary_publication") "Readiness requirements changed."
Assert-Condition ((@($manifest.retirement_order) -join ",") -eq "invalidate_generation,drain_worker_ownership,drain_main_callbacks,drain_render_callbacks,retire_rendering_device_resources,release_tileset_owner") "Retirement order changed."
Assert-Condition ((@($manifest.events) -join ",") -eq "root_ready,first_content_ready,view_quiescent,streaming_stats_changed,failure") "Observable event set changed."
Assert-Condition ($manifest.test_target -eq "gdspatial_tileset_readiness_contract_test") "Readiness test target changed."
Assert-Condition ($manifest.work_drain_test_target -eq "gdspatial_tileset_work_drain_contract_test") "Work-drain test target changed."

$headerText = Get-Content -LiteralPath $headerPath -Raw -Encoding utf8
$sourceText = Get-Content -LiteralPath $sourcePath -Raw -Encoding utf8
$ingressHeaderText = Get-Content -LiteralPath $ingressHeaderPath -Raw -Encoding utf8
$ingressSourceText = Get-Content -LiteralPath $ingressSourcePath -Raw -Encoding utf8
$workHeaderText = Get-Content -LiteralPath $workHeaderPath -Raw -Encoding utf8
$workSourceText = Get-Content -LiteralPath $workSourcePath -Raw -Encoding utf8
Assert-Condition ($headerText.Contains("request_load")) "Explicit request_load contract is missing."
Assert-Condition ($headerText.Contains("pause_streaming")) "Pause contract is missing."
Assert-Condition ($headerText.Contains("resume_streaming")) "Resume contract is missing."
Assert-Condition ($headerText.Contains("begin_unload")) "Unload invalidation contract is missing."
Assert-Condition ($headerText.Contains("consume_cesium_selection")) "Cesium selected-set input is missing."
Assert-Condition ($headerText.Contains("mark_gpu_completion")) "GPU completion input is missing."
Assert-Condition ($headerText.Contains("commit_at_frame_boundary")) "Frame-boundary publication is missing."
Assert-Condition ($headerText.Contains("invalidate_tileset_generation")) "Generation invalidation is missing."
Assert-Condition (-not $headerText.Contains("ClassDB")) "Internal readiness header must not freeze ClassDB API."
Assert-Condition (-not $sourceText.Contains("http://")) "Readiness source introduced HTTP unexpectedly."
Assert-Condition (-not $sourceText.Contains("https://")) "Readiness source introduced HTTPS unexpectedly."
Assert-Condition (-not $sourceText.Contains("Cesium3DTilesSelection")) "Core must not implement a second Cesium traversal."
Assert-Condition ($sourceText.Contains("SpatialRefinementMode::replace")) "REPLACE implementation is missing."
Assert-Condition ($sourceText.Contains("SpatialRefinementMode::add")) "ADD implementation is missing."
Assert-Condition ($sourceText.Contains("ContentStage::upload_submitted")) "Upload submission ordering is missing."
Assert-Condition ($sourceText.Contains("completion_proof_valid")) "Completion proof validation is missing."
Assert-Condition ($ingressHeaderText.Contains("GodotBufferCompletionIngress")) "Godot completion owner is missing."
Assert-Condition ($ingressHeaderText.Contains("pending_callbacks")) "Completion callback ownership is not observable."
Assert-Condition ($ingressHeaderText.Contains("safe_to_destroy")) "Safe-destruction state is not observable."
Assert-Condition ($ingressHeaderText.Contains("confirm_render_thread_drain")) "Render-thread drain confirmation is missing."
Assert-Condition ($ingressHeaderText.Contains("callback_thread_violations")) "Callback thread violations are not observable."
Assert-Condition ($ingressSourceText.Contains("buffer_get_data_async")) "Real RenderingDevice completion callback is not connected."
Assert-Condition ($ingressSourceText.Contains("mark_gpu_completion")) "Godot completion does not drive readiness."
Assert-Condition ($ingressSourceText.Contains("publish_allowed")) "Logical cancellation does not suppress callback publication."
Assert-Condition ($ingressSourceText.Contains("pending_.erase(entry)")) "Completed callback ownership is not retired."
Assert-Condition ($ingressSourceText.Contains("render_thread_drain_confirmed_")) "Safe destruction is not gated by a later render-thread task."
Assert-Condition ($ingressSourceText.Contains("is_on_render_thread")) "RenderingDevice submission is not restricted to the render thread."
Assert-Condition ($ingressSourceText.Contains("RenderingDevice.buffer_get_data_async/frame_fence")) "Exact completion primitive identity changed."
Assert-Condition ($ingressSourceText.Contains("false,")) "Arbitrary frame delay must remain rejected by the identity."
Assert-Condition (-not $ingressSourceText.Contains("sync()")) "Completion owner must not block with RenderingDevice.sync()."
Assert-Condition ($workHeaderText.Contains("SpatialTilesetWorkLedger")) "Tileset work ledger is missing."
Assert-Condition ($workHeaderText.Contains("admit_worker")) "Worker admission entry is missing."
Assert-Condition ($workHeaderText.Contains("begin_shutdown")) "Work-ledger shutdown entry is missing."
Assert-Condition ($workHeaderText.Contains("advance_shutdown_barrier")) "Reverse drain barrier is missing."
Assert-Condition ($workHeaderText.Contains("accepts_publication")) "Publication suppression query is missing."
Assert-Condition ($workHeaderText.Contains("safe_to_release")) "Safe owner release state is not observable."
Assert-Condition ($workSourceText.Contains("generation_invalidated_ = true")) "Shutdown does not invalidate the tileset generation."
Assert-Condition ($workSourceText.Contains("is_next_lane")) "Ordered lane transitions are not enforced."
Assert-Condition ($workSourceText.Contains("next_lane == WorkLane::rendering_device_resource")) "Cancelled device-resource admission guard is missing."
Assert-Condition ($workSourceText.Contains("work.publication_allowed = false")) "Shutdown does not suppress pending publication."
Assert-Condition (-not $workSourceText.Contains("Cesium3DTilesSelection")) "Work ledger must not implement a second Cesium state machine."
Assert-Condition (-not $workSourceText.Contains("http://") -and -not $workSourceText.Contains("https://")) "Work ledger introduced network access unexpectedly."

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
try {
    & $CMakeExecutable -S $nativeSource -B $buildRoot -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
    if ($LASTEXITCODE -ne 0) {
        throw "Readiness contract configure failed."
    }

    $graph = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $buildRoot "gdspatial-target-graph.txt") -Encoding utf8) {
        $pair = $line.Split("=", 2)
        if ($pair.Count -eq 2) {
            $graph[$pair[0]] = $pair[1]
        }
    }
    Assert-Condition ($graph["readiness_contract_id"] -eq "gdspatial.spatial_core.readiness.internal.v1") "Target graph readiness ID changed."
    Assert-Condition ($graph["readiness_completion_primitive"] -eq "rendering_device_fence_backed_completion") "Target graph completion primitive changed."
    Assert-Condition ($graph["readiness_test_target"] -eq "gdspatial_tileset_readiness_contract_test") "Target graph omitted readiness test."
    Assert-Condition ($graph["tileset_work_ledger_id"] -eq "gdspatial.spatial_core.tileset_work_ledger.internal.v1") "Target graph work-ledger identity changed."
    Assert-Condition ($graph["tileset_work_drain_test_target"] -eq "gdspatial_tileset_work_drain_contract_test") "Target graph omitted work-drain test."
    Assert-Condition ($graph["core_public_classdb_abi_frozen"] -eq "ON") "Target graph omitted the later approved public ABI freeze."
    Assert-Condition ($graph["core_http_implementation_allowed"] -eq "ON") "Accepted accessor threat-model authorization is missing."

    & $CMakeExecutable --build $buildRoot --target gdspatial_tileset_readiness_contract_test
    if ($LASTEXITCODE -ne 0) {
        throw "Readiness contract build failed."
    }
    $testExecutable = Join-Path $buildRoot "gdspatial_tileset_readiness_contract_test.exe"
    Assert-Condition (Test-Path -LiteralPath $testExecutable -PathType Leaf) "Readiness test executable is missing."
    & $testExecutable
    if ($LASTEXITCODE -ne 0) {
        throw "Readiness contract executable failed."
    }
    $checks += 129

    & $CMakeExecutable --build $buildRoot --target gdspatial_tileset_work_drain_contract_test
    if ($LASTEXITCODE -ne 0) {
        throw "Tileset work-drain contract build failed."
    }
    $workTestExecutable = Join-Path $buildRoot "gdspatial_tileset_work_drain_contract_test.exe"
    Assert-Condition (Test-Path -LiteralPath $workTestExecutable -PathType Leaf) "Work-drain test executable is missing."
    & $workTestExecutable
    if ($LASTEXITCODE -ne 0) {
        throw "Tileset work-drain contract executable failed."
    }
    $checks += 86
}
finally {
    if (Test-Path -LiteralPath $runRoot) {
        $resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
        $resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
        if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove unexpected readiness validation directory: $resolvedRunRoot"
        }
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force
    }
}

Write-Host "[gdspatial-readiness] PASS ($checks checks; current generation and frame boundary enforced)"
