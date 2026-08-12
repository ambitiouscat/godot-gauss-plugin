[CmdletBinding()]
param([string]$CMakeExecutable = "cmake")

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$manifestPath = Join-Path $repositoryRoot "native\contracts\spatial-core-ownership-contract.json"
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\spatial-core-ownership"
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
Assert-Condition ($manifest.schema_version -eq "gdspatial-spatial-ownership-contract-v1") "Unexpected ownership schema."
Assert-Condition ($manifest.status -eq "technical_preview_internal_contract") "Ownership contract must remain internal technical preview."
Assert-Condition ($manifest.public_classdb_api -eq $false) "Ownership contract must not expose public ClassDB API yet."
Assert-Condition ($manifest.process_owner_id -eq 1) "Exactly one process owner identity is required."
Assert-Condition ((@($manifest.hierarchy) -join ",") -eq "process,rendering_device,world,tileset_or_view") "Ownership hierarchy changed."
Assert-Condition ($manifest.parent_rules.rendering_device -eq "process") "Device parent rule changed."
Assert-Condition ($manifest.parent_rules.world -eq "rendering_device") "World parent rule changed."
Assert-Condition ($manifest.parent_rules.tileset -eq "world") "Tileset parent rule changed."
Assert-Condition ($manifest.parent_rules.view -eq "world") "View parent rule changed."
Assert-Condition ($manifest.selection_authority -eq "cesium_native") "Cesium selection authority changed."
Assert-Condition ($manifest.decoded_tile_lru_owner -eq "cesium_native") "Core must not add a second decoded-tile LRU."
Assert-Condition ($manifest.device_arena_owner -eq "registered_feature_adapter") "Core must not own feature device arenas."
Assert-Condition ($manifest.cardinality.process_per_binary -eq 1) "Process cardinality changed."
Assert-Condition ($manifest.cardinality.device_domain_per_rendering_device -eq 1) "Device cardinality changed."
Assert-Condition ($manifest.cardinality.world_runtime_per_world_and_device -eq 1) "World cardinality changed."
Assert-Condition ($manifest.cardinality.cesium_tileset_per_tileset_instance -eq 1) "Cesium tileset cardinality changed."
Assert-Condition ($manifest.cardinality.composite_prepare_owner_per_tileset_instance -eq 1) "Composite owner cardinality changed."

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
try {
    & $CMakeExecutable -S $nativeSource -B $buildRoot -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
    if ($LASTEXITCODE -ne 0) {
        throw "Ownership contract configure failed."
    }

    $graph = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $buildRoot "gdspatial-target-graph.txt") -Encoding utf8) {
        $pair = $line.Split("=", 2)
        if ($pair.Count -eq 2) {
            $graph[$pair[0]] = $pair[1]
        }
    }
    Assert-Condition ($graph["ownership_contract_id"] -eq "gdspatial.spatial_core.ownership.internal.v1") "Target graph ownership ID changed."
    Assert-Condition ($graph["ownership_process_owner_id"] -eq "1") "Target graph process owner changed."
    Assert-Condition ($graph["ownership_test_target"] -eq "gdspatial_ownership_contract_test") "Target graph omitted the ownership test."

    & $CMakeExecutable --build $buildRoot --target gdspatial_ownership_contract_test
    if ($LASTEXITCODE -ne 0) {
        throw "Ownership contract build failed."
    }
    $testExecutable = Join-Path $buildRoot "gdspatial_ownership_contract_test.exe"
    Assert-Condition (Test-Path -LiteralPath $testExecutable -PathType Leaf) "Ownership test executable is missing."
    & $testExecutable
    if ($LASTEXITCODE -ne 0) {
        throw "Ownership contract executable failed."
    }
    $checks += 47
}
finally {
    if (Test-Path -LiteralPath $runRoot) {
        $resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
        $resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
        if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove unexpected ownership validation directory: $resolvedRunRoot"
        }
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force
    }
}

Write-Host "[gdspatial-ownership] PASS ($checks checks; internal hierarchy; no public ClassDB API)"
