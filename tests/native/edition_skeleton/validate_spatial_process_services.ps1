[CmdletBinding()]
param([string]$CMakeExecutable = "cmake")

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$manifestPath = Join-Path $repositoryRoot "native\contracts\spatial-core-process-services-contract.json"
$serviceHeaderPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_process_services.h"
$serviceSourcePath = Join-Path $repositoryRoot "native\src\core\spatial_process_services.cpp"
$workerHeaderPath = Join-Path $repositoryRoot "native\include\gdspatial\core\godot_worker_task_processor.h"
$workerSourcePath = Join-Path $repositoryRoot "native\src\core\godot_worker_task_processor.cpp"
$runtimeHeaderPath = Join-Path $repositoryRoot "native\include\gdspatial\core\godot_spatial_process_runtime.h"
$runtimeSourcePath = Join-Path $repositoryRoot "native\src\core\godot_spatial_process_runtime.cpp"
$bootstrapPath = Join-Path $repositoryRoot "native\src\bootstrap\extension_bootstrap.cpp"
$testPath = Join-Path $repositoryRoot "native\tests\spatial_process_services_test.cpp"
$smokePath = Join-Path $repositoryRoot "native\tests\godot_process_services_smoke.cpp"
$runnerPath = Join-Path $repositoryRoot "tests\native\edition_skeleton\run_process_services_smoke.ps1"
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\spatial-process-services-contract"
$runRoot = Join-Path $artifactParent ([Guid]::NewGuid().ToString("N"))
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
Assert-Condition ($manifest.schema_version -eq "gdspatial-spatial-process-services-contract-v1") "Unexpected process-services schema."
Assert-Condition ($manifest.contract_id -eq "gdspatial.core.process_services.internal.v1") "Unexpected process-services identity."
Assert-Condition ($manifest.status -eq "technical_preview_internal_contract") "Process services must remain internal technical preview."
Assert-Condition ($manifest.public_classdb_api -eq $false) "Process services entered public ClassDB."
Assert-Condition ($manifest.mutation_thread -eq "godot_main_thread") "Process ownership mutation thread changed."
Assert-Condition ((@($manifest.process_services) -join ",") -eq "async_system,credit_system,credit_aggregator,telemetry_aggregator,asset_accessor_policy,ownership_registry") "Process shared-service inventory changed."
Assert-Condition ($manifest.cardinality.instances_per_edition_process -eq 1) "Process service cardinality changed."
Assert-Condition ($manifest.cardinality.budget_domains_per_rendering_device -eq 1) "Device budget cardinality changed."
Assert-Condition ($manifest.cardinality.world_runtimes_per_world_and_device -eq 1) "World runtime cardinality changed."
Assert-Condition ((@($manifest.source_routes) -join ",") -eq "res,https") "Process source routes changed."
Assert-Condition ((@($manifest.destruction_order) -join ",") -eq "tileset_and_view,world_runtime,rendering_device_domain,process_services") "Reverse destruction order changed."
Assert-Condition ($manifest.authority.tileset_selection -eq $false) "Process service acquired Cesium selection authority."
Assert-Condition ($manifest.authority.feature_device_allocations -eq $false) "Process service acquired feature allocation ownership."
Assert-Condition ($manifest.authority.scene_tree -eq $false) "Process service acquired SceneTree ownership."
Assert-Condition ($manifest.authority.rendering_device_calls -eq $false) "Process service acquired RenderingDevice calls."
Assert-Condition ($manifest.test_target -eq "gdspatial_process_services_test") "Process service test target changed."

$paths = @(
    $serviceHeaderPath, $serviceSourcePath,
    $workerHeaderPath, $workerSourcePath,
    $runtimeHeaderPath, $runtimeSourcePath,
    $bootstrapPath, $testPath, $smokePath, $runnerPath
)
foreach ($path in $paths) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Process-services artifact is missing: $path"
}

