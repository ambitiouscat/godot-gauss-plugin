[CmdletBinding()]
param(
    [switch]$RunSmoke,
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$EvidencePath = ""
)

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$contractPath = Join-Path $repositoryRoot "native\contracts\spatial-core-selection-trace-contract.json"
$capabilityPath = Join-Path $repositoryRoot "native\contracts\spatial-streaming-core-capability.json"
$sourcePath = Join-Path $repositoryRoot "native\tests\godot_selection_trace_smoke.cpp"
$cmakePath = Join-Path $repositoryRoot "native\CMakeLists.txt"
$runnerPath = Join-Path $repositoryRoot "tests\native\edition_skeleton\run_spatial_core_selection_trace.ps1"
$serverPath = Join-Path $repositoryRoot "tests\native\edition_skeleton\http_loopback_fixture_server.ps1"
$checks = 0

function Assert-Condition {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) {
        throw $Message
    }
    $script:checks++
}

foreach ($path in @($contractPath, $capabilityPath, $sourcePath, $cmakePath, $runnerPath, $serverPath)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Selection-trace artifact is missing: $path"
}

$contract = Get-Content -LiteralPath $contractPath -Raw -Encoding utf8 | ConvertFrom-Json
$capability = Get-Content -LiteralPath $capabilityPath -Raw -Encoding utf8 | ConvertFrom-Json
$source = Get-Content -LiteralPath $sourcePath -Raw -Encoding utf8
$cmake = Get-Content -LiteralPath $cmakePath -Raw -Encoding utf8
$runner = Get-Content -LiteralPath $runnerPath -Raw -Encoding utf8
$server = Get-Content -LiteralPath $serverPath -Raw -Encoding utf8

Assert-Condition ($contract.schema_version -eq "gdspatial-spatial-core-selection-trace-contract-v1") "Unexpected selection-trace contract schema."
Assert-Condition ($contract.contract_id -eq "gdspatial.core.selection_trace.internal.v1") "Unexpected selection-trace identity."
Assert-Condition ($contract.status -eq "technical_preview_internal_contract") "Selection trace escaped technical-preview scope."
Assert-Condition ($contract.change_id -eq "add-spatial-streaming-core" -and $contract.task -eq "2.7") "Selection trace is linked to the wrong task."
Assert-Condition ($contract.public_classdb_api -eq $false -and $contract.production_registration -eq $false) "Selection trace opened a production API."
Assert-Condition ($contract.selection_authority -eq "Cesium3DTilesSelection::Tileset::updateViewGroupOffline") "Cesium selection authority changed."
Assert-Condition ($contract.content_registry_initialization -eq "Cesium3DTilesContent::registerAllTileContentTypes") "Cesium content registry initialization changed."
Assert-Condition ((@($contract.transports) -join ",") -eq "res,https") "Selection trace transport set changed."
Assert-Condition ((@($contract.positive_traces_per_transport.explicit_add) -join ",") -eq "detail.glb,parent.b3dm") "ADD selected set changed."
Assert-Condition ((@($contract.positive_traces_per_transport.explicit_replace) -join ",") -eq "left.glb,right.glb") "REPLACE selected set changed."
Assert-Condition ((@($contract.positive_traces_per_transport.nested_external_tileset) -join ",") -eq "leaf.glb") "External selected set changed."
$deferred = @($contract.deferred_rejections_per_transport)
Assert-Condition (($deferred -join ",") -eq "implicit_tiling,multiple_contents,structural_metadata,i3dm,pnts,cmpt,raster_overlays,temporal_lod_transition") "Deferred selection-trace inventory changed."
Assert-Condition ($contract.profile_admission.https_fixture_bytes_are_admitted_under_virtual_res_identity -eq $true) "HTTPS semantic admission bridge is undocumented."
Assert-Condition ($contract.profile_admission.transport_byte_parity_required -eq $true) "Transport byte parity became optional."
Assert-Condition ($contract.renderer_conformance_adapter.kind -eq "test_only_renderer_neutral") "Renderer adapter scope changed."
Assert-Condition ($contract.renderer_conformance_adapter.gpu_resources_created -eq $false) "Selection smoke started creating GPU resources."
Assert-Condition ($contract.renderer_conformance_adapter.feature_payload_support_claimed -eq $false) "Selection smoke claimed feature support."
Assert-Condition ([int]$contract.renderer_conformance_adapter.raster_overlay_calls_expected -eq 0) "Raster overlays entered the Required trace."
Assert-Condition ([int]$contract.renderer_conformance_adapter.allocations_after_tileset_destruction_expected -eq 0) "Teardown allocation expectation changed."
Assert-Condition ($contract.target -eq "gdspatial_selection_trace_smoke") "Selection smoke target changed."
Assert-Condition ($contract.runner -eq "tests/native/edition_skeleton/run_spatial_core_selection_trace.ps1") "Selection runner changed."
Assert-Condition ($contract.validation_basis -eq "static_contract_and_explicit_opt_in_runtime_smoke") "Selection validation basis changed."

