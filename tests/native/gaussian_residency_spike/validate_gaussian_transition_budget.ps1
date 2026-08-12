param(
    [string]$CMakeExecutable = "cmake",
    [string]$CTestExecutable = "ctest",
    [string]$PythonExecutable = "python"
)

$ErrorActionPreference = "Stop"
$scriptRoot = $PSScriptRoot
$repoRoot = (Resolve-Path (Join-Path $scriptRoot "..\..\..")).Path
$nativeRoot = Join-Path $repoRoot "native"
$artifactRoot = Join-Path $repoRoot "tests\.artifacts\gaussian-transition-budget"
$buildRoot = Join-Path $artifactRoot "windows-build"
$editionBuildRoot = Join-Path $artifactRoot "windows-edition-build"
$summaryPath = Join-Path $artifactRoot "windows-summary.json"
$validator = Join-Path $scriptRoot "validate_transition_budget_fixture.py"
$fixture = Join-Path $scriptRoot "fixtures\transition_budget_manifest.json"
$header = Join-Path $nativeRoot "include\gdspatial\experimental\gaussian_transition_budget_prototype.h"
$source = Join-Path $nativeRoot "src\experimental\gaussian_transition_budget_prototype.cpp"
$test = Join-Path $nativeRoot "tests\gaussian_transition_budget_prototype_test.cpp"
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
    $validator,
    $fixture,
    $header,
    $source,
    $test,
    $cmakePath
)) {
    Assert-Condition (Test-Path -LiteralPath $required -PathType Leaf) "Required transition-budget input is missing: $required"
}

New-Item -ItemType Directory -Path $artifactRoot -Force | Out-Null
$fixtureOutput = @(& $PythonExecutable $validator 2>&1)
$fixtureExit = $LASTEXITCODE
$fixtureOutput | Set-Content -LiteralPath (Join-Path $artifactRoot "fixture-validation.log") -Encoding UTF8
Assert-Condition ($fixtureExit -eq 0) "Transition-budget fixture validation failed."
$fixtureResult = ($fixtureOutput | Select-Object -Last 1).ToString() | ConvertFrom-Json
Assert-Condition ([bool]$fixtureResult.ok) "Transition-budget fixture result is not PASS."

& $CMakeExecutable -S $nativeRoot -B $buildRoot -G Ninja `
    -DGDSPATIAL_EDITION=complete `
    -DGDSPATIAL_CONTRACT_ONLY=ON `
    -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
if ($LASTEXITCODE -ne 0) {
    throw "Transition-budget configure failed."
}
$graph = Read-TargetGraph -BuildDirectory $buildRoot
Assert-Condition ($graph["gaussian_transition_budget_status"] -eq "experimental_spike_only") "Transition-budget status changed."
Assert-Condition ($graph["gaussian_transition_budget_public_classdb_api"] -eq "OFF") "Transition-budget prototype exposed ClassDB."
Assert-Condition ($graph["gaussian_transition_budget_edition_linkage"] -eq "OFF") "Transition-budget prototype entered an Edition."
Assert-Condition ($graph["gaussian_transition_budget_accounting"] -eq "mutually_exclusive_stage_ledger") "Transition-budget accounting contract changed."
Assert-Condition ($graph["gaussian_transition_budget_reserve"] -eq "ceiling_not_physical_bytes") "Transition reserve was redefined as physical bytes."
Assert-Condition ($graph["gaussian_transition_budget_test_target"] -eq "gdspatial_gaussian_transition_budget_test") "Transition-budget test target is missing."
Assert-Condition (-not $graph["static_targets"].Contains("gdspatial_gaussian_residency_prototype_spike")) "Experimental spike entered static Edition targets."
Assert-Condition (-not $graph["feature_targets"].Contains("gdspatial_gaussian_residency_prototype_spike")) "Experimental spike entered feature targets."

& $CMakeExecutable --build $buildRoot --target gdspatial_gaussian_transition_budget_test
if ($LASTEXITCODE -ne 0) {
    throw "Transition-budget build failed."
}
$testExecutable = Join-Path $buildRoot "gdspatial_gaussian_transition_budget_test.exe"
Assert-Condition (Test-Path -LiteralPath $testExecutable -PathType Leaf) "Transition-budget executable is missing."
$runOutput = @(& $testExecutable 2>&1)
$runExit = $LASTEXITCODE
$runOutput | Set-Content -LiteralPath (Join-Path $artifactRoot "windows-run.log") -Encoding UTF8
Assert-Condition ($runExit -eq 0) "Transition-budget executable failed."
$resultLine = ($runOutput | Select-Object -Last 1).ToString()
Assert-Condition ($resultLine.Contains("Gaussian transition budget spike: PASS")) "Transition-budget PASS line is missing."
Assert-Condition ($resultLine.Contains("required_device_peak=13571616")) "Required device peak changed."
Assert-Condition ($resultLine.Contains("required_transition_reserve=12228608")) "Required transition reserve changed."
Assert-Condition ($resultLine.Contains("total_minus_one=BUDGET_EXCEEDED")) "Total minus-one gate changed."
Assert-Condition ($resultLine.Contains("reserve_minus_one=BUDGET_EXCEEDED")) "Reserve minus-one gate changed."

& $CTestExecutable --test-dir $buildRoot `
    --output-on-failure `
    -R "^gdspatial_gaussian_transition_budget$"
if ($LASTEXITCODE -ne 0) {
    throw "Transition-budget CTest gate failed."
}

& $CMakeExecutable -S $nativeRoot -B $editionBuildRoot -G Ninja `
    -DGDSPATIAL_EDITION=complete `
    -DGDSPATIAL_CONTRACT_ONLY=ON `
    -DGDSPATIAL_BUILD_SKELETON_TESTS=OFF
