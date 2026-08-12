[CmdletBinding()]
param([string]$CMakeExecutable = "cmake")

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$manifestPath = Join-Path $repositoryRoot "native\contracts\spatial-core-georeference-contract.json"
$headerPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_georeference.h"
$sourcePath = Join-Path $repositoryRoot "native\src\core\spatial_georeference.cpp"
$testPath = Join-Path $repositoryRoot "native\tests\spatial_georeference_test.cpp"
$oraclePath = Join-Path $repositoryRoot "native\tests\spatial_georeference_cesium_oracle_test.cpp"
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\spatial-georeference-contract"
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
Assert-Condition ($manifest.schema_version -eq "gdspatial-spatial-georeference-contract-v1") "Unexpected georeference schema."
Assert-Condition ($manifest.contract_id -eq "gdspatial.core.georeference.internal.v1") "Unexpected georeference identity."
Assert-Condition ($manifest.status -eq "technical_preview_internal_contract") "Georeference must remain internal technical preview."
Assert-Condition ($manifest.public_classdb_api -eq $false) "Georeference entered public ClassDB early."
Assert-Condition ($manifest.mutation_thread -eq "godot_main_thread") "Georeference mutation thread changed."
Assert-Condition ($manifest.binding.georeference_path_required -eq $true) "georeference_path became optional."
Assert-Condition ($manifest.binding.parent_inference -eq $false) "Georeference parent inference was enabled."
Assert-Condition ([long]$manifest.binding.max_binding_path_bytes -eq 4096) "Binding-path limit changed."
Assert-Condition ($manifest.coordinates.geodetic -eq "WGS84_longitude_latitude_ellipsoidal_height") "Geodetic frame changed."
Assert-Condition ($manifest.coordinates.ecef -eq "WGS84_Earth_centered_Earth_fixed") "Fixed frame changed."
Assert-Condition ($manifest.coordinates.units -eq "meters") "Georeference units changed."
Assert-Condition ($manifest.coordinates.handedness -eq "right") "Georeference handedness changed."
Assert-Condition ($manifest.coordinates.godot_axes -eq "X=east,Y=up,Z=-north") "Godot axis mapping changed."
Assert-Condition ($manifest.coordinates.matrix_order -eq "column_major") "Matrix order changed."
Assert-Condition ([long]$manifest.coordinates.max_abs_ellipsoidal_height_m -eq 100000000) "Height limit changed."
Assert-Condition ([long]$manifest.coordinates.max_abs_local_origin_m -eq 1000000000) "Local-origin limit changed."
Assert-Condition ($manifest.composition.order -eq "georeference_to_world * ecef_to_rebased_local * resolved_content_to_ecef") "Transform order changed."
Assert-Condition ($manifest.composition.resolved_content_requires_one_tile_transform -eq $true) "Resolved tile-transform count changed."
Assert-Condition ($manifest.composition.duplicate_tile_content_rtc_or_georeference_application_rejected -eq $true) "Duplicate transform rejection was disabled."
Assert-Condition ($manifest.composition.feature_receives_geospatially_complete_world_transform -eq $true) "Feature transform ceased to be geospatially complete."
Assert-Condition ($manifest.anchors.authoritative_frame -eq "ECEF") "Anchor authority left ECEF."
Assert-Condition ($manifest.anchors.origin_rebase_mutates_authoritative_anchor -eq $false) "Origin rebase mutates authoritative anchors."
Assert-Condition ($manifest.anchors.origin_rebase_event_required -eq $true) "Origin rebase event became optional."
Assert-Condition ($manifest.anchors.visible_local_motion -eq "negative_rebase_delta") "Visible rebase motion changed."
Assert-Condition ($manifest.oracle.independent_reference -eq "pinned_CesiumGeospatial_WGS84") "Independent oracle changed."
Assert-Condition ([double]$manifest.oracle.ecef_error_m -eq 0.01) "ECEF tolerance changed."
Assert-Condition ([double]$manifest.oracle.geodetic_roundtrip_error_m -eq 0.02) "Geodetic tolerance changed."
Assert-Condition ($manifest.test_target -eq "gdspatial_georeference_test") "Georeference test target changed."
Assert-Condition ($manifest.cesium_oracle_test_target -eq "gdspatial_georeference_cesium_oracle_test") "Cesium oracle target changed."

foreach ($path in @($headerPath, $sourcePath, $testPath, $oraclePath)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Georeference artifact is missing: $path"
}
$header = Get-Content -LiteralPath $headerPath -Raw -Encoding utf8
$source = Get-Content -LiteralPath $sourcePath -Raw -Encoding utf8
$test = Get-Content -LiteralPath $testPath -Raw -Encoding utf8
$oracle = Get-Content -LiteralPath $oraclePath -Raw -Encoding utf8