Assert-Condition ($capability.selection_trace.id -eq $contract.contract_id) "Core capability references a different selection trace."
Assert-Condition ($capability.selection_trace.manifest -eq "native/contracts/spatial-core-selection-trace-contract.json") "Core capability omitted the selection contract."
Assert-Condition ($capability.selection_trace.selection_authority -eq $contract.selection_authority) "Core capability selection authority differs."
Assert-Condition ([int]$capability.selection_trace.positive_traces -eq 6 -and [int]$capability.selection_trace.deferred_rejections -eq 16) "Core capability trace cardinality changed."
Assert-Condition ($capability.selection_trace.production_registration -eq $false -and $capability.selection_trace.public_classdb_api -eq $false) "Core capability opened the test trace as product API."
Assert-Condition ($capability.acceptance.real_cesium_selected_set_trace_over_res_https -eq $true) "Core capability did not record the passing trace."
Assert-Condition ($capability.acceptance.decision -eq "BLOCKED_DOWNSTREAM_ADAPTER_ENTRY" -and $capability.acceptance.core_exit_criteria_passed -eq $false -and $capability.acceptance.downstream_feature_adapters_authorized -eq $false) "Selection trace incorrectly opened downstream entry."

Assert-Condition ($source.Contains("Cesium3DTilesContent::registerAllTileContentTypes()")) "Smoke does not initialize Cesium content converters."
Assert-Condition ($source.Contains("updateViewGroupOffline")) "Smoke does not call real Cesium selection."
Assert-Condition ($source.Contains("make_godot_res_asset_accessor") -and $source.Contains("make_godot_http_asset_accessor") -and $source.Contains("SpatialAssetAccessorRouter")) "Smoke bypasses the production-internal transport router."
Assert-Condition ($source.Contains("CoreTilesetProfileAdmission") -and $source.Contains("deferred != 8")) "Smoke omitted profile admission or exact Deferred count."
Assert-Condition ($source.Contains("allocations.load") -and $source.Contains("raster_calls")) "Smoke omitted renderer-neutral teardown counters."
Assert-Condition (-not $source.Contains("RenderingDevice") -and -not $source.Contains("ClassDB::bind_method")) "Smoke entered GPU or public method binding."
Assert-Condition ($cmake.Contains("if(GDSPATIAL_BUILD_SKELETON_TESTS)") -and $cmake.Contains("gdspatial_selection_trace_smoke") -and $cmake.Contains("Cesium3DTilesContent")) "CMake omitted the skeleton-only selection target or content registry link."
Assert-Condition ($runner.Contains("New-TriangleGlb") -and $runner.Contains("New-B3dm") -and $runner.Contains("fatalDiagnostics") -and $runner.Contains("fixture_byte_parity")) "Selection runner omitted generated payloads or fail-closed evidence."
Assert-Condition ($server.Contains('StartsWith("/selection/"') -and $server.Contains("SelectionFixtureDirectory") -and $server.Contains("GetFullPath")) "HTTPS fixture server omitted contained selection fixture routing."

$productionFiles = Get-ChildItem -LiteralPath (Join-Path $repositoryRoot "native\src") -File -Recurse
foreach ($file in $productionFiles) {
    $text = Get-Content -LiteralPath $file.FullName -Raw -Encoding utf8
    Assert-Condition (-not $text.Contains("GodotSelectionTraceSmoke")) "Test-only selection class leaked into production source: $($file.FullName)"
}

if ($RunSmoke) {
    $arguments = @{}
    if (-not [string]::IsNullOrWhiteSpace($GodotExecutable)) { $arguments["GodotExecutable"] = $GodotExecutable }
    if (-not [string]::IsNullOrWhiteSpace($BuildDirectory)) { $arguments["BuildDirectory"] = $BuildDirectory }
    & $runnerPath @arguments
    $checks++
}

Write-Host "[gdspatial-selection-trace-contract] PASS ($checks checks; real Cesium selected sets remain test-only and fail-closed)"
