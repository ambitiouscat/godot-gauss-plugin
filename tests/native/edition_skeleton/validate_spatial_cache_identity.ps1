[CmdletBinding()]
param([string]$CMakeExecutable = "cmake")

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$manifestPath = Join-Path $repositoryRoot "native\contracts\spatial-core-cache-identity-contract.json"
$headerPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_cache_identity.h"
$sourcePath = Join-Path $repositoryRoot "native\src\core\spatial_cache_identity.cpp"
$testPath = Join-Path $repositoryRoot "native\tests\spatial_cache_identity_contract_test.cpp"
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\cache-identity"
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
Assert-Condition ($manifest.schema_version -eq "gdspatial-spatial-cache-identity-contract-v1") "Unexpected cache identity schema."
Assert-Condition ($manifest.contract_id -eq "gdspatial.spatial_core.cache_identity.internal.v1") "Unexpected cache identity contract."
Assert-Condition ($manifest.status -eq "technical_preview_internal_contract") "Cache identity contract must remain internal."
Assert-Condition ($manifest.public_classdb_api -eq $false) "Cache identity contract entered public ClassDB early."
Assert-Condition ($manifest.key_encoding -eq "exact_length_prefixed_components") "Cache identity encoding changed."
Assert-Condition ([long]$manifest.limits.max_component_bytes -eq 32768) "Identity component limit changed."
Assert-Condition ([long]$manifest.limits.max_key_bytes -eq 262144) "Identity key limit changed."
Assert-Condition ([long]$manifest.limits.max_viewport_dimension -eq 16384) "Identity viewport limit changed."
Assert-Condition ([long]$manifest.limits.max_subview_count -eq 32) "Identity subview limit changed."

$decodedFields = @(
    "raw_identity_key",
    "content_profile_id",
    "feature_adapter_contract_id",
    "decoder_owner_id",
    "decoder_version",
    "reader_options_id",
    "decode_options_id",
    "coordinate_policy_id"
)
$gpuFields = @(
    "decoded_identity_key",
    "rendering_device_owner_id",
    "feature_arena_contract_id",
    "attribute_layout_id",
    "shader_contract_id"
)
$viewFields = @(
    "view_owner_id",
    "rendering_device_owner_id",
    "viewport_width",
    "viewport_height",
    "subview_count",
    "workspace_layout_id",
    "pipeline_contract_id",
    "view_generation",
    "frame_generation"
)
Assert-Condition ((@($manifest.decoded_identity.fields) -join ",") -eq ($decodedFields -join ",")) "Decoded identity fields changed."
Assert-Condition ((@($manifest.gpu_accounting_identity.fields) -join ",") -eq ($gpuFields -join ",")) "GPU accounting identity fields changed."
Assert-Condition ((@($manifest.view_workspace_identity.fields) -join ",") -eq ($viewFields -join ",")) "View workspace identity fields changed."
Assert-Condition ($manifest.decoded_identity.tile_cpu_lifecycle_owner -eq "cesium_native") "Cesium lost tile CPU lifecycle ownership."
Assert-Condition ($manifest.decoded_identity.core_retained_decoded_tile_lru -eq $false) "Core introduced a second decoded-tile LRU."
Assert-Condition ($manifest.gpu_accounting_identity.allocation_owner -eq "registered_feature_adapter") "Feature adapter lost GPU allocation ownership."
Assert-Condition ($manifest.gpu_accounting_identity.physical_charge_scope -eq "once_per_rendering_device") "Physical GPU charge scope changed."
Assert-Condition ($manifest.gpu_accounting_identity.world_id_is_identity -eq $false) "World ID entered physical GPU identity."
Assert-Condition ($manifest.view_workspace_identity.owner -eq "explicit_view_context") "Workspace owner changed."
Assert-Condition ($manifest.view_workspace_identity.shareable_across_views -eq $false) "Workspace became shareable across views."
Assert-Condition ($manifest.view_workspace_identity.resident_content_cache -eq $false) "Workspace became a resident content cache."
Assert-Condition ($manifest.standalone_gaussian_last_lease_eviction_unchanged -eq $true) "Standalone Gaussian lease behavior changed."
Assert-Condition ($manifest.test_target -eq "gdspatial_cache_identity_contract_test") "Cache identity test target changed."

