[CmdletBinding()]
param([string]$CMakeExecutable = "cmake")

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$manifestPath = Join-Path $repositoryRoot "native\contracts\gaussian-attribute-view-spike-v1.json"
$headerPath = Join-Path $repositoryRoot "native\include\gdspatial\experimental\gaussian_attribute_view.h"
$sourcePath = Join-Path $repositoryRoot "native\src\experimental\gaussian_attribute_view.cpp"
$testPath = Join-Path $repositoryRoot "native\tests\gaussian_attribute_view_test.cpp"
$cmakePath = Join-Path $repositoryRoot "native\CMakeLists.txt"
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\gav"
$runRoot = Join-Path $artifactParent ([Guid]::NewGuid().ToString("N").Substring(0, 8))
$testBuildRoot = Join-Path $runRoot "test-build"
$editionBuildRoot = Join-Path $runRoot "edition-build"
$checks = 0

function Assert-Condition {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) {
        throw $Message
    }
    $script:checks++
}

function Read-TargetGraph {
    param([string]$BuildRoot)
    $graph = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $BuildRoot "gdspatial-target-graph.txt") -Encoding utf8) {
        $pair = $line.Split("=", 2)
        if ($pair.Count -eq 2) {
            $graph[$pair[0]] = $pair[1]
        }
    }
    return $graph
}

$manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding utf8 | ConvertFrom-Json
Assert-Condition ($manifest.schema_version -eq "gdspatial-gaussian-attribute-view-contract-v1") "Unexpected GaussianAttributeView schema."
Assert-Condition ($manifest.contract_id -eq "gdspatial.gaussian.attribute_view.spike.v1") "Unexpected GaussianAttributeView contract ID."
Assert-Condition ($manifest.status -eq "experimental_spike_only") "GaussianAttributeView must remain spike-only."
Assert-Condition ($manifest.public_classdb_api -eq $false) "GaussianAttributeView entered public ClassDB."
Assert-Condition ($manifest.distributable_edition_linkage -eq $false) "GaussianAttributeView entered a distributable Edition."
Assert-Condition ([int]$manifest.schema_version_value -eq 1) "Schema version changed."
Assert-Condition ([int]$manifest.layout_version_value -eq 1) "Layout version changed."
Assert-Condition ([long]$manifest.limits.max_point_count -eq 100000000) "Point limit changed."
Assert-Condition ([int]$manifest.limits.max_identity_bytes -eq 1024) "Identity limit changed."
Assert-Condition ([int]$manifest.limits.max_buffer_count -eq 64) "Buffer limit changed."
Assert-Condition ([int]$manifest.limits.max_attribute_count -eq 7) "Attribute limit changed."
Assert-Condition ([int]$manifest.limits.max_alignment_bytes -eq 4096) "Alignment limit changed."
Assert-Condition ([int]$manifest.limits.max_sh_degree -eq 3) "SH limit changed."
Assert-Condition ($manifest.immutability.construction -eq "validated_factory_only") "Construction is not factory-only."
Assert-Condition ($manifest.immutability.view_copyable -eq $false) "View became copyable."
Assert-Condition ($manifest.immutability.view_movable -eq $false) "View became movable."
Assert-Condition ($manifest.immutability.storage -eq "shared_ptr<const GaussianAttributeStorage>") "Storage lifetime contract changed."
Assert-Condition ($manifest.immutability.published_bytes -eq "const_span_only") "Published bytes became mutable."
Assert-Condition ((@($manifest.component_types) -join ",") -eq "float32") "Unexpected component type entered v1."
Assert-Condition ((@($manifest.required_semantics.all) -join ",") -eq "position,opacity,dc_color") "Required common semantics changed."
Assert-Condition ((@($manifest.required_semantics.scale_rotation) -join ",") -eq "scale,rotation") "Scale/rotation semantics changed."
Assert-Condition ((@($manifest.required_semantics.covariance) -join ",") -eq "covariance") "Covariance semantics changed."
Assert-Condition ($manifest.sh.dc_is_separate -eq $true) "DC color is no longer separate from SH."
Assert-Condition ($manifest.test_library -eq "gdspatial_gaussian_attribute_view_spike") "Unexpected test library."
Assert-Condition ($manifest.test_target -eq "gdspatial_gaussian_attribute_view_test") "Unexpected test target."

$expectedErrors = @(
    "accepted",
    "invalid_schema_version",
    "invalid_layout_version",
    "invalid_source_identity",
    "invalid_point_count",
    "invalid_bounds",
    "invalid_coordinate_space",
    "invalid_transform",
    "invalid_transform_contract",
    "owner_expired",
    "invalid_owner",
    "too_many_attributes",
    "duplicate_semantic",
    "missing_required_attribute",
    "invalid_shape_encoding",
    "invalid_sh_declaration",
    "invalid_component_type",
    "invalid_attribute_shape",
    "invalid_alignment",
    "arithmetic_overflow",
    "attribute_out_of_bounds"
)
Assert-Condition ((@($manifest.stable_errors) -join ",") -eq ($expectedErrors -join ",")) "Stable error set changed."

foreach ($path in @($headerPath, $sourcePath, $testPath, $cmakePath)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "GaussianAttributeView artifact is missing: $path"
}
$headerText = Get-Content -LiteralPath $headerPath -Raw -Encoding utf8
$sourceText = Get-Content -LiteralPath $sourcePath -Raw -Encoding utf8
$testText = Get-Content -LiteralPath $testPath -Raw -Encoding utf8
$cmakeText = Get-Content -LiteralPath $cmakePath -Raw -Encoding utf8