$serviceHeader = Get-Content -LiteralPath $serviceHeaderPath -Raw -Encoding utf8
$serviceSource = Get-Content -LiteralPath $serviceSourcePath -Raw -Encoding utf8
$workerHeader = Get-Content -LiteralPath $workerHeaderPath -Raw -Encoding utf8
$workerSource = Get-Content -LiteralPath $workerSourcePath -Raw -Encoding utf8
$runtimeHeader = Get-Content -LiteralPath $runtimeHeaderPath -Raw -Encoding utf8
$runtimeSource = Get-Content -LiteralPath $runtimeSourcePath -Raw -Encoding utf8
$bootstrap = Get-Content -LiteralPath $bootstrapPath -Raw -Encoding utf8
$test = Get-Content -LiteralPath $testPath -Raw -Encoding utf8
$smoke = Get-Content -LiteralPath $smokePath -Raw -Encoding utf8
$runner = Get-Content -LiteralPath $runnerPath -Raw -Encoding utf8

foreach ($required in @(
    "register_rendering_device",
    "register_world",
    "register_view",
    "remove_view",
    "make_asset_accessor",
    "make_tileset_instance",
    "make_view_context",
    "refresh_credits",
    "credit_entries",
    "telemetry_snapshot",
    "telemetry_shared",
    "begin_shutdown",
    "finish_shutdown",
    "one_budget_domain_per_rendering_device",
    "one_runtime_per_world_and_device"
)) {
    Assert-Condition ($serviceHeader.Contains($required)) "Process-service header marker is missing: $required"
}
foreach ($required in @(
    "std::unordered_map<SpatialOwnerId, DeviceDomain>",
    "std::unordered_map<SpatialOwnerId, SpatialOwnerId>",
    "view_to_world_",
    "make_godot_res_asset_accessor",
    "make_godot_http_asset_accessor",
    "SpatialAssetAccessorRouter",
    "SpatialTilesetInstance",
    "SpatialViewContext",
    "SpatialCesiumCreditBridge",
    "credit_aggregator_.begin_shutdown()",
    "credit_aggregator_.finish_shutdown()",
    "godot_res_asset_accessor_snapshot()",
    "godot_http_asset_accessor_snapshot()",
    "SpatialTelemetryGauge::physical_gpu_committed_bytes",
    "ownership_registry_.begin_shutdown()",
    "ownership_registry_.release_process()"
)) {
    Assert-Condition ($serviceSource.Contains($required)) "Process-service implementation marker is missing: $required"
}
foreach ($forbidden in @("std::thread", "get_rendering_device", "storage_buffer_create", "updateView", "maximumCachedBytes =")) {
    Assert-Condition (-not $serviceSource.Contains($forbidden)) "Process service acquired forbidden authority: $forbidden"
}
foreach ($required in @(
    "CesiumAsync::ITaskProcessor",
    "begin_shutdown",
    "wait_for_idle",
    "callbacks_own_shared_state",
    "touches_rendering_device"
)) {
    Assert-Condition ($workerHeader.Contains($required)) "Worker adapter header marker is missing: $required"
}
foreach ($required in @(
    "WorkerThreadPool::get_singleton()",
    "add_native_task",
    "std::shared_ptr<SharedState>",
    "state_->idle.wait",
    "run_inline_fallback"
)) {
    Assert-Condition ($workerSource.Contains($required)) "Worker adapter implementation marker is missing: $required"
}
Assert-Condition (-not $workerSource.Contains("std::thread")) "Worker adapter created a private thread."

Assert-Condition (-not $runtimeHeader.Contains("godot_worker_task_processor.h")) "Runtime header leaked concrete Cesium adapter dependency."
Assert-Condition ($runtimeHeader.Contains("main-thread-only")) "Runtime pointer thread contract is missing."
Assert-Condition ($runtimeSource.Contains("static RuntimeState state")) "Edition process runtime is not singular."
Assert-Condition ($runtimeSource.Contains("state.worker->wait_for_idle()")) "Runtime shutdown does not drain worker tasks."
Assert-Condition ($runtimeSource.Contains("state.process->finish_shutdown()")) "Runtime shutdown does not drain process children."
Assert-Condition ($bootstrap.Contains("initialize_godot_spatial_process_runtime()")) "Edition bootstrap does not initialize production process services."
Assert-Condition ($bootstrap.Contains("shutdown_godot_spatial_process_runtime()")) "Edition bootstrap does not release production process services."

