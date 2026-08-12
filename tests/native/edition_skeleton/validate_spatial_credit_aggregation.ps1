[CmdletBinding()]
param([string]$CMakeExecutable = "cmake")

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$manifestPath = Join-Path $repositoryRoot "native\contracts\spatial-core-credit-aggregation-contract.json"
$headerPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_credit_aggregator.h"
$sourcePath = Join-Path $repositoryRoot "native\src\core\spatial_credit_aggregator.cpp"
$testPath = Join-Path $repositoryRoot "native\tests\spatial_credit_aggregator_test.cpp"
$bridgeHeaderPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_cesium_credit_bridge.h"
$bridgeSourcePath = Join-Path $repositoryRoot "native\src\core\spatial_cesium_credit_bridge.cpp"
$bridgeTestPath = Join-Path $repositoryRoot "native\tests\spatial_cesium_credit_bridge_test.cpp"
$processSourcePath = Join-Path $repositoryRoot "native\src\core\spatial_process_services.cpp"
$tilesetSourcePath = Join-Path $repositoryRoot "native\src\core\spatial_tileset_instance.cpp"
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\spatial-credit-aggregation-contract"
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
Assert-Condition ($manifest.schema_version -eq "gdspatial-spatial-credit-aggregation-contract-v1") "Unexpected credit aggregation schema."
Assert-Condition ($manifest.contract_id -eq "gdspatial.core.credit_aggregation.internal.v1") "Unexpected credit aggregation identity."
Assert-Condition ($manifest.status -eq "technical_preview_internal_contract") "Credit aggregation must remain internal technical preview."
Assert-Condition ($manifest.public_classdb_api -eq $false) "Credit aggregation entered public ClassDB."
Assert-Condition ($manifest.scope -eq "process") "Credit aggregation left process scope."
Assert-Condition ($manifest.mutation_thread -eq "godot_main_thread") "Credit mutation thread changed."
Assert-Condition ($manifest.identity.field -eq "exact_utf8_attribution_markup") "Credit identity changed."
Assert-Condition ($manifest.identity.show_on_screen_merge -eq "logical_or") "Credit display merge changed."
Assert-Condition ($manifest.identity.markup_execution_allowed -eq $false) "Credit markup execution was enabled."
Assert-Condition ([long]$manifest.limits.max_markup_bytes -eq 65536) "Credit markup limit changed."
Assert-Condition ([long]$manifest.limits.max_credits_per_owner -eq 1024) "Per-owner credit limit changed."
Assert-Condition ([long]$manifest.limits.max_registered_owners -eq 65536) "Credit owner limit changed."
Assert-Condition ([long]$manifest.limits.max_total_owner_credit_references -eq 262144) "Credit reference limit changed."
Assert-Condition ([long]$manifest.limits.max_pending_events -eq 262144) "Credit event limit changed."
Assert-Condition ($manifest.lifecycle.owner_kind -eq "tileset") "Credit owner kind changed."
Assert-Condition ($manifest.lifecycle.replace_owner_set_atomic -eq $true) "Owner-set replacement ceased to be atomic."
Assert-Condition ($manifest.lifecycle.shared_credit_survives_until_final_owner_removal -eq $true) "Shared-credit lifetime changed."
Assert-Condition ((@($manifest.lifecycle.events) -join ",") -eq "added,updated,removed") "Credit event inventory changed."
Assert-Condition ($manifest.lifecycle.shutdown_order -eq "tileset_sources_before_process_aggregator") "Credit teardown order changed."
Assert-Condition ([long]$manifest.cesium_bridge.credit_system_instances_per_process -eq 1) "CreditSystem cardinality changed."
Assert-Condition ($manifest.cesium_bridge.source_binding -eq "explicit_tileset_owner_to_CreditSource") "CreditSource binding became implicit."
Assert-Condition ($manifest.cesium_bridge.snapshot_filtering -eq "None") "Cesium snapshot filtering changed."
Assert-Condition ($manifest.cesium_bridge.upstream_reference_mutation -eq $false) "Bridge acquired upstream reference authority."
Assert-Condition ($manifest.cesium_bridge.unbound_active_credits_exposed_in_telemetry -eq $true) "Unbound-credit telemetry was removed."
Assert-Condition ($manifest.test_target -eq "gdspatial_credit_aggregator_test") "Credit test target changed."
Assert-Condition ($manifest.cesium_bridge_test_target -eq "gdspatial_cesium_credit_bridge_test") "Cesium bridge target changed."

