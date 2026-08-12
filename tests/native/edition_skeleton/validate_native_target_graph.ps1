[CmdletBinding()]
param(
    [string]$CMakeExecutable = "cmake"
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\native-target-graph"
$runRoot = Join-Path $artifactParent ([Guid]::NewGuid().ToString("N"))

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null

function Invoke-Configure {
    param(
        [string]$Name,
        [string[]]$Arguments,
        [bool]$ShouldPass,
        [string[]]$ExpectedText
    )

    $buildDirectory = Join-Path $runRoot $Name
    $previousErrorActionPreference = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $output = & $CMakeExecutable -S $nativeSource -B $buildDirectory -G Ninja @Arguments 2>&1
        $exitCode = $LASTEXITCODE
    }
    finally {
        $ErrorActionPreference = $previousErrorActionPreference
    }
    $joinedOutput = $output -join "`n"

    if ($ShouldPass -and $exitCode -ne 0) {
        throw "Configure '$Name' failed unexpectedly:`n$joinedOutput"
    }
    if (-not $ShouldPass -and $exitCode -eq 0) {
        throw "Configure '$Name' passed but was expected to fail."
    }

    foreach ($text in $ExpectedText) {
        if (-not $joinedOutput.Contains($text)) {
            throw "Configure '$Name' did not contain expected text '$text'.`n$joinedOutput"
        }
    }

    return $buildDirectory
}

$expectedCompositions = @{
    gaussian = @{
        with_gaussian = "ON"
        with_mesh_3d_tiles = "OFF"
        feature_targets = "gdspatial_gaussian_feature"
        gaussian_bridge_targets = "gdspatial_gaussian_gdscript_bridge"
        gaussian_bridge_id = "gdspatial.gaussian.gdscript_glsl_bridge.v1"
        gaussian_addon_root = "addons/gdgs"
    }
    "3d_tiles" = @{
        with_gaussian = "OFF"
        with_mesh_3d_tiles = "ON"
        feature_targets = "gdspatial_mesh_3d_tiles_feature"
        gaussian_bridge_targets = ""
        gaussian_bridge_id = "none"
        gaussian_addon_root = "none"
    }
    complete = @{
        with_gaussian = "ON"
        with_mesh_3d_tiles = "ON"
        feature_targets = "gdspatial_gaussian_feature,gdspatial_mesh_3d_tiles_feature"
        gaussian_bridge_targets = "gdspatial_gaussian_gdscript_bridge"
        gaussian_bridge_id = "gdspatial.gaussian.gdscript_glsl_bridge.v1"
        gaussian_addon_root = "addons/gdgs"
    }
}

