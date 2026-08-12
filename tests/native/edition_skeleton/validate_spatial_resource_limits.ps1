[CmdletBinding()]
param([string]$CMakeExecutable = "cmake")

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$policyPath = Join-Path $repositoryRoot "native\contracts\spatial-core-accessor-policy-v1.json"
$profileSourcePath = Join-Path $repositoryRoot "native\src\core\core_tileset_profile_admission.cpp"
$profileTestPath = Join-Path $repositoryRoot "native\tests\core_tileset_profile_admission_test.cpp"
$httpSourcePath = Join-Path $repositoryRoot "native\src\core\godot_http_asset_accessor.cpp"
$httpTestPath = Join-Path $repositoryRoot "native\tests\godot_http_accessor_smoke.cpp"
$guardHeaderPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_decompression_guard.h"
$guardSourcePath = Join-Path $repositoryRoot "native\src\core\spatial_decompression_guard.cpp"
$guardTestPath = Join-Path $repositoryRoot "native\tests\spatial_decompression_guard_test.cpp"
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\resource-limits"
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

$policy = Get-Content -LiteralPath $policyPath -Raw -Encoding utf8 | ConvertFrom-Json
Assert-Condition ($policy.policy_id -eq "spatial-core-accessor-threat-model-v1" -and $policy.status -eq "frozen_technical_policy") "Unexpected accessor policy."
Assert-Condition ([long]$policy.origin_policy.max_redirects -eq 5) "Redirect limit changed."
Assert-Condition ([long]$policy.resource_limits.max_external_tileset_depth -eq 8) "External depth limit changed."
Assert-Condition ([long]$policy.resource_limits.max_external_tileset_count -eq 256) "External count limit changed."
Assert-Condition ([long]$policy.resource_limits.max_json_depth -eq 64) "JSON depth limit changed."
Assert-Condition ([long]$policy.resource_limits.max_json_nodes -eq 1000000) "JSON node limit changed."
Assert-Condition ([long]$policy.resource_limits.max_process_inflight_raw_bytes -eq 1073741824) "In-flight raw limit changed."
Assert-Condition ([long]$policy.resource_limits.max_single_content_response_bytes -eq 536870912) "Response byte limit changed."
Assert-Condition ([long]$policy.resource_limits.max_decompressed_bytes_per_content -eq 2147483648) "Decompressed byte limit changed."
Assert-Condition ([long]$policy.resource_limits.max_compression_ratio -eq 200) "Compression ratio limit changed."

foreach ($path in @(
    $profileSourcePath,
    $profileTestPath,
    $httpSourcePath,
    $httpTestPath,
    $guardHeaderPath,
    $guardSourcePath,
    $guardTestPath
)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Resource-limit artifact is missing: $path"
}

$profileSource = Get-Content -LiteralPath $profileSourcePath -Raw -Encoding utf8
$profileTest = Get-Content -LiteralPath $profileTestPath -Raw -Encoding utf8
$httpSource = Get-Content -LiteralPath $httpSourcePath -Raw -Encoding utf8
$httpTest = Get-Content -LiteralPath $httpTestPath -Raw -Encoding utf8
$guardHeader = Get-Content -LiteralPath $guardHeaderPath -Raw -Encoding utf8
$guardSource = Get-Content -LiteralPath $guardSourcePath -Raw -Encoding utf8
$guardTest = Get-Content -LiteralPath $guardTestPath -Raw -Encoding utf8