if ($LASTEXITCODE -ne 0) {
    throw "Transition-budget Edition-exclusion configure failed."
}
$editionGraph = Read-TargetGraph -BuildDirectory $editionBuildRoot
Assert-Condition ($editionGraph["gaussian_transition_budget_test_target"] -eq "") "Transition-budget test survived with skeleton tests disabled."
$availableTargets = (& $CMakeExecutable --build $editionBuildRoot --target help 2>&1) -join "`n"
Assert-Condition (-not $availableTargets.Contains("gdspatial_gaussian_residency_prototype_spike")) "Experimental spike library exists in the Edition-only graph."
Assert-Condition (-not $availableTargets.Contains("gdspatial_gaussian_transition_budget_test")) "Transition-budget test exists in the Edition-only graph."

$summary = [ordered]@{
    schema = "gdspatial-gaussian-transition-budget-summary-v1"
    captured_at = (Get-Date).ToUniversalTime().ToString("o")
    platform = "windows_x86_64"
    ok = $true
    verdict = "PASS"
    scope = "DG-5A Section 5 deterministic transition accounting and admission oracle; no production renderer linkage."
    result_line = $resultLine
    fixture = $fixtureResult
    boundaries = [ordered]@{
        exact_total_device_budget = [uint64]$fixtureResult.required_device_peak_bytes
        exact_transition_reserve_limit = [uint64]$fixtureResult.required_transition_reserve_bytes
        exact_result = "ACCEPTED"
        total_minus_one_result = "BUDGET_EXCEEDED"
        reserve_minus_one_result = "BUDGET_EXCEEDED"
    }
    target_boundary = [ordered]@{
        status = $graph["gaussian_transition_budget_status"]
        public_classdb_api = $false
        edition_linkage = $false
        accounting = $graph["gaussian_transition_budget_accounting"]
        reserve = $graph["gaussian_transition_budget_reserve"]
        skeleton_tests_off_library_present = $availableTargets.Contains("gdspatial_gaussian_residency_prototype_spike")
        skeleton_tests_off_test_present = $availableTargets.Contains("gdspatial_gaussian_transition_budget_test")
    }
    hashes = [ordered]@{
        fixture_sha256 = (Get-FileHash -LiteralPath $fixture -Algorithm SHA256).Hash.ToLowerInvariant()
        header_sha256 = (Get-FileHash -LiteralPath $header -Algorithm SHA256).Hash.ToLowerInvariant()
        source_sha256 = (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash.ToLowerInvariant()
        test_sha256 = (Get-FileHash -LiteralPath $test -Algorithm SHA256).Hash.ToLowerInvariant()
        executable_sha256 = (Get-FileHash -LiteralPath $testExecutable -Algorithm SHA256).Hash.ToLowerInvariant()
        cmake_sha256 = (Get-FileHash -LiteralPath $cmakePath -Algorithm SHA256).Hash.ToLowerInvariant()
    }
}
$summary | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $summaryPath -Encoding UTF8
Write-Host "[gdspatial-gaussian-transition-budget] PASS (44 checks; exact/+0 accepted; total/-1 and reserve/-1 rejected)"
Write-Host "[gdspatial-gaussian-transition-budget] Summary: $summaryPath"
