[CmdletBinding()]
param([string]$CMakeExecutable = "cmake")

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$manifestPath = Join-Path $repositoryRoot "native\contracts\spatial-core-only-integration-contract.json"
$capabilityPath = Join-Path $repositoryRoot "native\contracts\spatial-streaming-core-capability.json"
$testPath = Join-Path $repositoryRoot "native\tests\core_only_integration_test.cpp"
$cmakePath = Join-Path $repositoryRoot "native\CMakeLists.txt"
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\spatial-core-only-integration"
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
$capability = Get-Content -LiteralPath $capabilityPath -Raw -Encoding utf8 | ConvertFrom-Json
Assert-Condition ($manifest.schema_version -eq "gdspatial-spatial-core-only-integration-contract-v1") "Unexpected Core-only integration schema."
Assert-Condition ($manifest.contract_id -eq "gdspatial.core.headless_integration.internal.v1") "Unexpected Core-only integration identity."
Assert-Condition ($manifest.status -eq "technical_preview_internal_contract") "Core-only integration must remain internal technical preview."
Assert-Condition ($manifest.public_classdb_api -eq $false) "Core-only integration entered public ClassDB."
Assert-Condition ($manifest.execution.headless -eq $true) "Core-only integration is not headless."
Assert-Condition ((@($manifest.execution.linked_targets) -join ",") -eq "gdspatial_core") "Core-only integration links a non-Core target."
Assert-Condition (@($manifest.execution.compiled_feature_targets).Count -eq 0) "Core-only integration compiled a product feature target."
Assert-Condition ((@($manifest.missing_feature.content_kinds) -join ",") -eq "gaussian,mesh_3d_tiles") "Missing-feature matrix changed."
Assert-Condition ($manifest.missing_feature.result -eq "MISSING_FEATURE") "Missing feature is not explicit."
Assert-Condition ($manifest.missing_feature.render_ready_allowed -eq $false) "Missing feature can become render-ready."
Assert-Condition ($manifest.missing_feature.ancestor_retained -eq $true) "Missing feature no longer retains its ancestor."
Assert-Condition ($manifest.fake_adapter_completion.upload_completion -eq "explicit_test_trigger") "Fake completion is not explicitly delayed."
Assert-Condition ($manifest.fake_adapter_completion.decode_or_submission_implies_ready -eq $false) "Decode/submission incorrectly implies readiness."
Assert-Condition ($manifest.fake_adapter_completion.stale_completion_result -eq "STALE_GENERATION") "Stale completion result changed."
Assert-Condition ($manifest.fake_adapter_completion.matching_owner_and_generation_required -eq $true) "Completion owner/generation matching was weakened."
Assert-Condition ($manifest.fake_adapter_completion.frame_boundary_required -eq $true) "Frame-boundary publication was disabled."
Assert-Condition ($manifest.fake_adapter_completion.replace_retains_ancestor_while_incomplete -eq $true) "REPLACE fallback behavior changed."
Assert-Condition ($manifest.fake_adapter_completion.add_retains_parent_after_child_ready -eq $true) "ADD parent behavior changed."
Assert-Condition ($manifest.test_target -eq "gdspatial_core_only_integration_test") "Core-only integration target changed."
Assert-Condition ($manifest.ctest_name -eq "gdspatial_core_only_integration") "Core-only integration CTest name changed."

Assert-Condition ($capability.core_only_integration_contract.id -eq $manifest.contract_id) "Core capability references a different integration contract."
Assert-Condition ($capability.core_only_integration_contract.manifest -eq "native/contracts/spatial-core-only-integration-contract.json") "Core capability integration manifest changed."
Assert-Condition ($capability.core_only_integration_contract.compiled_feature_targets -eq $false) "Core capability claims a compiled feature target."
Assert-Condition ($capability.core_only_integration_contract.test_target -eq $manifest.test_target) "Core capability integration target disagrees."

