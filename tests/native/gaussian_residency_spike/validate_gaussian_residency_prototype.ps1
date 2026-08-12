param(
    [string]$CMakeExecutable = "cmake",
    [string]$CTestExecutable = "ctest",
    [string]$PythonExecutable = "python"
)

$ErrorActionPreference = "Stop"
$scriptRoot = $PSScriptRoot
$repoRoot = (Resolve-Path (Join-Path $scriptRoot "..\..\..")).Path
$nativeRoot = Join-Path $repoRoot "native"
$artifactRoot = Join-Path $repoRoot "tests\.artifacts\gaussian-residency-prototype"
$buildRoot = Join-Path $artifactRoot "build"
$editionBuildRoot = Join-Path $artifactRoot "edition-build"
$summaryPath = Join-Path $artifactRoot "summary.json"
$topologyValidator = Join-Path $scriptRoot "validate_topology_fixture.py"
$headerPath = Join-Path $nativeRoot "include\gdspatial\experimental\gaussian_residency_prototype.h"
$sourcePath = Join-Path $nativeRoot "src\experimental\gaussian_residency_prototype.cpp"
$testPath = Join-Path $nativeRoot "tests\gaussian_residency_prototype_test.cpp"
$cmakePath = Join-Path $nativeRoot "CMakeLists.txt"

function Assert-Condition {
    param(
        [bool]$Condition,
        [string]$Message
    )
    if (-not $Condition) {
        throw $Message
    }
}

function Read-TargetGraph {
    param([string]$BuildDirectory)
    $path = Join-Path $BuildDirectory "gdspatial-target-graph.txt"
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Target graph is missing: $path"
    $values = @{}
    foreach ($line in Get-Content -LiteralPath $path) {
        if ($line -match "^([^=]+)=(.*)$") {
            $values[$matches[1]] = $matches[2]
        }
    }
    return $values
}

foreach ($required in @(
    $topologyValidator,
    $headerPath,
    $sourcePath,
    $testPath,
    $cmakePath
)) {
    Assert-Condition (Test-Path -LiteralPath $required -PathType Leaf) "Required prototype input is missing: $required"
}

New-Item -ItemType Directory -Path $artifactRoot -Force | Out-Null

& $PythonExecutable $topologyValidator
if ($LASTEXITCODE -ne 0) {
    throw "Topology fixture validation failed."
}

& $CMakeExecutable -S $nativeRoot -B $buildRoot -G Ninja `
    -DGDSPATIAL_EDITION=complete `
    -DGDSPATIAL_CONTRACT_ONLY=ON `
    -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
if ($LASTEXITCODE -ne 0) {
    throw "Prototype configure failed."
}
$graph = Read-TargetGraph -BuildDirectory $buildRoot
Assert-Condition ($graph["gaussian_residency_prototype_status"] -eq "experimental_spike_only") "Prototype status changed."
Assert-Condition ($graph["gaussian_residency_prototype_public_classdb_api"] -eq "OFF") "Prototype exposed ClassDB."
Assert-Condition ($graph["gaussian_residency_prototype_edition_linkage"] -eq "OFF") "Prototype entered an Edition."
Assert-Condition ($graph["gaussian_residency_prototype_gpu_completion"] -eq "CPU_ORACLE_ONLY") "Prototype overclaimed GPU completion."
Assert-Condition ($graph["gaussian_residency_prototype_test_target"] -eq "gdspatial_gaussian_residency_prototype_test") "Prototype test target is missing."
Assert-Condition (-not $graph["static_targets"].Contains("gdspatial_gaussian_residency_prototype_spike")) "Prototype entered static Edition targets."
Assert-Condition (-not $graph["feature_targets"].Contains("gdspatial_gaussian_residency_prototype_spike")) "Prototype entered feature targets."

& $CMakeExecutable --build $buildRoot --target gdspatial_gaussian_residency_prototype_test
if ($LASTEXITCODE -ne 0) {
    throw "Prototype build failed."
}
$testExecutable = Join-Path $buildRoot "gdspatial_gaussian_residency_prototype_test.exe"
Assert-Condition (Test-Path -LiteralPath $testExecutable -PathType Leaf) "Prototype executable is missing."
$runOutput = @(& $testExecutable 2>&1)
$runExit = $LASTEXITCODE
$runOutput | Set-Content -LiteralPath (Join-Path $artifactRoot "run.log") -Encoding UTF8
Assert-Condition ($runExit -eq 0) "Prototype executable failed."
$resultLine = $runOutput | Where-Object { $_.ToString().StartsWith("{") } | Select-Object -Last 1
Assert-Condition (-not [string]::IsNullOrWhiteSpace($resultLine)) "Prototype JSON result is missing."
$result = $resultLine | ConvertFrom-Json
Assert-Condition ([bool]$result.ok) "Prototype result is not PASS."

& $CTestExecutable --test-dir $buildRoot `
    --output-on-failure `
    -R "^gdspatial_gaussian_residency_prototype$"
if ($LASTEXITCODE -ne 0) {
    throw "Prototype CTest gate failed."
}

& $CMakeExecutable -S $nativeRoot -B $editionBuildRoot -G Ninja `
    -DGDSPATIAL_EDITION=complete `
    -DGDSPATIAL_CONTRACT_ONLY=ON `
    -DGDSPATIAL_BUILD_SKELETON_TESTS=OFF