foreach ($path in @($headerPath, $sourcePath, $testPath)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Cache identity artifact is missing: $path"
}
$headerText = Get-Content -LiteralPath $headerPath -Raw -Encoding utf8
$sourceText = Get-Content -LiteralPath $sourcePath -Raw -Encoding utf8
$testText = Get-Content -LiteralPath $testPath -Raw -Encoding utf8
foreach ($required in @(
    "SpatialDecodedIdentityInput",
    "SpatialGpuAccountingIdentityInput",
    "SpatialViewWorkspaceIdentityInput",
    "core_owns_retained_decoded_tile_lru",
    "gpu_identity_contains_world_id",
    "workspace_shareable_across_views"
)) {
    Assert-Condition ($headerText.Contains($required)) "Cache identity header marker is missing: $required"
}
foreach ($required in @(
    "decoded-v1",
    "gpu-accounting-v1",
    "view-workspace-v1",
    "append_component",
    "append_numeric",
    "exact_length_prefixed_components"
)) {
    Assert-Condition ($sourceText.Contains($required)) "Cache identity implementation marker is missing: $required"
}
foreach ($required in @(
    "profile mutation misses decoded identity",
    "physical device mutation misses GPU identity",
    "frame mutation misses workspace identity",
    "no second decoded LRU"
)) {
    Assert-Condition ($testText.Contains($required)) "Cache identity test marker is missing: $required"
}
foreach ($forbidden in @("unordered_map", "std::map", "evict", "retained_decoded")) {
    Assert-Condition (-not $sourceText.Contains($forbidden)) "Identity-only source acquired cache ownership: $forbidden"
}

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
try {
    & $CMakeExecutable -S $nativeSource -B $buildRoot -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
    if ($LASTEXITCODE -ne 0) {
        throw "Cache identity contract configure failed."
    }

    $graph = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $buildRoot "gdspatial-target-graph.txt") -Encoding utf8) {
        $pair = $line.Split("=", 2)
        if ($pair.Count -eq 2) {
            $graph[$pair[0]] = $pair[1]
        }
    }
    Assert-Condition ($graph["cache_identity_contract_id"] -eq $manifest.contract_id) "Target graph cache identity changed."
    Assert-Condition ($graph["cache_identity_key_encoding"] -eq $manifest.key_encoding) "Target graph key encoding changed."
    Assert-Condition ($graph["cache_identity_max_component_bytes"] -eq "32768") "Target graph component limit changed."
    Assert-Condition ($graph["cache_identity_max_key_bytes"] -eq "262144") "Target graph key limit changed."
    Assert-Condition ($graph["cache_identity_max_viewport_dimension"] -eq "16384") "Target graph viewport limit changed."
    Assert-Condition ($graph["cache_identity_max_subview_count"] -eq "32") "Target graph subview limit changed."
    Assert-Condition ($graph["cache_identity_decoded_lru_owner"] -eq "cesium_native") "Target graph introduced a second decoded LRU."
    Assert-Condition ($graph["cache_identity_gpu_allocation_owner"] -eq "registered_feature_adapter") "Target graph GPU owner changed."
    Assert-Condition ($graph["cache_identity_gpu_charge_scope"] -eq "once_per_rendering_device") "Target graph GPU charge scope changed."
    Assert-Condition ($graph["cache_identity_workspace_owner"] -eq "explicit_view_context") "Target graph workspace owner changed."
    Assert-Condition ($graph["cache_identity_test_target"] -eq $manifest.test_target) "Target graph omitted the cache identity test."

    & $CMakeExecutable --build $buildRoot --target $manifest.test_target
    if ($LASTEXITCODE -ne 0) {
        throw "Cache identity contract build failed."
    }
    $testExecutable = Join-Path $buildRoot "$($manifest.test_target).exe"
    Assert-Condition (Test-Path -LiteralPath $testExecutable -PathType Leaf) "Cache identity test executable is missing."
    & $testExecutable
    if ($LASTEXITCODE -ne 0) {
        throw "Cache identity contract executable failed."
    }
    $checks += 36
}
finally {
    if (Test-Path -LiteralPath $runRoot) {
        $resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
        $resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
        if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove unexpected cache identity validation directory: $resolvedRunRoot"
        }
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force
    }
}

Write-Host "[gdspatial-cache-identity] PASS ($checks checks; layered exact identity; no second decoded LRU)"
