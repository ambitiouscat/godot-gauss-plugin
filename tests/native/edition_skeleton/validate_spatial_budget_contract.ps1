[CmdletBinding()]
param([string]$CMakeExecutable = "cmake")

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$manifestPath = Join-Path $repositoryRoot "native\contracts\spatial-core-budget-contract.json"
$headerPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_budget_coordinator.h"
$sourcePath = Join-Path $repositoryRoot "native\src\core\spatial_budget_coordinator.cpp"
$adapterHeaderPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_cesium_budget_adapter.h"
$adapterSourcePath = Join-Path $repositoryRoot "native\src\core\spatial_cesium_budget_adapter.cpp"
$coordinatorTestPath = Join-Path $repositoryRoot "native\tests\spatial_budget_coordinator_test.cpp"
$adapterTestPath = Join-Path $repositoryRoot "native\tests\spatial_cesium_budget_adapter_test.cpp"
$publishedTracePath = Join-Path $repositoryRoot "docs\reviews\evidence\2026-07-22-spatial-core-budget-trace.json"
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\spatial-budget"
$runRoot = Join-Path $artifactParent ([Guid]::NewGuid().ToString("N"))
$buildRoot = Join-Path $runRoot "build"
$tracePath = Join-Path $runRoot "budget-trace.json"
$checks = 0

function Assert-Condition {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) {
        throw $Message
    }
    $script:checks++
}

$manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding utf8 | ConvertFrom-Json
Assert-Condition ($manifest.schema_version -eq "gdspatial-spatial-budget-contract-v1") "Unexpected budget schema."
Assert-Condition ($manifest.contract_id -eq "gdspatial.spatial_core.budget.internal.v1") "Unexpected budget contract."
Assert-Condition ($manifest.status -eq "technical_preview_internal_contract") "Budget contract must remain internal."
Assert-Condition ($manifest.public_classdb_api -eq $false) "Budget contract entered public ClassDB early."
Assert-Condition ((@($manifest.hierarchy) -join ",") -eq "process_request_raw,rendering_device_physical_gpu_staging,world_decoded_transition,view_workspace") "Budget hierarchy changed."
Assert-Condition ((@($manifest.accounting_states) -join ",") -eq "configured,reserved,committed,pending_retirement,peak") "Budget accounting states changed."
Assert-Condition ((@($manifest.cesium_translation.supported_fields) -join ",") -eq "maximumCachedBytes,maximumSimultaneousTileLoads") "Supported Cesium fields changed."
Assert-Condition ($manifest.cesium_translation.selection_and_tile_cpu_lifecycle_owner -eq "cesium_native") "Cesium lost tile lifecycle authority."
Assert-Condition ($manifest.cesium_translation.core_may_evict_required_tile -eq $false) "Core eviction was enabled."
Assert-Condition ($manifest.cesium_translation.core_may_free_feature_allocation_without_owner_retirement -eq $false) "Owner retirement became optional."
Assert-Condition ($manifest.physical_gpu_sharing.identity_contract -eq "gdspatial.spatial_core.cache_identity.internal.v1") "GPU sharing lost the cache identity contract."
Assert-Condition ($manifest.physical_gpu_sharing.charge_scope -eq "once_per_rendering_device_and_identity") "GPU charge scope changed."
Assert-Condition ($manifest.physical_gpu_sharing.worlds_hold_references_only -eq $true) "Worlds started owning duplicate physical pages."
Assert-Condition ((@($manifest.stable_denials) -join ",") -eq "THROTTLED,FEATURE_DENIED,BUDGET_EXCEEDED") "Stable denials changed."
Assert-Condition ((@($manifest.test_targets) -join ",") -eq "gdspatial_budget_coordinator_test,gdspatial_cesium_budget_adapter_test") "Budget test targets changed."
Assert-Condition ($manifest.trace_schema -eq "gdspatial-budget-trace-v1") "Budget trace schema changed."

foreach ($path in @(
    $headerPath,
    $sourcePath,
    $adapterHeaderPath,
    $adapterSourcePath,
    $coordinatorTestPath,
    $adapterTestPath,
    $publishedTracePath
)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Budget artifact is missing: $path"
}

$headerText = Get-Content -LiteralPath $headerPath -Raw -Encoding utf8
$sourceText = Get-Content -LiteralPath $sourcePath -Raw -Encoding utf8
$adapterText = (Get-Content -LiteralPath $adapterHeaderPath -Raw -Encoding utf8) +
    (Get-Content -LiteralPath $adapterSourcePath -Raw -Encoding utf8)