foreach ($path in @(
    $headerPath, $sourcePath, $testPath,
    $bridgeHeaderPath, $bridgeSourcePath, $bridgeTestPath,
    $processSourcePath, $tilesetSourcePath
)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Credit artifact is missing: $path"
}
$header = Get-Content -LiteralPath $headerPath -Raw -Encoding utf8
$source = Get-Content -LiteralPath $sourcePath -Raw -Encoding utf8
$test = Get-Content -LiteralPath $testPath -Raw -Encoding utf8
$bridgeHeader = Get-Content -LiteralPath $bridgeHeaderPath -Raw -Encoding utf8
$bridgeSource = Get-Content -LiteralPath $bridgeSourcePath -Raw -Encoding utf8
$bridgeTest = Get-Content -LiteralPath $bridgeTestPath -Raw -Encoding utf8
$processSource = Get-Content -LiteralPath $processSourcePath -Raw -Encoding utf8
$tilesetSource = Get-Content -LiteralPath $tilesetSourcePath -Raw -Encoding utf8

foreach ($required in @(
    "SpatialCreditContribution", "SpatialCreditOwnerSet", "SpatialCreditEntry",
    "SpatialCreditEvent", "replace_owner_credits", "replace_owner_sets",
    "remove_owner", "consume_events", "begin_shutdown", "finish_shutdown",
    "markup_execution_allowed", "shared_credit_survives_until_final_owner_removal"
)) {
    Assert-Condition ($header.Contains($required)) "Credit header marker is missing: $required"
}
foreach ($required in @(
    "valid_utf8", "exact_utf8_attribution_markup", "AggregateCredit",
    "changed_credit_count", "duplicate_credit", "SpatialCreditEventKind::updated",
    "GDSPATIAL_CREDIT_MAX_PENDING_EVENTS", "owner_sets.empty()"
)) {
    Assert-Condition ($source.Contains($required)) "Credit implementation marker is missing: $required"
}
foreach ($forbidden in @(
    "CesiumUtility", "godot::", "Node3D", "RenderingDevice", "SceneTree",
    "std::thread", "std::mutex", "RichTextLabel", "parse_bbcode"
)) {
    Assert-Condition (-not $source.Contains($forbidden)) "Neutral credit aggregator acquired forbidden authority: $forbidden"
}
foreach ($required in @(
    "shared credit remains exposed for the surviving tileset",
    "first owner unload never emits shared-credit removal",
    "final owner unload emits the shared-credit removal event",
    "bridge refresh does not remove or add upstream references",
    "source from a second CreditSystem fails closed"
)) {
    Assert-Condition ($bridgeTest.Contains($required)) "Cesium credit fixture is missing: $required"
}
foreach ($required in @(
    "CreditFilteringMode::None", "getCreditSource", "getHtml",
    "shouldBeShownOnScreen", "last_unbound_active_credits"
)) {
    Assert-Condition ($bridgeSource.Contains($required)) "Cesium credit bridge marker is missing: $required"
}
foreach ($forbidden in @("addCreditReference", "removeCreditReference", "createCredit(")) {
    Assert-Condition (-not $bridgeSource.Contains($forbidden)) "Cesium bridge mutated upstream credit references: $forbidden"
}
Assert-Condition ($bridgeHeader.Contains("mutates_upstream_references")) "Cesium bridge authority declaration is missing."
Assert-Condition ($processSource.Contains("credit_aggregator_.begin_shutdown()")) "Process shutdown does not close credit admission."
Assert-Condition ($processSource.Contains("credit_aggregator_.finish_shutdown()")) "Process shutdown does not drain credits."
Assert-Condition ($tilesetSource.Contains("register_tileset_source")) "Tileset does not register its CreditSource."
Assert-Condition ($tilesetSource.Contains("unregister_tileset_source")) "Tileset does not unregister before source destruction."