foreach ($required in @(
    "GaussianAttributeViewInput",
    "GaussianAttributeSpanDescriptor",
    "std::weak_ptr<const GaussianAttributeStorage>",
    "std::shared_ptr<const GaussianAttributeStorage>",
    "std::span<const std::byte>",
    "GaussianShapeEncoding",
    "GaussianShRepresentation",
    "resolved_content_to_world",
    "GaussianAttributeView(const GaussianAttributeView&) = delete",
    "GaussianAttributeView(GaussianAttributeView&&) = delete"
)) {
    Assert-Condition ($headerText.Contains($required)) "Header marker is missing: $required"
}
foreach ($required in @(
    "checked_add",
    "checked_multiply",
    "finite_bounds",
    "finite_transform",
    "valid_coordinate_space",
    "valid_sh_representation",
    "owner = input.owner.lock()",
    "attribute_out_of_bounds"
)) {
    Assert-Condition ($sourceText.Contains($required)) "Implementation marker is missing: $required"
}
foreach ($required in @(
    "valid scale/rotation view accepted",
    "covariance alternative accepted",
    "degree-one SH declaration accepted",
    "expired owner rejected",
    "offset plus length overflow rejected",
    "unknown coordinate space rejected",
    "unknown SH representation rejected"
)) {
    Assert-Condition ($testText.Contains($required)) "Test marker is missing: $required"
}
foreach ($forbidden in @("ClassDB", "GDCLASS", "godot::Node", "RefCounted", "240")) {
    Assert-Condition (-not $headerText.Contains($forbidden)) "Header crossed the spike-only/public boundary: $forbidden"
    Assert-Condition (-not $sourceText.Contains($forbidden)) "Source froze or exposed a forbidden boundary: $forbidden"
}
Assert-Condition ($cmakeText.Contains("if(GDSPATIAL_BUILD_SKELETON_TESTS)")) "Skeleton-test gate is missing."
Assert-Condition ($cmakeText.Contains("gdspatial_gaussian_attribute_view_spike")) "Spike target is missing."
Assert-Condition ($cmakeText.Contains("gaussian_attribute_view_edition_linkage=OFF")) "Edition exclusion marker is missing."

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
try {
    & $CMakeExecutable -S $nativeSource -B $testBuildRoot -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
    if ($LASTEXITCODE -ne 0) {
        throw "GaussianAttributeView test configure failed."
    }
    $testGraph = Read-TargetGraph -BuildRoot $testBuildRoot
    Assert-Condition ($testGraph["gaussian_attribute_view_contract_id"] -eq $manifest.contract_id) "Target graph contract changed."
    Assert-Condition ($testGraph["gaussian_attribute_view_status"] -eq $manifest.status) "Target graph status changed."
    Assert-Condition ($testGraph["gaussian_attribute_view_public_classdb_api"] -eq "OFF") "Target graph exposed public ClassDB."
    Assert-Condition ($testGraph["gaussian_attribute_view_edition_linkage"] -eq "OFF") "Target graph linked a distributable Edition."
    Assert-Condition ($testGraph["gaussian_attribute_view_test_target"] -eq $manifest.test_target) "Target graph omitted the test target."
    Assert-Condition (-not $testGraph["static_targets"].Contains($manifest.test_library)) "Spike library entered static Edition targets."
    Assert-Condition (-not $testGraph["feature_targets"].Contains($manifest.test_library)) "Spike library entered feature targets."

    & $CMakeExecutable --build $testBuildRoot --target $manifest.test_target
    if ($LASTEXITCODE -ne 0) {
        throw "GaussianAttributeView build failed."
    }
    $testExecutable = Join-Path $testBuildRoot "$($manifest.test_target).exe"
    Assert-Condition (Test-Path -LiteralPath $testExecutable -PathType Leaf) "GaussianAttributeView executable is missing."
    & $testExecutable
    if ($LASTEXITCODE -ne 0) {
        throw "GaussianAttributeView executable failed."
    }
    $checks += 53

    & $CMakeExecutable -S $nativeSource -B $editionBuildRoot -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=OFF
    if ($LASTEXITCODE -ne 0) {
        throw "Edition-exclusion configure failed."
    }
    $editionGraph = Read-TargetGraph -BuildRoot $editionBuildRoot
    Assert-Condition ($editionGraph["gaussian_attribute_view_test_target"] -eq "") "Test target survived with skeleton tests disabled."
    $availableTargets = (& $CMakeExecutable --build $editionBuildRoot --target help 2>&1) -join "`n"
    Assert-Condition (-not $availableTargets.Contains($manifest.test_library)) "Spike library exists in Edition-only graph."
    Assert-Condition (-not $availableTargets.Contains($manifest.test_target)) "Spike test exists in Edition-only graph."
}
finally {
    if (Test-Path -LiteralPath $runRoot) {
        $resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
        $resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
        if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove unexpected GaussianAttributeView validation directory: $resolvedRunRoot"
        }
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force
    }
}

Write-Host "[gdspatial-gaussian-attribute-view] PASS ($checks checks; immutable logical descriptor; Edition linkage OFF)"
