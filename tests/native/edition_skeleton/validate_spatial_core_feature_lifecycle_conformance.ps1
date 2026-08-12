[CmdletBinding()]
param(
    [switch]$RunSmoke,
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = ""
)

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$policyPath = Join-Path $repositoryRoot "native\contracts\spatial-core-feature-lifecycle-policy-v1.json"
$capabilityPath = Join-Path $repositoryRoot "native\contracts\spatial-streaming-core-capability.json"
$adapterContractPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_feature_prepare_contract.h"
$adapterHeaderPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_feature_prepare_adapter.h"
$instanceSourcePath = Join-Path $repositoryRoot "native\src\core\spatial_tileset_instance.cpp"
$selectionSourcePath = Join-Path $repositoryRoot "native\src\core\cesium_selected_set_adapter.cpp"
$smokeSourcePath = Join-Path $repositoryRoot "native\tests\godot_feature_lifecycle_conformance_smoke.cpp"
$cmakePath = Join-Path $repositoryRoot "native\CMakeLists.txt"
$runnerPath = Join-Path $repositoryRoot "tests\native\edition_skeleton\run_spatial_core_feature_lifecycle_conformance.ps1"
$checks = 0

function Assert-Condition {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) {
        throw $Message
    }
    $script:checks++
}

function Get-Json {
    param([string]$Path)
    Assert-Condition (Test-Path -LiteralPath $Path -PathType Leaf) "Feature-lifecycle artifact is missing: $Path"
    return Get-Content -LiteralPath $Path -Raw -Encoding UTF8 | ConvertFrom-Json
}

