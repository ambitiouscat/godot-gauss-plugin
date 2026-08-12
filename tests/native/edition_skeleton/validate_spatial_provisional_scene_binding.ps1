[CmdletBinding()]
param(
    [string]$RepositoryRoot = ""
)

$ErrorActionPreference = "Stop"
$script:checks = 0

function Assert-Condition {
    param(
        [bool]$Condition,
        [string]$Message
    )
    $script:checks++
    if (-not $Condition) {
        throw $Message
    }
}

if ([string]::IsNullOrWhiteSpace($RepositoryRoot)) {
    $RepositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
}
else {
    $RepositoryRoot = (Resolve-Path -LiteralPath $RepositoryRoot).Path
}

$contractPath = Join-Path $RepositoryRoot "native\contracts\spatial-core-provisional-scene-binding-contract.json"
$capabilityPath = Join-Path $RepositoryRoot "native\contracts\spatial-streaming-core-capability.json"
$probeHeaderPath = Join-Path $RepositoryRoot "native\src\bootstrap\edition_skeleton_probe.h"
$probeSourcePath = Join-Path $RepositoryRoot "native\src\bootstrap\edition_skeleton_probe.cpp"
$bootstrapPath = Join-Path $RepositoryRoot "native\src\bootstrap\extension_bootstrap.cpp"
$cmakePath = Join-Path $RepositoryRoot "native\CMakeLists.txt"
$runnerPath = Join-Path $RepositoryRoot "tests\native\edition_skeleton\run_windows_edition_matrix.ps1"
$tasksPath = Join-Path $RepositoryRoot "openspec\changes\add-spatial-streaming-core\tasks.md"

foreach ($path in @(
    $contractPath,
    $capabilityPath,
    $probeHeaderPath,
    $probeSourcePath,
    $bootstrapPath,
    $cmakePath,
    $runnerPath,
    $tasksPath
)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Missing provisional scene-binding input: $path"
}

$contract = Get-Content -LiteralPath $contractPath -Raw -Encoding UTF8 | ConvertFrom-Json
$capability = Get-Content -LiteralPath $capabilityPath -Raw -Encoding UTF8 | ConvertFrom-Json
$header = Get-Content -LiteralPath $probeHeaderPath -Raw -Encoding UTF8
$source = Get-Content -LiteralPath $probeSourcePath -Raw -Encoding UTF8
$bootstrap = Get-Content -LiteralPath $bootstrapPath -Raw -Encoding UTF8
$cmake = Get-Content -LiteralPath $cmakePath -Raw -Encoding UTF8
$runner = Get-Content -LiteralPath $runnerPath -Raw -Encoding UTF8
$tasks = Get-Content -LiteralPath $tasksPath -Raw -Encoding UTF8

Assert-Condition ($contract.schema_version -eq "gdspatial-provisional-scene-binding-contract-v1") "Unexpected scene-binding schema."
Assert-Condition ($contract.contract_id -eq "gdspatial.core.edition_skeleton_scene_binding.internal.v1") "Unexpected scene-binding identity."
Assert-Condition ($contract.status -eq "technical_preview_validation_shell") "Scene binding escaped validation-only status."
Assert-Condition ($contract.provisional_class_name -eq "EditionSkeletonSceneBindingProbe") "Provisional class name changed."
Assert-Condition ($contract.public_classdb_api -eq $false) "Scene binding opened a public ClassDB API."
Assert-Condition ($contract.final_classdb_names_frozen -eq $false) "The provisional validation shell must not freeze final ClassDB names."
Assert-Condition ($contract.automatic_binding -eq $false -and $contract.parent_inference -eq $false) "Scene binding became implicit."
Assert-Condition ((@($contract.explicit_properties) -join ",") -eq "camera_path,georeference_path,origin_wgs84,workspace_bytes") "Explicit scene-binding properties changed."
Assert-Condition ((@($contract.explicit_methods) -join ",") -eq "request_bind,update_binding,rebase_origin,request_unbind,get_binding_snapshot") "Explicit validation methods changed."
Assert-Condition ($contract.io_policy.construction_performs_io -eq $false -and $contract.io_policy.binding_performs_content_io -eq $false -and $contract.io_policy.source_node_available -eq $false) "Validation shell gained content-I/O authority."
Assert-Condition ([int]$contract.windows_validation.required_rows -eq 9 -and [int]$contract.windows_validation.required_editions -eq 3 -and [int]$contract.windows_validation.required_processes -eq 27) "Windows validation cardinality changed."
Assert-Condition ($contract.windows_validation.requires_real_rendering_device -eq $true -and $contract.windows_validation.requires_real_world3d -eq $true -and $contract.windows_validation.requires_explicit_camera_and_viewport -eq $true) "Windows validation stopped requiring real Godot identities."
Assert-Condition ($contract.windows_validation.requires_origin_rebase_event -eq $true -and $contract.windows_validation.requires_exact_zero_after_unbind -eq $true) "Rebase or exact-zero gate was removed."
Assert-Condition ($contract.task_effect.task_2_1 -like "advanced_but_open*") "Task 2.1 boundary changed."
Assert-Condition ($contract.task_effect.task_6_1 -like "advanced_but_open*") "Task 6.1 boundary changed."
Assert-Condition ($contract.task_effect.task_1_4 -eq "open_pending_public_abi_contract") "Public ABI task boundary changed."
Assert-Condition ($contract.task_effect.task_1_1 -eq "closed_by_dg2b") "Accepted DG-2B entry evidence is missing."

