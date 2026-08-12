[CmdletBinding()]
param([string]$CMakeExecutable = "cmake")

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$manifestPath = Join-Path $repositoryRoot "native\contracts\spatial-core-tileset-instance-contract.json"
$headerPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_tileset_instance.h"
$sourcePath = Join-Path $repositoryRoot "native\src\core\spatial_tileset_instance.cpp"
$compositePath = Join-Path $repositoryRoot "native\src\core\spatial_composite_prepare_renderer_resources.cpp"
$testPath = Join-Path $repositoryRoot "native\tests\spatial_tileset_instance_test.cpp"
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\spatial-tileset-instance"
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
Assert-Condition ($manifest.schema_version -eq "gdspatial-spatial-tileset-instance-contract-v1") "Unexpected tileset instance schema."
Assert-Condition ($manifest.contract_id -eq "gdspatial.core.spatial_tileset_instance.internal.v1") "Unexpected tileset instance identity."
Assert-Condition ($manifest.status -eq "technical_preview_internal_contract") "Tileset instance must remain internal technical preview."
Assert-Condition ($manifest.public_classdb_api -eq $false) "Tileset instance entered ClassDB before the ABI gate."
Assert-Condition ($manifest.load_entry -eq "explicit_request_load_only") "Tileset instance is no longer explicitly loaded."
Assert-Condition ((@($manifest.accepted_root_schemes) -join ",") -eq "res,https") "Accepted root schemes changed."
Assert-Condition ((@($manifest.injected_process_services) -join ",") -eq "async_system,asset_accessor,credit_system,credit_bridge") "Injected process services changed."
Assert-Condition ([int]$manifest.cardinality.cesium_tileset_per_instance -eq 1) "Cesium Tileset cardinality changed."
Assert-Condition ([int]$manifest.cardinality.composite_prepare_owner_per_instance -eq 1) "Composite owner cardinality changed."
Assert-Condition ($manifest.authority.process_services_owned_by_instance -eq $false) "Instance acquired process-service ownership."
Assert-Condition ($manifest.authority.refinement_algorithm_owned_by_core -eq $false) "Core acquired a second refinement algorithm."
Assert-Condition ($manifest.authority.decoded_tile_lru_owned_by_core -eq $false) "Core acquired a second decoded-tile LRU."
Assert-Condition ($manifest.authority.cesium_async_destruction_precedes_owner_release -eq $true) "Owner release can precede Cesium destruction."
Assert-Condition ($manifest.feature_policy.missing_feature -eq "fail_closed") "Missing feature policy changed."
Assert-Condition ($manifest.feature_policy.raster_overlays -eq "deferred") "Raster policy changed."
Assert-Condition ($manifest.test_target -eq "gdspatial_tileset_instance_test") "Tileset instance test target changed."

foreach ($path in @($headerPath, $sourcePath, $compositePath, $testPath)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Tileset instance artifact is missing: $path"
}

$headerText = Get-Content -LiteralPath $headerPath -Raw -Encoding utf8
$sourceText = Get-Content -LiteralPath $sourcePath -Raw -Encoding utf8
$compositeText = Get-Content -LiteralPath $compositePath -Raw -Encoding utf8
$testText = Get-Content -LiteralPath $testPath -Raw -Encoding utf8
foreach ($required in @(
    "request_load",
    "pump_main_thread",
    "begin_unload",
    "owns_exactly_one_cesium_tileset",
    "owns_decoded_tile_lru",
    "missing_feature_fails_closed"
)) {
    Assert-Condition ($headerText.Contains($required)) "Tileset instance header marker is missing: $required"
}
foreach ($required in @(
    "std::make_unique<Cesium3DTilesSelection::Tileset>",
    "getRootTileAvailableEvent",
    "getAsyncDestructionCompleteEvent",
    "waitInMainThread",
    "work_ledger_.begin_shutdown",
    "options.enableLodTransitionPeriod = false",
    "ownership_registry_.remove",
    "register_tileset_source",
    "unregister_tileset_source"
)) {
    Assert-Condition ($sourceText.Contains($required)) "Tileset instance implementation marker is missing: $required"
}
foreach ($required in @(
    "TileLoadResultState::Failed",
    "missing_feature_failures_",
    "pRenderResources"
)) {
    Assert-Condition ($compositeText.Contains($required)) "Composite fail-closed marker is missing: $required"
}
foreach ($required in @(
    "construction does not request source bytes",
    "second live load cannot create a duplicate owner",
    "100 real Cesium create/pause/resume/destroy cycles pass",
    "no render-ready signal is fabricated without a feature owner"
)) {
    Assert-Condition ($testText.Contains($required)) "Tileset instance fixture is missing: $required"
}
foreach ($forbidden in @("updateView(", "loadTiles(", "evictTile(", "unloadTile(")) {
    Assert-Condition (-not $sourceText.Contains($forbidden)) "Instance acquired unreviewed view/cache authority: $forbidden"
}

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
try {
    & $CMakeExecutable -S $nativeSource -B $buildRoot -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
    if ($LASTEXITCODE -ne 0) {
        throw "Tileset instance contract configure failed."
    }

    $graph = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $buildRoot "gdspatial-target-graph.txt") -Encoding utf8) {
        $pair = $line.Split("=", 2)
        if ($pair.Count -eq 2) {
            $graph[$pair[0]] = $pair[1]
        }
    }
    Assert-Condition ($graph["tileset_instance_id"] -eq $manifest.contract_id) "Target graph tileset identity changed."
    Assert-Condition ($graph["tileset_instance_explicit_load_only"] -eq "ON") "Target graph enabled eager load."
    Assert-Condition ($graph["tileset_instance_root_schemes"] -eq "res,https") "Target graph source schemes changed."
    Assert-Condition ($graph["tileset_instance_process_services"] -eq "injected_async_system,asset_accessor,credit_system,credit_bridge") "Target graph process service ownership changed."
    Assert-Condition ($graph["tileset_instance_cesium_owner_count"] -eq "1") "Target graph Cesium owner cardinality changed."
    Assert-Condition ($graph["tileset_instance_composite_owner_count"] -eq "1") "Target graph composite owner cardinality changed."
    Assert-Condition ($graph["tileset_instance_public_classdb_api"] -eq "OFF") "Target graph exposed public ClassDB early."
    Assert-Condition ($graph["tileset_instance_missing_feature"] -eq "FAIL_CLOSED") "Target graph feature fallback changed."
    Assert-Condition ($graph["tileset_instance_test_target"] -eq "") "Contract-only graph built a real Cesium runtime test."
}
finally {
    if (Test-Path -LiteralPath $runRoot) {
        $resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
        $resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
        if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove unexpected tileset validation directory: $resolvedRunRoot"
        }
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force
    }
}

Write-Host "[gdspatial-tileset-instance-contract] PASS ($checks checks; explicit load; one Cesium owner; reverse destruction)"