function Assert-FileRecord {
    param($Record, [string]$Label)
    $path = Join-Path $repositoryRoot ([string]$Record.path -replace "/", "\")
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "$Label path is missing."
    Assert-Condition ((Get-Item -LiteralPath $path).Length -eq [int64]$Record.bytes) "$Label byte count drifted."
    $sha256 = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
    Assert-Condition ($sha256 -eq [string]$Record.sha256) "$Label SHA-256 drifted."
}

$policy = Get-Json $policyPath
$capability = Get-Json $capabilityPath
foreach ($path in @(
    $adapterContractPath,
    $adapterHeaderPath,
    $instanceSourcePath,
    $selectionSourcePath,
    $smokeSourcePath,
    $cmakePath,
    $runnerPath
)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Feature-lifecycle source artifact is missing: $path"
}
$adapterContract = Get-Content -LiteralPath $adapterContractPath -Raw -Encoding UTF8
$adapterHeader = Get-Content -LiteralPath $adapterHeaderPath -Raw -Encoding UTF8
$instanceSource = Get-Content -LiteralPath $instanceSourcePath -Raw -Encoding UTF8
$selectionSource = Get-Content -LiteralPath $selectionSourcePath -Raw -Encoding UTF8
$smokeSource = Get-Content -LiteralPath $smokeSourcePath -Raw -Encoding UTF8
$cmake = Get-Content -LiteralPath $cmakePath -Raw -Encoding UTF8
$runner = Get-Content -LiteralPath $runnerPath -Raw -Encoding UTF8

Assert-Condition ($policy.schema_version -eq "gdspatial-spatial-core-feature-lifecycle-policy-v1") "Unexpected feature-lifecycle policy schema."
Assert-Condition ($policy.policy_id -eq "gdspatial.core.feature_lifecycle_conformance.internal.v1" -and $policy.status -eq "frozen_technical_policy") "Feature-lifecycle policy identity changed."
Assert-Condition ((@($policy.tasks) -join ",") -eq "2.2,2.4,2.5") "Feature-lifecycle task boundary changed."
Assert-Condition ($policy.public_classdb_api -eq $false -and $policy.production_registration -eq $false -and $policy.production_feature_payload_support_claimed -eq $false) "Feature-lifecycle policy opened a product surface."
Assert-Condition ($policy.adapter_interface.id -eq "gdspatial.core.feature_prepare_adapter.internal.v1" -and $policy.adapter_interface.default_registration -eq $false) "Feature adapter identity or registration boundary changed."
Assert-Condition ((@($policy.adapter_interface.context_authorities) -join ",") -eq "SpatialTilesetWorkLedger,SpatialReadinessOverlay,CesiumSelectedSetAdapter,SpatialBudgetCoordinator") "Feature adapter authorities changed."
Assert-Condition ((@($policy.real_owner_path) -join ",") -eq "SpatialProcessServices,SpatialTilesetInstance,Cesium3DTilesSelection::Tileset,SpatialCompositePrepareRendererResources,renderer_neutral_feature_adapter") "Real owner path changed."
Assert-Condition ((@($policy.real_queue_path) -join ",") -eq "prepareInLoadThread,prepareInMainThread,RenderingServer::call_on_render_thread,RenderingDevice::storage_buffer_create,RenderingDevice::buffer_get_data_async,SpatialCompositePrepareRendererResources::free,RenderingDevice::free_rid") "Real queue path changed."
Assert-Condition ($policy.selection_and_readiness.authority -eq "Cesium3DTilesSelection::Tileset::updateViewGroupOffline") "Cesium selection authority changed."
Assert-Condition ($policy.selection_and_readiness.structural_non_render_tiles_filtered -eq $true -and $policy.selection_and_readiness.preselection_content_admission -eq $true -and $policy.selection_and_readiness.gpu_completion_before_selection_publishable -eq $false) "Preselection or structural-tile boundary changed."
Assert-Condition ($policy.selection_and_readiness.replace_ancestor_retained_until_all_selected_children_ready -eq $true -and $policy.selection_and_readiness.add_parent_retained_when_child_publishes -eq $true -and $policy.selection_and_readiness.frame_boundary_commit_required -eq $true) "ADD/REPLACE readiness rules changed."
Assert-Condition ((@($policy.budget_categories) -join ",") -eq "physical_gpu,staging_upload,decoded_cpu,transition") "Feature budget categories changed."
Assert-Condition ([int]$policy.required_runtime_counts.real_spatial_tileset_instances -eq 3 -and [int]$policy.required_runtime_counts.add_selected_content -eq 2 -and [int]$policy.required_runtime_counts.replace_parent_then_children -eq 3) "Feature runtime topology changed."
Assert-Condition ([int]$policy.required_runtime_counts.accepted_completions -eq 5 -and [int]$policy.required_runtime_counts.logical_cancellations -eq 1 -and [int]$policy.required_runtime_counts.suppressed_callbacks -eq 1 -and [int]$policy.required_runtime_counts.minimum_composite_load_main_free_calls -eq 6) "Feature runtime cardinality changed."
Assert-Condition ((@($policy.required_final_zero) -join ",") -eq "active_workers,active_work,pending_completion_callbacks,budget_tickets,live_renderer_resources,pending_render_retirements,cesium_tilesets,composite_owners") "Feature final-zero policy changed."
Assert-Condition ($policy.acceptance_effect.task_2_2_may_close -eq $true -and $policy.acceptance_effect.task_2_4_may_close -eq $true -and $policy.acceptance_effect.task_2_5_may_close -eq $true) "Feature lifecycle task boundary changed."
Assert-Condition ($policy.acceptance_effect.production_gaussian_mesh_binding_deferred -eq $true -and $policy.acceptance_effect.public_classdb_abi_frozen -eq $false -and $policy.acceptance_effect.downstream_feature_adapters_authorized -eq $false -and $policy.acceptance_effect.core_exit_criteria_passed -eq $false) "Feature-lifecycle policy incorrectly opened a downstream gate."
Assert-Condition ($policy.target -eq "gdspatial_feature_lifecycle_conformance_smoke" -and $policy.runner -eq "tests/native/edition_skeleton/run_spatial_core_feature_lifecycle_conformance.ps1") "Feature-lifecycle target or runner changed."
Assert-Condition ($policy.validator -eq "tests/native/edition_skeleton/validate_spatial_core_feature_lifecycle_conformance.ps1" -and $policy.validation_basis -eq "static_contract_and_explicit_opt_in_runtime_smoke") "Feature-lifecycle validator or validation basis changed."
Assert-Condition ($capability.feature_lifecycle_conformance.id -eq $policy.policy_id) "Core capability references a different feature-lifecycle policy."
Assert-Condition ((@($capability.feature_lifecycle_conformance.tasks_closed) -join ",") -eq "2.2,2.4,2.5") "Core capability closes the wrong feature-lifecycle tasks."
Assert-Condition ($capability.feature_lifecycle_conformance.real_owner -eq "SpatialTilesetInstance_single_composite" -and $capability.feature_lifecycle_conformance.selection_authority -eq "Cesium3DTilesSelection::Tileset::updateViewGroupOffline") "Core capability owner or selection authority changed."
Assert-Condition ($capability.feature_lifecycle_conformance.renderer_adapter -eq "test_only_renderer_neutral" -and $capability.feature_lifecycle_conformance.production_registration -eq $false -and $capability.feature_lifecycle_conformance.public_classdb_api -eq $false) "Core capability exposed the conformance adapter."
Assert-Condition ($capability.feature_lifecycle_conformance.production_gaussian_mesh_binding -eq "deferred_to_downstream_changes") "Core capability lost the production binding deferral."
Assert-Condition ($capability.acceptance.real_composite_feature_lifecycle_conformance -eq $true -and $capability.acceptance.production_gaussian_mesh_binding_complete -eq $false) "Core capability acceptance boundary changed."
Assert-Condition ($capability.acceptance.decision -eq "BLOCKED_DOWNSTREAM_ADAPTER_ENTRY" -and $capability.acceptance.core_exit_criteria_passed -eq $false -and $capability.acceptance.downstream_feature_adapters_authorized -eq $false) "Feature lifecycle incorrectly opened downstream entry."

foreach ($marker in @(
    "SpatialTilesetWorkLedger* work_ledger",
    "SpatialReadinessOverlay* readiness",
    "CesiumSelectedSetAdapter* selected_set_adapter",
    "SpatialBudgetCoordinator* budget_coordinator"
)) {
    Assert-Condition ($adapterContract.Contains($marker)) "Feature adapter contract omitted authority marker: $marker"
}
Assert-Condition ($adapterHeader.Contains("class ISpatialFeaturePrepareAdapter")) "Feature adapter interface is missing."
foreach ($marker in @(
    "tileset_->updateViewGroupOffline",
    "feature_adapter_->bind_context",
    "feature_adapter_->begin_shutdown",
    "feature_adapter_->release_context",
    "drain_work_ledger"
)) {
    Assert-Condition ($instanceSource.Contains($marker)) "Tileset instance omitted lifecycle marker: $marker"
}
Assert-Condition ($selectionSource.Contains("getContent().isRenderContent()") -and $selectionSource.Contains("SpatialRefinementMode::add") -and $selectionSource.Contains("SpatialRefinementMode::replace")) "Selection ingress omitted structural filtering or refinement semantics."
foreach ($marker in @(
    "prepareInLoadThread",
    "prepareInMainThread",
    "call_on_render_thread",
    "storage_buffer_create",
    "submit_buffer_completion",
    "free_rid",
    "finish_retire",
    "confirm_render_thread_drain"
)) {
    Assert-Condition ($smokeSource.Contains($marker)) "Feature-lifecycle smoke omitted real path marker: $marker"
}
Assert-Condition ($cmake.Contains("if(GDSPATIAL_BUILD_SKELETON_TESTS)") -and $cmake.Contains("GDSPATIAL_FEATURE_LIFECYCLE_CONFORMANCE_TEST_TARGET")) "CMake omitted the skeleton-only feature-lifecycle target."
Assert-Condition ($cmake.Contains("feature_lifecycle_conformance_production_registration=OFF") -and $cmake.Contains("feature_lifecycle_conformance_public_classdb_api=OFF")) "CMake omitted the no-product feature-lifecycle boundary."
Assert-Condition ($runner.Contains('"--gpu-validation"') -and $runner.Contains("VUID-") -and $runner.Contains("fatalDiagnostics")) "Feature-lifecycle runner omitted Vulkan validation."
foreach ($field in @(
    "final_pending_completion_callbacks",
    "final_pending_render_retirements",
    "final_cesium_tilesets",
    "final_composite_owners"
)) {
    Assert-Condition ($runner.Contains($field)) "Feature-lifecycle runner omitted exact-zero check: $field"
}

$productionFiles = Get-ChildItem -LiteralPath (Join-Path $repositoryRoot "native\src") -File -Recurse
foreach ($file in $productionFiles) {
    $text = Get-Content -LiteralPath $file.FullName -Raw -Encoding UTF8
    Assert-Condition (-not $text.Contains("GodotFeatureLifecycleConformanceSmoke")) "Test-only feature-lifecycle class leaked into production source: $($file.FullName)"
    Assert-Condition (-not $text.Contains("RendererNeutralFeatureAdapter")) "Test-only feature adapter leaked into production source: $($file.FullName)"
}

if ($RunSmoke) {
    $arguments = @{}
    if (-not [string]::IsNullOrWhiteSpace($GodotExecutable)) { $arguments["GodotExecutable"] = $GodotExecutable }
    if (-not [string]::IsNullOrWhiteSpace($BuildDirectory)) { $arguments["BuildDirectory"] = $BuildDirectory }
    & $runnerPath @arguments
    if ($LASTEXITCODE -ne 0) {
        throw "Feature-lifecycle conformance smoke failed."
    }
    $checks++
}

Write-Host "[gdspatial-feature-lifecycle-policy] PASS ($checks checks; tasks 2.2/2.4/2.5 close; production binding remains deferred)"