foreach ($required in @(
    "shared credit emits update rather than removal while one owner remains",
    "shared credit disappears only after its final owner leaves",
    "multi-owner replacement commits as one generation",
    "invalid UTF-8 and embedded NUL markup fail closed",
    "owner-first reverse teardown reaches exact zero"
)) {
    Assert-Condition ($test.Contains($required)) "Neutral credit fixture is missing: $required"
}

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
try {
    & $CMakeExecutable -S $nativeSource -B $buildRoot -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
    if ($LASTEXITCODE -ne 0) {
        throw "Credit aggregation contract configure failed."
    }

    $graph = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $buildRoot "gdspatial-target-graph.txt") -Encoding utf8) {
        $pair = $line.Split("=", 2)
        if ($pair.Count -eq 2) {
            $graph[$pair[0]] = $pair[1]
        }
    }
    Assert-Condition ($graph["credit_aggregation_id"] -eq $manifest.contract_id) "Target graph credit identity changed."
    Assert-Condition ($graph["credit_aggregation_scope"] -eq "process") "Target graph credit scope changed."
    Assert-Condition ($graph["credit_aggregation_identity"] -eq "exact_utf8_attribution_markup") "Target graph identity field changed."
    Assert-Condition ($graph["credit_aggregation_show_on_screen_merge"] -eq "logical_or") "Target graph display merge changed."
    Assert-Condition ($graph["credit_aggregation_markup_execution"] -eq "OFF") "Target graph enabled markup execution."
    Assert-Condition ($graph["credit_aggregation_owner_kind"] -eq "tileset") "Target graph credit owner changed."
    Assert-Condition ($graph["credit_aggregation_atomic_owner_replace"] -eq "ON") "Target graph disabled atomic replacement."
    Assert-Condition ($graph["credit_aggregation_shared_survival"] -eq "until_final_owner_removal") "Target graph shared lifetime changed."
    Assert-Condition ($graph["credit_aggregation_cesium_systems_per_process"] -eq "1") "Target graph CreditSystem cardinality changed."
    Assert-Condition ($graph["credit_aggregation_upstream_reference_mutation"] -eq "OFF") "Target graph enabled upstream reference mutation."
    Assert-Condition ($graph["credit_aggregation_max_markup_bytes"] -eq "65536") "Target graph markup limit changed."
    Assert-Condition ($graph["credit_aggregation_max_credits_per_owner"] -eq "1024") "Target graph per-owner limit changed."
    Assert-Condition ($graph["credit_aggregation_max_registered_owners"] -eq "65536") "Target graph owner limit changed."
    Assert-Condition ($graph["credit_aggregation_max_total_references"] -eq "262144") "Target graph reference limit changed."
    Assert-Condition ($graph["credit_aggregation_max_pending_events"] -eq "262144") "Target graph event limit changed."
    Assert-Condition ($graph["credit_aggregation_test_target"] -eq "gdspatial_credit_aggregator_test") "Contract-only graph omitted neutral credit test."
    Assert-Condition ($graph["credit_aggregation_cesium_bridge_test_target"] -eq "") "Contract-only graph built the Cesium bridge."

    & $CMakeExecutable --build $buildRoot --target gdspatial_credit_aggregator_test
    if ($LASTEXITCODE -ne 0) {
        throw "Credit aggregation contract test build failed."
    }
    & ctest --test-dir $buildRoot -R "^gdspatial_credit_aggregator$" --output-on-failure
    if ($LASTEXITCODE -ne 0) {
        throw "Credit aggregation contract test failed."
    }
}
finally {
    if (Test-Path -LiteralPath $runRoot) {
        $resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
        $resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
        if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove unexpected credit validation directory: $resolvedRunRoot"
        }
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force
    }
}

Write-Host "[gdspatial-credit-aggregation-contract] PASS ($checks checks; process scope, shared lifetime, Cesium authority preserved)"
