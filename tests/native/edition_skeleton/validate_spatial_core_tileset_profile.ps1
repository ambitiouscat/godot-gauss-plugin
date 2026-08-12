[CmdletBinding()]
param(
    [string]$CMakeExecutable = "cmake",
    [string]$CesiumNativeDirectory = ""
)

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$workspaceRoot = Split-Path $repositoryRoot -Parent
$manifestPath = Join-Path $repositoryRoot "native\contracts\core-tileset-profile-v1.json"
$accessorPolicyPath = Join-Path $repositoryRoot "native\contracts\spatial-core-accessor-policy-v1.json"
$admissionHeaderPath = Join-Path $repositoryRoot "native\include\gdspatial\core\core_tileset_profile_admission.h"
$admissionSourcePath = Join-Path $repositoryRoot "native\src\core\core_tileset_profile_admission.cpp"
$resourceUriSourcePath = Join-Path $repositoryRoot "native\src\core\spatial_resource_uri.cpp"
$admissionTestPath = Join-Path $repositoryRoot "native\tests\core_tileset_profile_admission_test.cpp"
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\core-tileset-profile"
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

function Get-HashLower {
    param([string]$Path)
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Has-Property {
    param([object]$Object, [string]$Name)
    return $null -ne $Object -and $Object.PSObject.Properties.Name -contains $Name
}

function Get-Fixture {
    param([string]$Kind)
    $matches = @($manifest.fixtures | Where-Object { $_.kind -eq $Kind })
    Assert-Condition ($matches.Count -eq 1) "Expected exactly one fixture kind '$Kind'."
    $path = Join-Path $fixtureRoot ([string]$matches[0].path -replace "/", "\")
    return Get-Content -LiteralPath $path -Raw -Encoding utf8 | ConvertFrom-Json
}

$manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding utf8 | ConvertFrom-Json
$accessorPolicy = Get-Content -LiteralPath $accessorPolicyPath -Raw -Encoding utf8 | ConvertFrom-Json
$fixtureRoot = Join-Path $repositoryRoot ([string]$manifest.fixture_root -replace "/", "\")

Assert-Condition ($manifest.schema_version -eq "gdspatial-core-tileset-profile-contract-v1") "Unexpected profile schema."
Assert-Condition ($manifest.profile_id -eq "core-tileset-profile-v1") "Unexpected profile identity."
Assert-Condition ($manifest.status -eq "frozen_internal_contract") "Profile is not frozen."
Assert-Condition ($manifest.change_id -eq "add-spatial-streaming-core" -and $manifest.task -eq "1.3") "Profile is linked to the wrong OpenSpec task."
Assert-Condition ($manifest.standard.name -eq "3D Tiles" -and $manifest.standard.asset_version -eq "1.1") "Core v1 must target 3D Tiles 1.1."
Assert-Condition ($manifest.standard.ogc_document_id -eq "22-025r4") "OGC document identity changed."
Assert-Condition ($manifest.standard.external_identifier -eq "http://www.opengis.net/doc/cs/3D-Tiles/1.1") "OGC external identifier changed."
Assert-Condition ($manifest.standard.specification_url -eq "https://docs.ogc.org/cs/22-025r4/22-025r4.html") "OGC specification URL changed."
Assert-Condition ($manifest.standard.publication_date -eq "2023-01-12") "OGC publication date changed."

Assert-Condition ($manifest.implementation_baseline.cesium_native_commit -match '^[0-9a-f]{40}$') "Profile Cesium commit is not pinned."
Assert-Condition ($manifest.implementation_baseline.cesium_native_tree -match '^[0-9a-f]{40}$') "Profile Cesium tree is not pinned."
Assert-Condition ($manifest.implementation_baseline.cesium_native_archive_sha256 -match '^[0-9a-f]{64}$') "Profile Cesium archive identity is not pinned."
Assert-Condition ($manifest.implementation_baseline.selection_and_cpu_lifecycle_authority -eq "cesium_native") "Cesium is not the implementation authority."

Assert-Condition ($manifest.authority.selection_refinement_and_tile_cpu_lifecycle -eq "cesium_native") "Cesium must remain the selection/refinement authority."
Assert-Condition ($manifest.authority.profile_admission_and_feature_dispatch -eq "gdspatial_core") "Core profile responsibility changed."
Assert-Condition ($manifest.authority.payload_decode_upload_render_and_retirement -eq "registered_feature_adapter") "Feature payload responsibility changed."
Assert-Condition ($manifest.authority.second_selection_tree_allowed -eq $false) "A second selection tree was enabled."
Assert-Condition ($manifest.authority.second_decoded_tile_lru_allowed -eq $false) "A second decoded tile LRU was enabled."

Assert-Condition ($manifest.required_profile.tree -eq "explicit") "Core v1 must remain explicit-tree only."
Assert-Condition ((@($manifest.required_profile.refinement_modes) -join ",") -eq "ADD,REPLACE") "Required refinement modes changed."
Assert-Condition ((@($manifest.required_profile.bounding_volumes) -join ",") -eq "box,region,sphere") "Required bounding-volume set changed."
Assert-Condition ($manifest.required_profile.contents_per_tile -eq 1) "Core v1 must allow exactly one content per tile."
Assert-Condition ($manifest.required_profile.external_tilesets -eq $true) "External tilesets must remain Required."
Assert-Condition ((@($manifest.required_profile.external_entry_schemes) -join ",") -eq "res,https") "Required external-tileset entry schemes changed."
Assert-Condition ((@($manifest.required_profile.external_entry_schemes) -join ",") -eq (@($accessorPolicy.schemes.production_allowed) -join ",")) "Profile entry schemes differ from the accessor policy."
Assert-Condition ($manifest.required_profile.external_reference_tile_may_have_children -eq $false) "External reference tiles must not have children."
Assert-Condition ($manifest.required_profile.external_cycles_allowed -eq $false) "External cycles must remain rejected."
Assert-Condition (@($manifest.required_profile.tileset_extensions_allowed).Count -eq 0) "No tileset extension is frozen into Core v1."
Assert-Condition ($manifest.required_profile.missing_feature_result -eq "MISSING_FEATURE") "Missing-feature behavior changed."

$deferredFeatures = @($manifest.deferred_profile | ForEach-Object { $_.feature })
Assert-Condition (($deferredFeatures -join ",") -eq "implicit_tiling,multiple_contents,i3dm,pnts,cmpt,structural_metadata,raster_overlays,temporal_lod_transition") "Deferred feature inventory changed."
foreach ($deferred in $manifest.deferred_profile) {
    Assert-Condition ($deferred.result -eq "UNSUPPORTED_PROFILE") "Deferred feature '$($deferred.feature)' does not fail closed."
}
Assert-Condition ((@($manifest.profile_outcomes) -join ",") -eq "PROFILE_ACCEPTED,FEATURE_DISPATCH_REQUIRED,MISSING_FEATURE,UNSUPPORTED_PROFILE,UNSUPPORTED_TILESET_VERSION,INVALID_TILESET,LIMIT_EXCEEDED") "Profile outcome inventory changed."

Assert-Condition ($manifest.hard_limits.max_tileset_json_bytes -eq $accessorPolicy.resource_limits.max_root_tileset_json_bytes) "Tileset JSON limit differs from the accessor policy."
Assert-Condition ($manifest.hard_limits.max_uri_bytes -eq $accessorPolicy.uri_and_pck_policy.max_uri_bytes) "URI limit differs from the accessor policy."
Assert-Condition ($manifest.hard_limits.max_json_depth -eq $accessorPolicy.resource_limits.max_json_depth) "JSON depth differs from the accessor policy."
Assert-Condition ($manifest.hard_limits.max_json_nodes -eq $accessorPolicy.resource_limits.max_json_nodes) "JSON node limit differs from the accessor policy."
Assert-Condition ($manifest.hard_limits.max_external_tileset_depth -eq $accessorPolicy.resource_limits.max_external_tileset_depth) "External depth differs from the accessor policy."
Assert-Condition ($manifest.hard_limits.max_external_tileset_count -eq $accessorPolicy.resource_limits.max_external_tileset_count) "External count differs from the accessor policy."
Assert-Condition ($manifest.hard_limits.max_explicit_tile_count -le $manifest.hard_limits.max_json_nodes) "Explicit tile count exceeds the JSON node ceiling."
Assert-Condition ($manifest.hard_limits.max_contents_per_tile -eq 1 -and $manifest.hard_limits.max_tiles_fading_out -eq 0) "Content or temporal-LOD cardinality changed."
Assert-Condition ($accessorPolicy.policy_id -eq "spatial-core-accessor-threat-model-v1") "Unexpected accessor policy identity."

Assert-Condition (Test-Path -LiteralPath $fixtureRoot -PathType Container) "Profile fixture root is missing."
Assert-Condition (@($manifest.fixtures).Count -eq 12) "Profile fixture inventory must contain 12 records."
$seenPaths = @{}
foreach ($fixture in $manifest.fixtures) {
    $relativePath = [string]$fixture.path
    Assert-Condition (-not $seenPaths.ContainsKey($relativePath)) "Duplicate fixture path '$relativePath'."
    $seenPaths[$relativePath] = $true
    Assert-Condition ($relativePath -notmatch "(^|/)\.\.(/|$)" -and -not [IO.Path]::IsPathRooted($relativePath)) "Unsafe fixture path '$relativePath'."
    $path = Join-Path $fixtureRoot ($relativePath -replace "/", "\")
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Fixture is missing: $relativePath"
    $file = Get-Item -LiteralPath $path
    Assert-Condition ($file.Length -eq [long]$fixture.bytes) "Fixture byte count changed: $relativePath"
    Assert-Condition ((Get-HashLower $path) -eq [string]$fixture.sha256) "Fixture SHA-256 changed: $relativePath"
    Get-Content -LiteralPath $path -Raw -Encoding utf8 | ConvertFrom-Json | Out-Null
    $checks++
}

$replace = Get-Fixture "positive_explicit_replace"
Assert-Condition ($replace.asset.version -eq "1.1" -and $replace.root.refine -eq "REPLACE") "Explicit REPLACE fixture changed."
Assert-Condition (@($replace.root.children).Count -eq 2 -and (Has-Property $replace.root "content")) "REPLACE fixture must contain one parent and two children."
Assert-Condition (-not (Has-Property $replace.root "contents") -and -not (Has-Property $replace.root "implicitTiling")) "REPLACE fixture escaped the explicit single-content profile."

$add = Get-Fixture "positive_explicit_add"
Assert-Condition ($add.asset.version -eq "1.1" -and $add.root.refine -eq "ADD") "Explicit ADD fixture changed."
Assert-Condition (@($add.root.children).Count -eq 1 -and (Has-Property $add.root "content")) "ADD fixture must contain parent and child content."

$externalRoot = Get-Fixture "positive_external_root"
$externalLeaf = Get-Fixture "positive_external_leaf"
Assert-Condition ($externalRoot.root.content.uri -eq "nested/positive-external-leaf.json") "Positive external URI changed."
Assert-Condition (-not (Has-Property $externalRoot.root "children")) "External reference tile must not have children."
Assert-Condition ($externalLeaf.asset.version -eq "1.1" -and $externalLeaf.root.content.uri -eq "leaf.glb") "Positive external leaf changed."

$implicit = Get-Fixture "deferred_implicit_tiling"
Assert-Condition (Has-Property $implicit.root "implicitTiling") "Implicit-tiling fixture no longer exercises the Deferred structure."
$multiple = Get-Fixture "deferred_multiple_contents"
Assert-Condition ((Has-Property $multiple.root "contents") -and @($multiple.root.contents).Count -eq 2) "Multiple-content fixture changed."
$metadata = Get-Fixture "deferred_structural_metadata"
Assert-Condition (Has-Property $metadata "schema") "Structural-metadata fixture changed."
$legacyVersion = Get-Fixture "rejected_asset_version"
Assert-Condition ($legacyVersion.asset.version -eq "1.0") "Rejected asset-version fixture changed."

$magicDescriptor = Get-Fixture "deferred_content_magics"
Assert-Condition ($magicDescriptor.schema_version -eq "gdspatial-profile-fixture-descriptor-v1") "Content-magic descriptor schema changed."
$magicOutcomes = @{}
foreach ($probe in $magicDescriptor.probes) { $magicOutcomes[[string]$probe.magic_ascii] = [string]$probe.expected_result }
Assert-Condition ($magicOutcomes["i3dm"] -eq "UNSUPPORTED_PROFILE" -and $magicOutcomes["pnts"] -eq "UNSUPPORTED_PROFILE" -and $magicOutcomes["cmpt"] -eq "UNSUPPORTED_PROFILE") "Deferred legacy content magics changed."
Assert-Condition ($magicOutcomes["b3dm"] -eq "FEATURE_DISPATCH_REQUIRED" -and $magicOutcomes["glTF"] -eq "FEATURE_DISPATCH_REQUIRED") "Feature-dispatched content magics changed."

$runtimeDescriptor = Get-Fixture "deferred_runtime_features"
$runtimeOutcomes = @{}
foreach ($probe in $runtimeDescriptor.probes) { $runtimeOutcomes[[string]$probe.feature] = [string]$probe.expected_result }
Assert-Condition ($runtimeOutcomes["raster_overlays"] -eq "UNSUPPORTED_PROFILE" -and $runtimeOutcomes["temporal_lod_transition"] -eq "UNSUPPORTED_PROFILE") "Deferred runtime feature outcomes changed."

$cycleARecord = @($manifest.fixtures | Where-Object { $_.kind -eq "rejected_external_cycle_entry" })[0]
$cycleBRecord = @($manifest.fixtures | Where-Object { $_.kind -eq "rejected_external_cycle_return" })[0]
$cycleAPath = Join-Path $fixtureRoot ([string]$cycleARecord.path -replace "/", "\")
$cycleBPath = Join-Path $fixtureRoot ([string]$cycleBRecord.path -replace "/", "\")
$cycleA = Get-Content -LiteralPath $cycleAPath -Raw -Encoding utf8 | ConvertFrom-Json
$cycleB = Get-Content -LiteralPath $cycleBPath -Raw -Encoding utf8 | ConvertFrom-Json
$resolvedB = [IO.Path]::GetFullPath((Join-Path (Split-Path $cycleAPath -Parent) ([string]$cycleA.root.content.uri)))
$resolvedA = [IO.Path]::GetFullPath((Join-Path (Split-Path $cycleBPath -Parent) ([string]$cycleB.root.content.uri)))
Assert-Condition ($resolvedB -eq [IO.Path]::GetFullPath($cycleBPath)) "Cycle A does not resolve to cycle B."
Assert-Condition ($resolvedA -eq [IO.Path]::GetFullPath($cycleAPath)) "Cycle B does not resolve to cycle A."

Assert-Condition ($manifest.fixture_provenance.origin -eq "authored_for_gdspatial_contract_testing") "Fixture provenance changed."
Assert-Condition ($manifest.fixture_provenance.copied_third_party_bytes -eq $false) "Profile fixtures must not copy third-party bytes."
Assert-Condition ($manifest.validation.real_cesium_selection_trace_required_for_task_2_7 -eq $true) "Frozen profile no longer requires the separately recorded task 2.7 selection trace."
Assert-Condition ($manifest.validation.pck_and_http_round_trip_required_later -eq $true) "Frozen task 1.3 record no longer requires its later resource-access evidence."

foreach ($path in @($admissionHeaderPath, $admissionSourcePath, $resourceUriSourcePath, $admissionTestPath)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Profile-admission artifact is missing: $path"
}
$admissionHeaderText = Get-Content -LiteralPath $admissionHeaderPath -Raw -Encoding utf8
$admissionSourceText = Get-Content -LiteralPath $admissionSourcePath -Raw -Encoding utf8
$resourceUriSourceText = Get-Content -LiteralPath $resourceUriSourcePath -Raw -Encoding utf8
$admissionTestText = Get-Content -LiteralPath $admissionTestPath -Raw -Encoding utf8
Assert-Condition ($admissionSourceText.Contains("gdspatial.core.tileset_profile_admission.internal.v1")) "Admission contract identity is missing."
Assert-Condition ($admissionSourceText.Contains("Cesium3DTilesReader::TilesetReader")) "Admission does not use the fixed Cesium reader."
Assert-Condition ($admissionSourceText.Contains("rapidjson::kParseIterativeFlag")) "Admission JSON preflight is not iterative."
Assert-Condition ($admissionSourceText.Contains("GDSPATIAL_TILESET_PROFILE_MAX_JSON_BYTES")) "Admission JSON byte limit is not profile-derived."
Assert-Condition ($admissionSourceText.Contains("external tileset cycle detected")) "Admission does not expose deterministic external-cycle rejection."
Assert-Condition ($admissionSourceText.Contains("the contents array is Deferred") -and $admissionSourceText.Contains("implicit tiling is Deferred")) "Admission does not fail closed for Deferred tree structures."
Assert-Condition ($resourceUriSourceText.Contains("decode_once") -and $resourceUriSourceText.Contains("is_inside_root")) "Resource URI resolution does not normalize once and enforce containment."
Assert-Condition (-not $admissionSourceText.Contains("FileAccess") -and -not $admissionSourceText.Contains("IAssetAccessor") -and -not $resourceUriSourceText.Contains("FileAccess")) "In-memory admission crossed the resource-access separation boundary."
foreach ($fixtureKind in @("positive-explicit-replace.json", "positive-explicit-add.json", "positive-external-root.json", "deferred-implicit-tiling.json", "deferred-multiple-contents.json", "deferred-structural-metadata.json", "rejected-asset-version.json", "rejected-external-cycle-a.json")) {
    Assert-Condition ($admissionTestText.Contains($fixtureKind)) "Admission test omitted frozen fixture '$fixtureKind'."
}
Assert-Condition ($admissionTestText.Contains("PASS") -and $admissionTestText.Contains("real Cesium reader")) "Admission executable lacks a stable success marker."

if ([string]::IsNullOrWhiteSpace($CesiumNativeDirectory)) {
    $candidate = Join-Path $workspaceRoot "g\build\src\c"
    if (Test-Path -LiteralPath $candidate -PathType Container) {
        $CesiumNativeDirectory = $candidate
    }
}
if (-not [string]::IsNullOrWhiteSpace($CesiumNativeDirectory)) {
    Assert-Condition (Test-Path -LiteralPath $CesiumNativeDirectory -PathType Container) "Cesium source directory does not exist."
    foreach ($header in $manifest.implementation_baseline.locked_headers) {
        $path = Join-Path $CesiumNativeDirectory ([string]$header.path -replace "/", "\")
        Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Locked Cesium header is missing: $($header.path)"
        $file = Get-Item -LiteralPath $path
        Assert-Condition ($file.Length -eq [long]$header.bytes) "Locked Cesium header size changed: $($header.path)"
        Assert-Condition ((Get-HashLower $path) -eq [string]$header.sha256) "Locked Cesium header hash changed: $($header.path)"
    }
}

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
try {
    & $CMakeExecutable -S $nativeSource -B $buildRoot -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
    if ($LASTEXITCODE -ne 0) {
        throw "Core profile contract configure failed."
    }

    $graph = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $buildRoot "gdspatial-target-graph.txt") -Encoding utf8) {
        $pair = $line.Split("=", 2)
        if ($pair.Count -eq 2) { $graph[$pair[0]] = $pair[1] }
    }
    Assert-Condition ($graph["tileset_profile_id"] -eq "core-tileset-profile-v1") "Target graph profile ID changed."
    Assert-Condition ($graph["tileset_profile_asset_version"] -eq "1.1") "Target graph asset version changed."
    Assert-Condition ($graph["tileset_profile_max_external_depth"] -eq "8") "Target graph external depth changed."
    Assert-Condition ($graph["tileset_profile_max_external_count"] -eq "256") "Target graph external count changed."
    Assert-Condition ($graph["tileset_profile_max_json_bytes"] -eq "16777216") "Target graph JSON byte limit changed."
    Assert-Condition ($graph["tileset_profile_max_uri_bytes"] -eq "8192") "Target graph URI limit changed."
    Assert-Condition ($graph["tileset_profile_max_json_depth"] -eq "64") "Target graph JSON depth changed."
    Assert-Condition ($graph["tileset_profile_max_json_nodes"] -eq "1000000") "Target graph JSON node limit changed."
    Assert-Condition ($graph["tileset_profile_max_explicit_tile_count"] -eq "1000000") "Target graph explicit tile limit changed."
    Assert-Condition ($graph["tileset_profile_admission_id"] -eq "gdspatial.core.tileset_profile_admission.internal.v1") "Target graph profile admission identity changed."
    Assert-Condition ($graph["tileset_profile_admission_parser"] -eq "Cesium3DTilesReader::TilesetReader") "Target graph admission parser changed."
    Assert-Condition ($graph["tileset_profile_admission_performs_resource_access"] -eq "OFF") "Profile admission crossed the resource-access separation boundary."

    & $CMakeExecutable --build $buildRoot --target gdspatial_core_contract_test
    if ($LASTEXITCODE -ne 0) {
        throw "Core profile contract build failed."
    }
    $testExecutable = Join-Path $buildRoot "gdspatial_core_contract_test.exe"
    Assert-Condition (Test-Path -LiteralPath $testExecutable -PathType Leaf) "Core profile contract executable is missing."
    & $testExecutable
    if ($LASTEXITCODE -ne 0) {
        throw "Core profile contract executable failed."
    }
    $checks += 7
}
finally {
    if (Test-Path -LiteralPath $runRoot) {
        $resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
        $resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
        if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove unexpected validation directory: $resolvedRunRoot"
        }
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force
    }
}

Write-Host "[gdspatial-tileset-profile] PASS ($checks checks; frozen 3D Tiles 1.1 explicit-tree profile; task 2.7 evidence recorded separately)"