$coordinatorTestText = Get-Content -LiteralPath $coordinatorTestPath -Raw -Encoding utf8
$adapterTestText = Get-Content -LiteralPath $adapterTestPath -Raw -Encoding utf8
foreach ($required in @(
    "SpatialBudgetConfig",
    "SpatialBudgetRequest",
    "pending_retirement",
    "register_world",
    "register_view",
    "begin_load",
    "begin_retire"
)) {
    Assert-Condition ($headerText.Contains($required)) "Budget header marker is missing: $required"
}
foreach ($required in @(
    "spatial_raw_byte_budget_snapshot",
    "try_reserve",
    "gpu_allocations",
    "allocation->second.active_references",
    "allocation->second.pending_references",
    "SpatialBudgetResult::feature_denied",
    "SpatialBudgetResult::budget_exceeded"
)) {
    Assert-Condition ($sourceText.Contains($required)) "Budget implementation marker is missing: $required"
}
foreach ($required in @(
    "options.maximumCachedBytes",
    "options.maximumSimultaneousTileLoads",
    "mutates_selection_authority",
    "exposes_core_eviction"
)) {
    Assert-Condition ($adapterText.Contains($required)) "Cesium budget adapter marker is missing: $required"
}
foreach ($required in @(
    "third load throttled",
    "optional feature denied stably",
    "root content budget failure is stable",
    "physical GPU pending retirement remains charged",
    "physical page waits for every retirement completion",
    "two worlds and views coexist",
    "counters reconcile to zero"
)) {
    Assert-Condition ($coordinatorTestText.Contains($required)) "Budget coordinator fixture is missing: $required"
}
foreach ($required in @(
    "std::is_same_v",
    "exact upstream option fields",
    "selection authority unchanged",
    "no Core tile eviction path",
    "unrelated Cesium selection options unchanged"
)) {
    Assert-Condition ($adapterTestText.Contains($required)) "Cesium adapter fixture is missing: $required"
}
foreach ($forbidden in @("evictTile", "unloadTile", "freeTile", "destroyTile")) {
    Assert-Condition (-not $sourceText.Contains($forbidden)) "Budget coordinator acquired Cesium tile eviction authority: $forbidden"
    Assert-Condition (-not $adapterText.Contains($forbidden)) "Cesium adapter acquired tile eviction authority: $forbidden"
}

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
try {
    & $CMakeExecutable -S $nativeSource -B $buildRoot -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
    if ($LASTEXITCODE -ne 0) {
        throw "Spatial budget contract configure failed."
    }

    $graph = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $buildRoot "gdspatial-target-graph.txt") -Encoding utf8) {
        $pair = $line.Split("=", 2)
        if ($pair.Count -eq 2) {
            $graph[$pair[0]] = $pair[1]
        }
    }
    Assert-Condition ($graph["budget_contract_id"] -eq $manifest.contract_id) "Target graph budget identity changed."
    Assert-Condition ($graph["budget_hierarchy"] -eq (@($manifest.hierarchy) -join ",")) "Target graph budget hierarchy changed."
    Assert-Condition ($graph["budget_accounting_states"] -eq (@($manifest.accounting_states) -join ",")) "Target graph accounting states changed."
    Assert-Condition ($graph["budget_cesium_option_fields"] -eq (@($manifest.cesium_translation.supported_fields) -join ",")) "Target graph Cesium fields changed."
    Assert-Condition ($graph["budget_cesium_tile_lifecycle_owner"] -eq "cesium_native") "Target graph Cesium ownership changed."
    Assert-Condition ($graph["budget_core_eviction"] -eq "OFF") "Target graph enabled Core eviction."
    Assert-Condition ($graph["budget_gpu_charge_scope"] -eq "once_per_rendering_device_and_identity") "Target graph GPU charge scope changed."
    Assert-Condition ($graph["budget_stable_denials"] -eq "THROTTLED,FEATURE_DENIED,BUDGET_EXCEEDED") "Target graph stable denials changed."
    Assert-Condition ($graph["budget_trace_schema"] -eq $manifest.trace_schema) "Target graph trace schema changed."
    Assert-Condition ($graph["budget_coordinator_test_target"] -eq "gdspatial_budget_coordinator_test") "Target graph omitted coordinator test."
    Assert-Condition ($graph["budget_cesium_adapter_test_target"] -eq "") "Contract-only graph built the real Cesium adapter test."

    & $CMakeExecutable --build $buildRoot --target $manifest.test_targets[0]
    if ($LASTEXITCODE -ne 0) {
        throw "Spatial budget coordinator build failed."
    }
    $testExecutable = Join-Path $buildRoot "$($manifest.test_targets[0]).exe"
    Assert-Condition (Test-Path -LiteralPath $testExecutable -PathType Leaf) "Budget coordinator executable is missing."
    & $testExecutable $tracePath
    if ($LASTEXITCODE -ne 0) {
        throw "Spatial budget coordinator executable failed."
    }
    Assert-Condition (Test-Path -LiteralPath $tracePath -PathType Leaf) "Budget trace was not published."

    $trace = Get-Content -LiteralPath $tracePath -Raw -Encoding utf8 | ConvertFrom-Json
    $publishedTrace = Get-Content -LiteralPath $publishedTracePath -Raw -Encoding utf8 | ConvertFrom-Json
    Assert-Condition (
        ($trace | ConvertTo-Json -Depth 10 -Compress) -ceq
        ($publishedTrace | ConvertTo-Json -Depth 10 -Compress)
    ) "Published budget trace differs from the executable trace."
    Assert-Condition ($trace.schema_version -eq $manifest.trace_schema) "Unexpected budget trace schema."
    Assert-Condition ($trace.result -eq "PASS") "Budget trace did not pass."
    Assert-Condition (@($trace.worlds).Count -eq 2) "Budget trace does not contain two worlds."
    Assert-Condition (@($trace.tilesets).Count -eq 2) "Budget trace does not contain two tilesets."
    Assert-Condition (@($trace.views).Count -eq 2) "Budget trace does not contain two views."
    Assert-Condition ([long]$trace.process_raw.logical_consumers -eq 2) "Raw trace consumer count changed."
    Assert-Condition ([long]$trace.process_raw.physical_charges -eq 1) "Raw bytes were charged more than once."
    Assert-Condition ([long]$trace.process_raw.charged_bytes -eq 64) "Raw byte charge changed."
    Assert-Condition ([long]$trace.process_raw.limit_bytes -eq 1073741824) "Process raw parent limit changed."
    Assert-Condition ([long]$trace.process_raw.observed_peak_bytes -eq 64) "Process raw peak was not charged once."
    Assert-Condition ([long]$trace.shared_gpu_page.world_references -eq 2) "Shared GPU references changed."
    Assert-Condition ([long]$trace.shared_gpu_page.physical_charges -eq 1) "GPU page was charged more than once."
    Assert-Condition ([long]$trace.shared_gpu_page.charged_bytes -eq 400) "Shared GPU page byte count changed."
    Assert-Condition ([long]$trace.shared_snapshot.physical_gpu_committed -eq 400) "Shared GPU committed bytes changed."
    Assert-Condition ([long]$trace.shared_snapshot.physical_gpu_peak -eq 400) "Shared GPU peak was charged more than once."
    Assert-Condition ([long]$trace.shared_snapshot.world_decoded_committed -eq 220) "World decoded aggregate changed."
    Assert-Condition ([long]$trace.shared_snapshot.world_transition_committed -eq 70) "World transition aggregate changed."
    Assert-Condition ([long]$trace.shared_snapshot.view_workspace_committed -eq 110) "View workspace aggregate changed."
    Assert-Condition ([long]$trace.shared_snapshot.active_tickets -eq 9) "Shared snapshot ticket count changed."
    Assert-Condition ([long]$trace.shared_snapshot.shared_gpu_allocations -eq 1) "Shared GPU allocation count changed."
    Assert-Condition (@($trace.world_snapshots).Count -eq 2) "Per-world quota snapshots are missing."
    Assert-Condition ([long]$trace.world_snapshots[0].decoded_committed -eq 100) "World 10 decoded quota changed."
    Assert-Condition ([long]$trace.world_snapshots[1].decoded_committed -eq 120) "World 20 decoded quota changed."
    Assert-Condition (@($trace.view_snapshots).Count -eq 2) "Per-view workspace snapshots are missing."
    Assert-Condition ([long]$trace.view_snapshots[0].workspace_committed -eq 50) "View 101 workspace changed."
    Assert-Condition ([long]$trace.view_snapshots[1].workspace_committed -eq 60) "View 201 workspace changed."
    Assert-Condition ((@($trace.denials) -join ",") -eq "THROTTLED,FEATURE_DENIED,BUDGET_EXCEEDED") "Trace denials changed."
    Assert-Condition ([long]$trace.pending_retirement.physical_gpu_bytes -eq 400) "Pending GPU bytes were released too early."
    Assert-Condition ([long]$trace.pending_retirement.physical_gpu_committed -eq 0) "Pending GPU bytes remained committed."
    foreach ($property in @(
        "process_raw_inflight",
        "physical_gpu_used",
        "staging_used",
        "world_decoded_used",
        "world_transition_used",
        "view_workspace_used",
        "registered_worlds",
        "registered_views",
        "active_tickets",
        "active_loads"
    )) {
        Assert-Condition ([long]$trace.final.$property -eq 0) "Final budget counter did not reconcile: $property"
    }
}
finally {
    if (Test-Path -LiteralPath $runRoot) {
        $resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
        $resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
        if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove unexpected spatial-budget validation directory: $resolvedRunRoot"
        }
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force
    }
}

Write-Host "[gdspatial-budget-contract] PASS ($checks checks; hierarchy; Cesium ownership; shared physical charge; exact zero)"
