[CmdletBinding()]
param(
    [switch]$RunSmoke,
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$EvidencePath = ""
)

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$contractPath = Join-Path $repositoryRoot "native\contracts\spatial-core-lifecycle-topology-contract.json"
$capabilityPath = Join-Path $repositoryRoot "native\contracts\spatial-streaming-core-capability.json"
$sourcePath = Join-Path $repositoryRoot "native\tests\godot_lifecycle_topology_smoke.cpp"
$cmakePath = Join-Path $repositoryRoot "native\CMakeLists.txt"
$runnerPath = Join-Path $repositoryRoot "tests\native\edition_skeleton\run_spatial_core_lifecycle_topology.ps1"
$checks = 0

function Assert-Condition {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) {
        throw $Message
    }
    $script:checks++
}

foreach ($path in @($contractPath, $capabilityPath, $sourcePath, $cmakePath, $runnerPath)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Lifecycle-topology artifact is missing: $path"
}

$contract = Get-Content -LiteralPath $contractPath -Raw -Encoding utf8 | ConvertFrom-Json
$capability = Get-Content -LiteralPath $capabilityPath -Raw -Encoding utf8 | ConvertFrom-Json
$source = Get-Content -LiteralPath $sourcePath -Raw -Encoding utf8
$cmake = Get-Content -LiteralPath $cmakePath -Raw -Encoding utf8
$runner = Get-Content -LiteralPath $runnerPath -Raw -Encoding utf8

Assert-Condition ($contract.schema_version -eq "gdspatial-spatial-core-lifecycle-topology-contract-v1") "Unexpected lifecycle-topology contract schema."
Assert-Condition ($contract.contract_id -eq "gdspatial.core.lifecycle_topology.internal.v1") "Unexpected lifecycle-topology identity."
Assert-Condition ($contract.status -eq "technical_preview_internal_contract") "Lifecycle topology escaped technical-preview scope."
Assert-Condition ($contract.change_id -eq "add-spatial-streaming-core" -and $contract.task -eq "2.6") "Lifecycle topology is linked to the wrong task."
Assert-Condition ($contract.public_classdb_api -eq $false -and $contract.production_registration -eq $false) "Lifecycle topology opened a production API."
Assert-Condition ([int]$contract.cycles -eq 100) "Lifecycle cycle count changed."
Assert-Condition ([int]$contract.topology_per_cycle.rendering_devices -eq 1 -and [int]$contract.topology_per_cycle.worlds -eq 2) "Device/world topology changed."
Assert-Condition ([int]$contract.topology_per_cycle.tilesets_per_world -eq 2 -and [int]$contract.topology_per_cycle.total_tilesets -eq 4) "Tileset topology changed."
Assert-Condition ([int]$contract.topology_per_cycle.views_per_world -eq 2 -and [int]$contract.topology_per_cycle.total_views -eq 4) "View topology changed."
foreach ($component in @(
    "godot::RenderingDevice",
    "godot::World3D",
    "godot::WorkerThreadPool",
    "SpatialProcessServices",
    "SpatialTilesetInstance",
    "Cesium3DTilesSelection::Tileset",
    "SpatialViewContext",
    "SpatialBudgetCoordinator",
    "SpatialTilesetWorkLedger",
    "GodotBufferCompletionIngress"
)) {
    Assert-Condition (@($contract.real_runtime_components) -contains $component) "Lifecycle contract omitted real component: $component"
}
Assert-Condition ((@($contract.queue_path) -join ",") -eq "godot_worker_thread_pool,cesium_main_thread_continuation,godot_render_thread,rendering_device_resource,buffer_get_data_async_completion,render_thread_retirement") "Lifecycle queue path changed."
Assert-Condition ((@($contract.tracked_budget_categories) -join ",") -eq "physical_gpu,staging_upload,decoded_cpu,transition,view_workspace,process_raw_inflight") "Lifecycle budget categories changed."
Assert-Condition ($contract.renderer_conformance_adapter.kind -eq "test_only_renderer_neutral") "Lifecycle renderer adapter scope changed."
Assert-Condition ($contract.renderer_conformance_adapter.production_feature_adapter -eq $false -and $contract.renderer_conformance_adapter.feature_payload_support_claimed -eq $false) "Lifecycle gate claimed feature support."
Assert-Condition ([int]$contract.renderer_conformance_adapter.jobs_per_cycle -eq 4 -and [int]$contract.renderer_conformance_adapter.accepted_completions_per_cycle -eq 2 -and [int]$contract.renderer_conformance_adapter.logical_cancellations_per_cycle -eq 2) "Lifecycle per-cycle work cardinality changed."
Assert-Condition ($contract.acceptance_boundary.task_2_6_may_close -eq $true) "Task 2.6 completion boundary was removed."
Assert-Condition ($contract.acceptance_boundary.task_2_4_production_submission_binding_closed -eq $false -and $contract.acceptance_boundary.task_2_5_production_composite_queue_binding_closed -eq $false) "Lifecycle gate incorrectly closed production feature tasks."
Assert-Condition ($contract.acceptance_boundary.downstream_feature_adapters_authorized -eq $false -and $contract.acceptance_boundary.core_exit_criteria_passed -eq $false) "Lifecycle gate incorrectly opened downstream entry."
Assert-Condition ($contract.target -eq "gdspatial_lifecycle_topology_smoke") "Lifecycle smoke target changed."
Assert-Condition ($contract.runner -eq "tests/native/edition_skeleton/run_spatial_core_lifecycle_topology.ps1") "Lifecycle runner changed."
Assert-Condition ($contract.validation_basis -eq "static_contract_and_explicit_opt_in_runtime_smoke") "Lifecycle validation basis changed."