foreach ($required in @(
    "SpatialGeodeticPosition", "SpatialResolvedContentTransform",
    "SpatialTransformCompositionTrace", "SpatialGeoreferenceEvent",
    "configure_wgs84_origin", "set_georeference_to_world", "rebase_origin",
    "register_anchor_ecef", "register_anchor_wgs84", "compose_resolved_content",
    "ecef_to_rebased_local", "rebased_local_to_ecef", "consume_events",
    "visible_local_motion_m", "feature_geospatial_transform_complete"
)) {
    Assert-Condition ($header.Contains($required)) "Georeference header marker is missing: $required"
}
foreach ($required in @(
    "wgs84_a = 6378137.0", "1.0 / 298.257223563",
    "enu_to_ecef_matrix", "ecef_to_base_local_matrix",
    "duplicate_transform_application", "spatial_multiply_matrix4d",
    "anchors.empty()"
)) {
    Assert-Condition ($source.Contains($required)) "Georeference implementation marker is missing: $required"
}
foreach ($forbidden in @(
    "CesiumGeospatial", "godot::", "Node3D", "RenderingDevice", "SceneTree",
    "Camera3D", "get_parent", "get_viewport", "std::thread"
)) {
    Assert-Condition (-not $source.Contains($forbidden)) "Renderer-neutral georeference acquired forbidden authority: $forbidden"
}
foreach ($required in @(
    "approved LDG WGS84 origin configures exactly once",
    "three origin rebases preserve ECEF anchors",
    "feature receives one geospatially complete transform trace",
    "second tile transform application is rejected",
    "anchor-first reverse teardown reaches exact zero"
)) {
    Assert-Condition ($test.Contains($required)) "Georeference fixture is missing: $required"
}
foreach ($required in @(
    "CesiumGeospatial/LocalHorizontalCoordinateSystem.h",
    "center and six non-collinear ENU points",
    "<= 0.01", "<= 0.02", "LocalDirection::South"
)) {
    Assert-Condition ($oracle.Contains($required)) "Cesium oracle marker is missing: $required"
}

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
try {
    & $CMakeExecutable -S $nativeSource -B $buildRoot -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
    if ($LASTEXITCODE -ne 0) {
        throw "Georeference contract configure failed."
    }

    $graph = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $buildRoot "gdspatial-target-graph.txt") -Encoding utf8) {
        $pair = $line.Split("=", 2)
        if ($pair.Count -eq 2) {
            $graph[$pair[0]] = $pair[1]
        }
    }
    Assert-Condition ($graph["georeference_id"] -eq $manifest.contract_id) "Target graph georeference identity changed."
    Assert-Condition ($graph["georeference_binding"] -eq "explicit_georeference_path") "Target graph binding changed."
    Assert-Condition ($graph["georeference_parent_inference"] -eq "OFF") "Target graph enabled parent inference."
    Assert-Condition ($graph["georeference_frames"] -eq "WGS84_geodetic,ECEF,Godot_EastUpSouth") "Target graph frames changed."
    Assert-Condition ($graph["georeference_units"] -eq "meters") "Target graph units changed."
    Assert-Condition ($graph["georeference_matrix_order"] -eq "column_major") "Target graph matrix order changed."
    Assert-Condition ($graph["georeference_composition"] -eq $manifest.composition.order) "Target graph composition changed."
    Assert-Condition ($graph["georeference_anchor_frame"] -eq "ECEF") "Target graph anchor frame changed."
    Assert-Condition ($graph["georeference_rebase_mutates_anchor"] -eq "OFF") "Target graph rebase mutates anchors."
    Assert-Condition ($graph["georeference_test_target"] -eq "gdspatial_georeference_test") "Contract-only graph omitted georeference test."
    Assert-Condition ($graph["georeference_oracle_test_target"] -eq "") "Contract-only graph built the Cesium oracle."

    & $CMakeExecutable --build $buildRoot --target gdspatial_georeference_test
    if ($LASTEXITCODE -ne 0) {
        throw "Georeference contract test build failed."
    }
    & ctest --test-dir $buildRoot -R "^gdspatial_georeference$" --output-on-failure
    if ($LASTEXITCODE -ne 0) {
        throw "Georeference contract test failed."
    }
}
finally {
    if (Test-Path -LiteralPath $runRoot) {
        $resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
        $resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
        if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove unexpected georeference validation directory: $resolvedRunRoot"
        }
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force
    }
}

Write-Host "[gdspatial-georeference-contract] PASS ($checks checks; WGS84/ECEF/anchors/rebase/single composition)"