$test = Get-Content -LiteralPath $testPath -Raw -Encoding utf8
$cmake = Get-Content -LiteralPath $cmakePath -Raw -Encoding utf8
foreach ($required in @(
    "CoreOnlyFakeAdapter", "FakeContentKind::gaussian", "FakeContentKind::mesh_3d_tiles",
    "SpatialTelemetryErrorCategory::missing_feature",
    "Core-only Gaussian content fails closed and never becomes ready",
    "Core-only Mesh content fails closed and never becomes ready",
    "REPLACE retains its ancestor while upload completion is delayed",
    "stale and wrong-owner callbacks cannot publish readiness",
    "matching REPLACE completion publishes only at a frame boundary",
    "ADD retains its parent while upload completion is delayed",
    "matching ADD completion publishes the child and retains its parent"
)) {
    Assert-Condition ($test.Contains($required)) "Core-only integration fixture is missing: $required"
}
foreach ($forbidden in @("<godot_cpp/", "<Cesium", "gdspatial::gaussian", "gdspatial::mesh")) {
    Assert-Condition (-not $test.Contains($forbidden)) "Core-only integration acquired a product dependency: $forbidden"
}
Assert-Condition ($cmake.Contains('target_link_libraries(') -and $cmake.Contains('GDSPATIAL_CORE_ONLY_INTEGRATION_TEST_TARGET_NAME')) "Core-only integration target is not declared."
Assert-Condition ($cmake.Contains('Core-only integration must link exactly gdspatial::core.')) "CMake does not enforce the exact Core-only link boundary."
Assert-Condition ($cmake.Contains('core_only_integration_feature_targets=none')) "Target graph does not expose the no-feature boundary."

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
try {
    & $CMakeExecutable -S $nativeSource -B $buildRoot -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
    if ($LASTEXITCODE -ne 0) {
        throw "Core-only integration configure failed."
    }

    $graph = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $buildRoot "gdspatial-target-graph.txt") -Encoding utf8) {
        $pair = $line.Split("=", 2)
        if ($pair.Count -eq 2) {
            $graph[$pair[0]] = $pair[1]
        }
    }
    Assert-Condition ($graph["core_only_integration_id"] -eq $manifest.contract_id) "Target graph integration identity changed."
    Assert-Condition ($graph["core_only_integration_headless"] -eq "ON") "Target graph integration is not headless."
    Assert-Condition ($graph["core_only_integration_link_targets"] -eq "gdspatial_core") "Target graph integration links non-Core targets."
    Assert-Condition ($graph["core_only_integration_feature_targets"] -eq "none") "Target graph integration acquired feature targets."
    Assert-Condition ($graph["core_only_integration_missing_feature"] -eq "MISSING_FEATURE") "Target graph missing-feature result changed."
    Assert-Condition ($graph["core_only_integration_missing_render_ready"] -eq "OFF") "Target graph permits missing content readiness."
    Assert-Condition ($graph["core_only_integration_completion_trigger"] -eq "explicit_test_trigger") "Target graph completion is not delayed."
    Assert-Condition ($graph["core_only_integration_stale_completion"] -eq "STALE_GENERATION") "Target graph stale result changed."
    Assert-Condition ($graph["core_only_integration_frame_boundary"] -eq "ON") "Target graph omitted frame publication."
    Assert-Condition ($graph["core_only_integration_test_target"] -eq $manifest.test_target) "Target graph omitted the integration executable."

    & $CMakeExecutable --build $buildRoot --target $manifest.test_target
    if ($LASTEXITCODE -ne 0) {
        throw "Core-only integration build failed."
    }
    & ctest --test-dir $buildRoot -R "^$($manifest.ctest_name)$" --output-on-failure
    if ($LASTEXITCODE -ne 0) {
        throw "Core-only integration test failed."
    }
}
finally {
    if (Test-Path -LiteralPath $runRoot) {
        $resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
        $resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
        if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove unexpected Core-only integration directory: $resolvedRunRoot"
        }
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force
    }
}

Write-Host "[gdspatial-core-only-integration] PASS ($checks checks; no feature targets; missing/stale fail closed)"