foreach ($required in @(
    "documents.size() > max_external_count + 1",
    "target_depth > max_external_depth",
    "nodes_ > max_json_nodes",
    "depth_ > max_json_depth"
)) {
    Assert-Condition ($profileSource.Contains($required)) "Profile limit enforcement is missing: $required"
}
foreach ($required in @(
    "external document count is rejected before parsing inputs",
    "external depth greater than eight is rejected",
    "JSON depth is rejected before the Cesium object reader",
    "JSON node count greater than one million is rejected before materialization"
)) {
    Assert-Condition ($profileTest.Contains($required)) "Profile rejection fixture is missing: $required"
}
foreach ($required in @(
    "redirect_count >= max_redirects",
    "bytes > max_single_content_bytes",
    "spatial_raw_byte_budget_try_reserve"
)) {
    Assert-Condition ($httpSource.Contains($required)) "HTTP limit enforcement is missing: $required"
}
foreach ($required in @(
    "GDSPATIAL_HTTP_REDIRECT_LIMIT",
    "GDSPATIAL_HTTP_SINGLE_CONTENT_LIMIT",
    "GDSPATIAL_HTTP_PROCESS_RAW_BUDGET"
)) {
    Assert-Condition ($httpTest.Contains($required)) "HTTP rejection fixture is missing: $required"
}
foreach ($required in @(
    "SpatialDecompressionGuard",
    "admit_output_chunk",
    "partial_output_publish_allowed"
)) {
    Assert-Condition ($guardHeader.Contains($required)) "Decompression guard contract is missing: $required"
}
foreach ($required in @(
    "max_decompressed_bytes - admitted_output_bytes_",
    "candidate > maximum_output_for_input_",
    "SpatialDecompressionResult::compression_ratio_limit"
)) {
    Assert-Condition ($guardSource.Contains($required)) "Decompression guard enforcement is missing: $required"
}
foreach ($required in @(
    "one byte over ratio rejected",
    "one byte over decompressed ceiling rejected",
    "integer-overflow-sized chunk rejected before addition",
    "over-limit output is not admitted"
)) {
    Assert-Condition ($guardTest.Contains($required)) "Decompression rejection fixture is missing: $required"
}

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
try {
    & $CMakeExecutable -S $nativeSource -B $buildRoot -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
    if ($LASTEXITCODE -ne 0) {
        throw "Resource-limit contract configure failed."
    }
    $graph = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $buildRoot "gdspatial-target-graph.txt") -Encoding utf8) {
        $pair = $line.Split("=", 2)
        if ($pair.Count -eq 2) {
            $graph[$pair[0]] = $pair[1]
        }
    }
    Assert-Condition ($graph["https_accessor_max_redirects"] -eq "5") "Target graph redirect limit changed."
    Assert-Condition ($graph["tileset_profile_max_external_depth"] -eq "8") "Target graph external depth changed."
    Assert-Condition ($graph["tileset_profile_max_external_count"] -eq "256") "Target graph external count changed."
    Assert-Condition ($graph["tileset_profile_max_json_depth"] -eq "64") "Target graph JSON depth changed."
    Assert-Condition ($graph["tileset_profile_max_json_nodes"] -eq "1000000") "Target graph JSON node count changed."
    Assert-Condition ($graph["res_accessor_max_process_inflight_raw_bytes"] -eq "1073741824") "Target graph in-flight raw limit changed."
    Assert-Condition ($graph["res_accessor_max_single_content_bytes"] -eq "536870912") "Target graph response limit changed."
    Assert-Condition ($graph["decompression_max_output_bytes"] -eq "2147483648") "Target graph decompressed limit changed."
    Assert-Condition ($graph["decompression_max_ratio"] -eq "200") "Target graph compression ratio changed."
    Assert-Condition ($graph["decompression_guard_test_target"] -eq "gdspatial_decompression_guard_test") "Target graph omitted decompression test."

    & $CMakeExecutable --build $buildRoot --target gdspatial_decompression_guard_test
    if ($LASTEXITCODE -ne 0) {
        throw "Decompression guard build failed."
    }
    $testExecutable = Join-Path $buildRoot "gdspatial_decompression_guard_test.exe"
    Assert-Condition (Test-Path -LiteralPath $testExecutable -PathType Leaf) "Decompression guard executable is missing."
    & $testExecutable
    if ($LASTEXITCODE -ne 0) {
        throw "Decompression guard executable failed."
    }
    $checks += 17
}
finally {
    if (Test-Path -LiteralPath $runRoot) {
        $resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
        $resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
        if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove unexpected resource-limit validation directory: $resolvedRunRoot"
        }
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force
    }
}

Write-Host "[gdspatial-resource-limits] PASS ($checks checks; independent rejection fixtures; bounded decompression)"