Assert-Condition ($capability.provisional_scene_binding.id -eq $contract.contract_id) "Capability references another scene-binding contract."
Assert-Condition ($capability.provisional_scene_binding.manifest -eq "native/contracts/spatial-core-provisional-scene-binding-contract.json") "Capability omitted the scene-binding manifest."
Assert-Condition ($capability.provisional_scene_binding.class_name -eq $contract.provisional_class_name) "Capability class name drifted."
Assert-Condition ($capability.provisional_scene_binding.public_classdb_api -eq $false -and $capability.provisional_scene_binding.final_classdb_names_frozen -eq $false) "Capability opened final ClassDB API."
Assert-Condition ($capability.provisional_scene_binding.automatic_binding -eq $false -and $capability.provisional_scene_binding.parent_inference -eq $false) "Capability opened implicit binding."
Assert-Condition ($capability.provisional_scene_binding.content_io -eq $false -and $capability.provisional_scene_binding.source_node_available -eq $false) "Capability opened source loading."
Assert-Condition ($capability.acceptance.decision -eq "BLOCKED_DOWNSTREAM_ADAPTER_ENTRY" -and $capability.acceptance.core_exit_criteria_passed -eq $false -and $capability.acceptance.downstream_feature_adapters_authorized -eq $false) "Scene binding incorrectly opened downstream entry."
Assert-Condition ($capability.acceptance.public_classdb_abi_frozen -eq $true -and $capability.acceptance.public_local_remote_source_binding_available -eq $false) "Capability lost the later ABI approval or prematurely claimed the public source API."
Assert-Condition ($capability.acceptance.provisional_scene_binding_round_trip_available -eq $true) "Capability omitted provisional scene-binding evidence."

Assert-Condition ($header.Contains("class EditionSkeletonSceneBindingProbe")) "Probe class is missing."
foreach ($marker in @(
    "camera_path_",
    "georeference_path_",
    "request_bind()",
    "update_binding()",
    "rebase_origin",
    "request_unbind()",
    "SpatialViewContext",
    "SpatialGeoreference"
)) {
    Assert-Condition ($header.Contains($marker)) "Probe header omitted marker: $marker"
}

foreach ($marker in @(
    "get_world_3d()",
    "get_rendering_device()",
    "get_scenario().is_valid()",
    "get_space().is_valid()",
    "register_rendering_device",
    "register_world",
    "register_view",
    "make_view_context",
    "configure_wgs84_origin",
    "set_georeference_to_world",
    "rebase_origin",
    "begin_shutdown",
    "finish_shutdown",
    "remove_view",
    "remove_world",
    "remove_rendering_device",
    '"automatic_binding"] = false',
    '"parent_inference"] = false',
    '"public_classdb_api"] = false'
)) {
    Assert-Condition ($source.Contains($marker)) "Probe implementation omitted marker: $marker"
}

Assert-Condition ($bootstrap.Contains("register_class<EditionSkeletonSceneBindingProbe>()")) "Bootstrap did not register the provisional probe."
Assert-Condition ($cmake.Contains("provisional_scene_binding_public_classdb_api=OFF")) "Target graph omitted public-API fail-closed state."
Assert-Condition ($cmake.Contains("provisional_scene_binding_source_node=OFF")) "Target graph omitted source-node fail-closed state."
Assert-Condition ($runner.Contains('"EditionSkeletonSceneBindingProbe"')) "Windows matrix omitted the provisional class."
Assert-Condition ($runner.Contains('"scene_binding_round_trip": false')) "Windows matrix omitted the round-trip result."
Assert-Condition ($runner.Contains('scene_binding.call("request_bind")')) "Windows matrix omitted explicit bind."
Assert-Condition ($runner.Contains('scene_binding.call("request_unbind")')) "Windows matrix omitted explicit unbind."
Assert-Condition ($runner.Contains('"process_device_domains", -1')) "Windows matrix omitted exact-zero device verification."
Assert-Condition ($runner.Contains('"origin_rebase_generation", 0')) "Windows matrix omitted origin-rebase verification."

Assert-Condition ($tasks.Contains('- [x] 1.1 Link the accepted DG-0, DG-2B, DG-3, and DG-4 evidence')) "Task 1.1 did not close with DG-2B."
Assert-Condition ($tasks.Contains('- [x] 1.4 Freeze product-prefixed ClassDB names')) "Task 1.4 does not record the separately approved public ABI."
Assert-Condition ($tasks.Contains('- [ ] 2.1 Implement `SpatialProcessServices`')) "Task 2.1 was closed by a provisional probe."
Assert-Condition ($tasks.Contains('- [ ] 6.1 Implement explicit georeference')) "Task 6.1 was closed by a provisional probe."

Write-Host "[gdspatial-provisional-scene-binding] PASS ($script:checks checks; DG-2B accepted; runtime public API/source node remain blocked)"