foreach ($required in @(
    "two physical device domains register independently",
    "two worlds share exactly one device budget coordinator",
    "live tileset blocks world removal",
    "failed world removal restores the device budget record",
    "views register explicitly and cannot migrate between worlds",
    "process factory binds two independent contexts to one world and device",
    "process snapshot composes ownership and feature tile state",
    "process snapshot composes device, world and view budget domains once",
    "timing and stable error provenance survive snapshot composition",
    "100 process-device-world lifecycle cycles drain exactly"
)) {
    Assert-Condition ($test.Contains($required)) "Process-services fixture is missing: $required"
}
foreach ($required in @(
    "RenderingServer::get_singleton()",
    "get_rendering_device()",
    "get_world_3d()",
    "get_scenario()",
    "get_space()",
    "get_instance_id()",
    "Camera3D",
    "SubViewport",
    "views_independent_",
    "runInWorkerThread",
    "dispatchMainThreadTasks",
    "routes=res,https",
    "services_->telemetry_snapshot()",
    "telemetry=structured-secret-free"
)) {
    Assert-Condition ($smoke.Contains($required)) "Godot process-services smoke marker is missing: $required"
}
Assert-Condition ($runner.Contains("--gpu-validation")) "Godot process-services smoke omitted Vulkan validation."
Assert-Condition ($runner.Contains("fatal_diagnostics")) "Godot process-services smoke does not fail on fatal diagnostics."
Assert-Condition ($runner.Contains("structured_numeric_enum_secret_free")) "Godot process-services smoke does not report its telemetry contract."

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
try {
    & $CMakeExecutable -S $nativeSource -B $buildRoot -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
    if ($LASTEXITCODE -ne 0) {
        throw "Process-services contract configure failed."
    }

    $graph = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $buildRoot "gdspatial-target-graph.txt") -Encoding utf8) {
        $pair = $line.Split("=", 2)
        if ($pair.Count -eq 2) {
            $graph[$pair[0]] = $pair[1]
        }
    }
    Assert-Condition ($graph["process_services_contract_id"] -eq $manifest.contract_id) "Target graph process identity changed."
    Assert-Condition ($graph["process_services_instances_per_process"] -eq "1") "Target graph process cardinality changed."
    Assert-Condition ($graph["process_services_device_budget_domains"] -eq "one_per_rendering_device") "Target graph device cardinality changed."
    Assert-Condition ($graph["process_services_world_runtime_identity"] -eq "world3d_plus_rendering_device") "Target graph world identity changed."
    Assert-Condition ($graph["process_services_mutation_thread"] -eq "godot_main_thread") "Target graph mutation thread changed."
    Assert-Condition ($graph["process_services_source_routes"] -eq "res,https") "Target graph source routes changed."
    Assert-Condition ($graph["process_services_credit_aggregation"] -eq "one_process_aggregator_over_one_cesium_credit_system") "Target graph credit aggregation changed."
    Assert-Condition ($graph["process_services_telemetry"] -eq "one_process_concurrent_numeric_enum_aggregator") "Target graph telemetry aggregation changed."
    Assert-Condition ($graph["process_services_owns_feature_device_allocations"] -eq "OFF") "Target graph assigned feature allocations to process services."
    Assert-Condition ($graph["process_services_test_target"] -eq "") "Contract-only graph built the real process test."
    Assert-Condition ($graph["process_services_godot_smoke_target"] -eq "") "Contract-only graph built the Godot process smoke."
}
finally {
    if (Test-Path -LiteralPath $runRoot) {
        $resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
        $resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
        if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove unexpected process-services validation directory: $resolvedRunRoot"
        }
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force
    }
}

Write-Host "[gdspatial-process-services-contract] PASS ($checks checks; production process + device + world ownership)"