$checks = 0
$nativeCMakeText = Get-Content `
    -LiteralPath (Join-Path $nativeSource "CMakeLists.txt") `
    -Raw `
    -Encoding UTF8
if (-not $nativeCMakeText.Contains("set(CMAKE_POSITION_INDEPENDENT_CODE ON)")) {
    throw "Linux static dependencies are not forced to position-independent code."
}
$checks++
if (-not $nativeCMakeText.Contains('"LINKER:--build-id=none"')) {
    throw "Linux Edition ELFs do not disable stale linker build IDs."
}
$checks++
if (-not $nativeCMakeText.Contains('"${CMAKE_CURRENT_SOURCE_DIR}/tools/normalize_linux_elf.py"')) {
    throw "Linux Edition ELFs do not run the fail-closed path normalizer."
}
$checks++

foreach ($edition in $expectedCompositions.Keys) {
    $buildDirectory = Invoke-Configure `
        -Name "positive-$edition" `
        -Arguments @("-DGDSPATIAL_EDITION=$edition", "-DGDSPATIAL_CONTRACT_ONLY=ON") `
        -ShouldPass $true `
        -ExpectedText @("GDSpatial Edition '$edition'")

    $graphPath = Join-Path $buildDirectory "gdspatial-target-graph.txt"
    if (-not (Test-Path -LiteralPath $graphPath)) {
        throw "Target graph evidence missing for '$edition': $graphPath"
    }

    $graph = @{}
    foreach ($line in Get-Content -LiteralPath $graphPath -Encoding UTF8) {
        $pair = $line.Split("=", 2)
        if ($pair.Count -eq 2) {
            $graph[$pair[0]] = $pair[1]
        }
    }

    $expected = $expectedCompositions[$edition]
    foreach ($key in @(
        "with_gaussian",
        "with_mesh_3d_tiles",
        "feature_targets",
        "gaussian_bridge_targets",
        "gaussian_bridge_id",
        "gaussian_addon_root"
    )) {
        if ($graph[$key] -ne $expected[$key]) {
            throw "Edition '$edition' has $key='$($graph[$key])'; expected '$($expected[$key])'."
        }
        $checks++
    }

    if ($graph["shared_targets"] -ne "gdspatial_extension_bootstrap") {
        throw "Edition '$edition' must expose exactly one shared bootstrap target."
    }
    if ($graph["core_contract_id"] -ne "gdspatial.spatial_streaming_core.internal.v1") {
        throw "Edition '$edition' has an unexpected internal Core capability identity."
    }
    if ($graph["core_targets"] -ne "gdspatial_core" -or $graph["core_instances"] -ne "1") {
        throw "Edition '$edition' must compose exactly one gdspatial_core target."
    }
    if ($graph["core_process_service_id"] -ne "gdspatial.core.process_services.internal.v1") {
        throw "Edition '$edition' has an unexpected internal process-service identity."
    }
    if ($graph["core_public_classdb_abi_frozen"] -ne "ON" -or $graph["core_http_implementation_allowed"] -ne "ON") {
        throw "Edition '$edition' omitted an accepted Core entry gate."
    }
    if ($graph["ownership_contract_id"] -ne "gdspatial.spatial_core.ownership.internal.v1") {
        throw "Edition '$edition' has an unexpected internal ownership contract."
    }
    if ($graph["ownership_process_owner_id"] -ne "1") {
        throw "Edition '$edition' must reserve exactly one process owner identity."
    }
    if ($graph["readiness_contract_id"] -ne "gdspatial.spatial_core.readiness.internal.v1") {
        throw "Edition '$edition' has an unexpected internal readiness contract."
    }
    if ($graph["readiness_completion_primitive"] -ne "rendering_device_fence_backed_completion") {
        throw "Edition '$edition' has an unexpected readiness completion primitive."
    }
    if ($graph["godot_completion_ingress_id"] -ne "gdspatial.godot.buffer_completion_ingress.internal.v1") {
        throw "Edition '$edition' has an unexpected Godot completion-ingress identity."
    }
    if ($graph["godot_completion_ingress_primitive"] -ne "RenderingDevice.buffer_get_data_async/frame_fence") {
        throw "Edition '$edition' has an unexpected Godot completion-ingress primitive."
    }
    if ($graph["godot_completion_ingress_arbitrary_frame_delay"] -ne "OFF") {
        throw "Edition '$edition' allowed arbitrary frame delay as completion."
    }
    if ($graph["tileset_work_ledger_id"] -ne "gdspatial.spatial_core.tileset_work_ledger.internal.v1") {
        throw "Edition '$edition' has an unexpected tileset work-ledger identity."
    }
    if ($graph["tileset_work_drain_test_target"] -ne "") {
        throw "Edition '$edition' configure-only graph unexpectedly enabled the work-drain test."
    }
    if ($graph["tileset_profile_id"] -ne "core-tileset-profile-v1" -or
        $graph["tileset_profile_asset_version"] -ne "1.1") {
        throw "Edition '$edition' has an unexpected frozen tileset profile."
    }
    if ($graph["tileset_profile_max_external_depth"] -ne "8" -or
        $graph["tileset_profile_max_external_count"] -ne "256") {
        throw "Edition '$edition' has unexpected external-tileset limits."
    }
    if ($graph["tileset_profile_max_json_bytes"] -ne "16777216" -or
        $graph["tileset_profile_max_uri_bytes"] -ne "8192" -or
        $graph["tileset_profile_max_json_depth"] -ne "64" -or
        $graph["tileset_profile_max_json_nodes"] -ne "1000000" -or
        $graph["tileset_profile_max_explicit_tile_count"] -ne "1000000") {
        throw "Edition '$edition' has unexpected JSON, URI, or explicit-tree limits."
    }
    if ($graph["tileset_profile_admission_id"] -ne "gdspatial.core.tileset_profile_admission.internal.v1" -or
        $graph["tileset_profile_admission_parser"] -ne "Cesium3DTilesReader::TilesetReader" -or
        $graph["tileset_profile_admission_performs_resource_access"] -ne "OFF" -or
        $graph["tileset_profile_admission_test_target"] -ne "") {
        throw "Edition '$edition' escaped the contract-only profile-admission boundary."
    }
    if ($graph["selection_trace_id"] -ne "gdspatial.core.selection_trace.internal.v1" -or
        $graph["selection_trace_authority"] -ne "Cesium3DTilesSelection::Tileset::updateViewGroupOffline" -or
        $graph["selection_trace_transports"] -ne "res,https" -or
        $graph["selection_trace_renderer_adapter"] -ne "test_only_renderer_neutral" -or
        $graph["selection_trace_public_classdb_api"] -ne "OFF" -or
        $graph["selection_trace_test_target"] -ne "") {
        throw "Edition '$edition' escaped the contract-only selection-trace boundary."
    }
    if ($graph["lifecycle_topology_id"] -ne "gdspatial.core.lifecycle_topology.internal.v1" -or
        $graph["lifecycle_topology_cycles"] -ne "100" -or
        $graph["lifecycle_topology_worlds"] -ne "2" -or
        $graph["lifecycle_topology_tilesets_per_world"] -ne "2" -or
        $graph["lifecycle_topology_views_per_world"] -ne "2" -or
        $graph["lifecycle_topology_renderer_adapter"] -ne "test_only_renderer_neutral" -or
        $graph["lifecycle_topology_public_classdb_api"] -ne "OFF" -or
        $graph["lifecycle_topology_test_target"] -ne "") {
        throw "Edition '$edition' escaped the contract-only lifecycle-topology boundary."
    }
    if ($graph["feature_lifecycle_conformance_id"] -ne "gdspatial.core.feature_lifecycle_conformance.internal.v1" -or
        $graph["feature_lifecycle_conformance_tasks"] -ne "2.2,2.4,2.5" -or
        $graph["feature_lifecycle_conformance_adapter"] -ne "test_only_renderer_neutral" -or
        $graph["feature_lifecycle_conformance_owner"] -ne "SpatialTilesetInstance_single_composite" -or
        $graph["feature_lifecycle_conformance_production_registration"] -ne "OFF" -or
        $graph["feature_lifecycle_conformance_public_classdb_api"] -ne "OFF" -or
        $graph["feature_lifecycle_conformance_test_target"] -ne "") {
        throw "Edition '$edition' escaped the contract-only feature-lifecycle boundary."
    }
    if ($graph["accessor_threat_model_id"] -ne "spatial-core-accessor-threat-model-v1" -or
        $graph["accessor_threat_model_decision"] -ne "approved_with_frozen_scope") {
        throw "Edition '$edition' omitted the accepted accessor threat-model decision."
    }
    if ($graph["res_accessor_id"] -ne "gdspatial.core.godot_res_asset_accessor.internal.v1" -or
        $graph["res_accessor_scheme"] -ne "res" -or
        $graph["res_accessor_read_api"] -ne "godot::FileAccess virtual filesystem" -or
        $graph["res_accessor_os_path_fallback"] -ne "OFF" -or
        $graph["res_accessor_max_uri_bytes"] -ne "8192" -or
        $graph["res_accessor_max_single_content_bytes"] -ne "536870912" -or
        $graph["res_accessor_max_process_inflight_raw_bytes"] -ne "1073741824" -or
        $graph["res_accessor_test_target"] -ne "") {
        throw "Edition '$edition' escaped the contract-only PCK accessor boundary."
    }
    if ($graph["https_accessor_id"] -ne "gdspatial.core.godot_http_asset_accessor.internal.v1" -or
        $graph["https_accessor_backend"] -ne "libcurl via approved Cesium Native dependency graph" -or
        $graph["https_accessor_production_scheme"] -ne "https" -or
        $graph["https_accessor_development_scheme"] -ne "http_loopback_explicit_opt_in" -or
        $graph["https_accessor_origin_allowlist_required"] -ne "ON" -or
        $graph["https_accessor_tls_peer_verification_required"] -ne "ON" -or
        $graph["https_accessor_https_to_http_downgrade"] -ne "OFF" -or
        $graph["https_accessor_logical_cancel_blocks_publication"] -ne "ON" -or
        $graph["https_accessor_decode_cancel_owner"] -ne "feature" -or
        $graph["https_accessor_transport_abort_supported"] -ne "OFF" -or
        $graph["https_accessor_max_response_header_bytes"] -ne "65536" -or
        $graph["https_accessor_connect_timeout_ms"] -ne "10000" -or
        $graph["https_accessor_idle_timeout_ms"] -ne "30000" -or
        $graph["https_accessor_total_timeout_ms"] -ne "120000" -or
        $graph["https_accessor_max_retries"] -ne "2" -or
        $graph["https_accessor_max_redirects"] -ne "5" -or
        $graph["https_accessor_test_target"] -ne "") {
        throw "Edition '$edition' escaped the contract-only HTTPS accessor boundary."
    }
    if ($graph["contract_only"] -ne "ON") {
        throw "Edition '$edition' validation must stay contract-only."
    }
    if ($graph["spz_target"] -ne "spz::spz") {
        throw "Edition '$edition' must use only Cesium's pinned transitive spz::spz target."
    }
    if ($graph["spz_provenance"] -ne "cesium_native_transitive") {
        throw "Edition '$edition' has an unexpected SPZ provenance."
    }
    if ($graph["cesium_dependency_mode"] -ne "contract") {
        throw "Edition '$edition' contract validation recorded an unexpected Cesium dependency mode."
    }
    $checks += 65
}

Invoke-Configure `
    -Name "negative-missing-edition" `
    -Arguments @("-DGDSPATIAL_CONTRACT_ONLY=ON") `
    -ShouldPass $false `
    -ExpectedText @("GDSPATIAL_EDITION is required") | Out-Null
$checks++

Invoke-Configure `
    -Name "negative-unknown-edition" `
    -Arguments @("-DGDSPATIAL_EDITION=mesh", "-DGDSPATIAL_CONTRACT_ONLY=ON") `
    -ShouldPass $false `
    -ExpectedText @("Unknown GDSPATIAL_EDITION='mesh'") | Out-Null
$checks++

Invoke-Configure `
    -Name "negative-direct-gaussian" `
    -Arguments @("-DGDSPATIAL_EDITION=gaussian", "-DGDSPATIAL_CONTRACT_ONLY=ON", "-DWITH_GAUSSIAN=ON") `
    -ShouldPass $false `
    -ExpectedText @("Direct feature flag 'WITH_GAUSSIAN' is not supported") | Out-Null
$checks++

Invoke-Configure `
    -Name "negative-direct-mesh" `
    -Arguments @("-DGDSPATIAL_EDITION=complete", "-DGDSPATIAL_CONTRACT_ONLY=ON", "-DGDSPATIAL_WITH_MESH_3D_TILES=OFF") `
    -ShouldPass $false `
    -ExpectedText @("Direct feature flag 'GDSPATIAL_WITH_MESH_3D_TILES' is not supported") | Out-Null
$checks++

Invoke-Configure `
    -Name "negative-missing-production-input" `
    -Arguments @("-DGDSPATIAL_EDITION=complete") `
    -ShouldPass $false `
    -ExpectedText @("GDSPATIAL_GODOT_CPP_SOURCE_DIR is required for a buildable target graph") | Out-Null
$checks++

$referenceCheckout = Join-Path (Split-Path $repositoryRoot -Parent) "gaussian-reference\cesium-native"
if (Test-Path -LiteralPath $referenceCheckout) {
    Invoke-Configure `
        -Name "negative-reference-checkout" `
        -Arguments @("-DGDSPATIAL_EDITION=complete", "-DGDSPATIAL_GODOT_CPP_SOURCE_DIR=$referenceCheckout") `
        -ShouldPass $false `
        -ExpectedText @("forbidden reference-checkout") | Out-Null
    $checks++
}

$resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
$resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
    throw "Refusing to remove unexpected validation directory: $resolvedRunRoot"
}
Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force

Write-Host "[gdspatial-target-graph] PASS ($checks checks; configure-only, no compilation)"
exit 0