Assert-Condition ($capability.lifecycle_topology.id -eq $contract.contract_id) "Core capability references a different lifecycle topology."
Assert-Condition ($capability.lifecycle_topology.manifest -eq "native/contracts/spatial-core-lifecycle-topology-contract.json") "Core capability omitted the lifecycle contract."
Assert-Condition ([int]$capability.lifecycle_topology.cycles -eq 100 -and [int]$capability.lifecycle_topology.worlds -eq 2 -and [int]$capability.lifecycle_topology.tilesets_per_world -eq 2 -and [int]$capability.lifecycle_topology.views_per_world -eq 2) "Core capability lifecycle topology changed."
Assert-Condition ($capability.lifecycle_topology.renderer_adapter -eq "test_only_renderer_neutral") "Core capability lifecycle adapter changed."
Assert-Condition ($capability.lifecycle_topology.production_registration -eq $false -and $capability.lifecycle_topology.public_classdb_api -eq $false) "Core capability opened lifecycle topology as product API."
Assert-Condition ($capability.acceptance.real_godot_cesium_lifecycle_topology_100_cycles -eq $true) "Core capability did not record the passing lifecycle gate."
Assert-Condition ($capability.acceptance.decision -eq "BLOCKED_DOWNSTREAM_ADAPTER_ENTRY" -and $capability.acceptance.core_exit_criteria_passed -eq $false -and $capability.acceptance.downstream_feature_adapters_authorized -eq $false) "Lifecycle gate incorrectly opened downstream entry."

foreach ($marker in @(
    "constexpr std::uint64_t cycle_count = 100",
    "constexpr std::size_t world_count = 2",
    "constexpr std::size_t tilesets_per_world = 2",
    "constexpr std::size_t views_per_world = 2",
    "SpatialProcessServices",
    "SpatialTilesetInstance",
    "SpatialViewContext",
    "services_->make_asset_accessor(route)",
    "call_on_render_thread",
    "storage_buffer_create",
    "submit_buffer_completion",
    "begin_shutdown"
)) {
    Assert-Condition ($source.Contains($marker)) "Lifecycle smoke omitted implementation marker: $marker"
}
Assert-Condition ($source.Contains("SpatialTilesetWorkResult::cancelled") -and $source.Contains("confirm_render_thread_drain")) "Lifecycle smoke omitted cancellation-aware render retirement."
Assert-Condition ($source.Contains('\"final_active_workers\":0') -and $source.Contains('\"final_tracked_bytes\":0')) "Lifecycle smoke omitted exact-zero output."
Assert-Condition ($cmake.Contains("if(GDSPATIAL_BUILD_SKELETON_TESTS)") -and $cmake.Contains("gdspatial_lifecycle_topology_smoke") -and $cmake.Contains("GDSPATIAL_LIFECYCLE_TOPOLOGY_TEST_TARGET")) "CMake omitted the skeleton-only lifecycle target."
Assert-Condition ($cmake.Contains("lifecycle_topology_renderer_adapter=test_only_renderer_neutral") -and $cmake.Contains("lifecycle_topology_public_classdb_api=OFF")) "CMake omitted the lifecycle boundary evidence."
Assert-Condition ($runner.Contains('"--gpu-validation"') -and $runner.Contains("VUID-") -and $runner.Contains("fatalDiagnostics")) "Lifecycle runner omitted Vulkan validation or fatal diagnostics."
Assert-Condition ($runner.Contains("cesium_tilesets_created -eq 400") -and $runner.Contains("callbacks_suppressed -eq 200") -and $runner.Contains("final_tracked_bytes -eq 0")) "Lifecycle runner omitted cardinality or exact-zero checks."

$productionFiles = Get-ChildItem -LiteralPath (Join-Path $repositoryRoot "native\src") -File -Recurse
foreach ($file in $productionFiles) {
    $text = Get-Content -LiteralPath $file.FullName -Raw -Encoding utf8
    Assert-Condition (-not $text.Contains("GodotLifecycleTopologySmoke")) "Test-only lifecycle class leaked into production source: $($file.FullName)"
}

if ($RunSmoke) {
    $arguments = @{}
    if (-not [string]::IsNullOrWhiteSpace($GodotExecutable)) { $arguments["GodotExecutable"] = $GodotExecutable }
    if (-not [string]::IsNullOrWhiteSpace($BuildDirectory)) { $arguments["BuildDirectory"] = $BuildDirectory }
    & $runnerPath @arguments
    $checks++
}

Write-Host "[gdspatial-lifecycle-topology-contract] PASS ($checks checks; task 2.6 closes without opening production feature adapters)"