if ($LASTEXITCODE -ne 0) {
    throw "Edition-exclusion configure failed."
}
$editionGraph = Read-TargetGraph -BuildDirectory $editionBuildRoot
Assert-Condition ($editionGraph["gaussian_residency_prototype_test_target"] -eq "") "Prototype test survived with skeleton tests disabled."
$availableTargets = (& $CMakeExecutable --build $editionBuildRoot --target help 2>&1) -join "`n"
Assert-Condition (-not $availableTargets.Contains("gdspatial_gaussian_residency_prototype_spike")) "Prototype library exists in the Edition-only graph."
Assert-Condition (-not $availableTargets.Contains("gdspatial_gaussian_residency_prototype_test")) "Prototype test exists in the Edition-only graph."

$summary = [ordered]@{
    schema = "gdspatial-gaussian-residency-prototype-summary-v1"
    captured_at = (Get-Date).ToUniversalTime().ToString("o")
    ok = $true
    verdict = "PASS"
    scope = "DG-5A Section 3 CPU-side one-device/two-world/two-view residency ownership oracle; no GPU completion claim."
    result = $result
    topology_manifest_sha256 = (Get-FileHash -LiteralPath (Join-Path $scriptRoot "fixtures\topology_manifest.json") -Algorithm SHA256).Hash.ToLowerInvariant()
    implementation = [ordered]@{
        header_sha256 = (Get-FileHash -LiteralPath $headerPath -Algorithm SHA256).Hash.ToLowerInvariant()
        source_sha256 = (Get-FileHash -LiteralPath $sourcePath -Algorithm SHA256).Hash.ToLowerInvariant()
        test_sha256 = (Get-FileHash -LiteralPath $testPath -Algorithm SHA256).Hash.ToLowerInvariant()
        cmake_sha256 = (Get-FileHash -LiteralPath $cmakePath -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    target_boundary = [ordered]@{
        status = $graph["gaussian_residency_prototype_status"]
        public_classdb_api = $false
        edition_linkage = $false
        gpu_completion = $graph["gaussian_residency_prototype_gpu_completion"]
        skeleton_tests_off_library_present = $availableTargets.Contains("gdspatial_gaussian_residency_prototype_spike")
        skeleton_tests_off_test_present = $availableTargets.Contains("gdspatial_gaussian_residency_prototype_test")
    }
}
$summary | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $summaryPath -Encoding UTF8
Write-Host "[gdspatial-gaussian-residency-prototype] PASS ($($result.checks)/$($result.checks) checks; 10 topology stages; Edition linkage OFF)"
Write-Host "[gdspatial-gaussian-residency-prototype] Summary: $summaryPath"
