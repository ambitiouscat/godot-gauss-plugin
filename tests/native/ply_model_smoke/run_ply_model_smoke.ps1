param(
    [string]$CesiumNativeDirectory = "",
    [string]$KhrCandidateDirectory = "",
    [string]$VcpkgInstalledTripletDirectory = "",
    [string]$Generator = "Visual Studio 17 2022"
)

$ErrorActionPreference = "Stop"
$sourceRoot = $PSScriptRoot
$repoRoot = (Resolve-Path (Join-Path $sourceRoot "..\..\..")).Path
$workspaceRoot = (Resolve-Path (Join-Path $repoRoot "..")).Path
$artifactRoot = Join-Path $repoRoot "tests\.artifacts\ply-model-smoke"
$buildRoot = Join-Path $artifactRoot "build"
$generatedFixtureRoot = Join-Path $artifactRoot "generated-fixtures"
$manifestPath = Join-Path $sourceRoot "fixtures\manifest.json"

if ([string]::IsNullOrWhiteSpace($CesiumNativeDirectory)) {
    $CesiumNativeDirectory = $env:GDGS_CESIUM_NATIVE
}
if ([string]::IsNullOrWhiteSpace($CesiumNativeDirectory)) {
    $CesiumNativeDirectory = Join-Path $workspaceRoot "gaussian-reference\cesium-native"
}
if ([string]::IsNullOrWhiteSpace($KhrCandidateDirectory)) {
    $KhrCandidateDirectory = $env:GDGS_KHR_GAUSSIAN_CANDIDATE
}
if ([string]::IsNullOrWhiteSpace($KhrCandidateDirectory)) {
    $KhrCandidateDirectory = Join-Path $workspaceRoot "gaussian-reference\glTF-khr-candidate"
}
if ([string]::IsNullOrWhiteSpace($VcpkgInstalledTripletDirectory)) {
    $VcpkgInstalledTripletDirectory = $env:GDGS_VCPKG_INSTALLED_TRIPLET
}
if ([string]::IsNullOrWhiteSpace($VcpkgInstalledTripletDirectory)) {
    $cacheRoots = Get-ChildItem -LiteralPath (Join-Path $env:USERPROFILE ".ezvcpkg") -Directory -ErrorAction SilentlyContinue
    $VcpkgInstalledTripletDirectory = $cacheRoots | ForEach-Object {
        Join-Path $_.FullName "installed\x64-windows-static"
    } | Where-Object {
        Test-Path -LiteralPath (Join-Path $_ "share\async++\Async++Config.cmake") -PathType Leaf
    } | Select-Object -First 1
}

foreach ($requiredDirectory in @($CesiumNativeDirectory, $KhrCandidateDirectory, $VcpkgInstalledTripletDirectory)) {
    if ([string]::IsNullOrWhiteSpace($requiredDirectory) -or -not (Test-Path -LiteralPath $requiredDirectory -PathType Container)) {
        throw "Required offline directory not found: $requiredDirectory"
    }
}
$CesiumNativeDirectory = (Resolve-Path -LiteralPath $CesiumNativeDirectory).Path
$KhrCandidateDirectory = (Resolve-Path -LiteralPath $KhrCandidateDirectory).Path
$VcpkgInstalledTripletDirectory = (Resolve-Path -LiteralPath $VcpkgInstalledTripletDirectory).Path

$expectedCesiumCommit = "004a56acdd0bd9c5c1f6142dc5c1264c639d5a83"
$actualCesiumCommit = (git -C $CesiumNativeDirectory rev-parse HEAD).Trim()
if ($actualCesiumCommit -ne $expectedCesiumCommit) {
    throw "cesium-native commit mismatch. Expected $expectedCesiumCommit, got $actualCesiumCommit"
}
$null = git -C $CesiumNativeDirectory diff --quiet --ignore-submodules HEAD --
$cesiumDiffExit = $LASTEXITCODE
if ($cesiumDiffExit -ne 0) {
    throw "Pinned cesium-native tracked content differs from HEAD. Refusing upstream-only smoke."
}

$expectedKhrCommit = "e0ec12ac9a059764d481f7cb6681ebec3d1dc987"
$actualKhrCommit = (git -C $KhrCandidateDirectory rev-parse HEAD).Trim()
if ($actualKhrCommit -ne $expectedKhrCommit) {
    throw "KHR candidate commit mismatch. Expected $expectedKhrCommit, got $actualKhrCommit"
}
$null = git -C $KhrCandidateDirectory diff --quiet --ignore-submodules HEAD --
$khrDiffExit = $LASTEXITCODE
if ($khrDiffExit -ne 0) {
    throw "Pinned KHR candidate tracked content differs from HEAD. Refusing profile smoke."
}

$requiredPackages = @("asyncplusplus", "ada", "fmt", "glm", "spdlog")
$missingPackages = @($requiredPackages | Where-Object {
    -not (Test-Path -LiteralPath (Join-Path $VcpkgInstalledTripletDirectory "share\$_") -PathType Container)
})
if ($missingPackages.Count -ne 0) {
    throw "Offline focused dependency cache is missing: $($missingPackages -join ', ')"
}

New-Item -ItemType Directory -Force -Path $artifactRoot, $generatedFixtureRoot | Out-Null
$configureLog = Join-Path $artifactRoot "configure.log"
$configureArguments = @(
    "-S", $sourceRoot,
    "-B", $buildRoot,
    "-G", $Generator,
    "-A", "x64",
    "-DGDGS_CESIUM_NATIVE_DIR=$CesiumNativeDirectory",
    "-DGDGS_VCPKG_INSTALLED_TRIPLET_DIR=$VcpkgInstalledTripletDirectory",
    "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded"
)
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& cmake @configureArguments *> $configureLog
$configureExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
if ($configureExit -ne 0) {
    Get-Content -LiteralPath $configureLog -Tail 160
    throw "PLY model smoke CMake configure failed with exit code $configureExit."
}

$buildLog = Join-Path $artifactRoot "build.log"
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& cmake --build $buildRoot --config Release --target gdgs_ply_model_smoke --parallel *> $buildLog
$buildExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
if ($buildExit -ne 0) {
    Get-Content -LiteralPath $buildLog -Tail 220
    throw "PLY model smoke build failed with exit code $buildExit."
}

$executablePath = Join-Path $buildRoot "bin\Release\gdgs_ply_model_smoke.exe"
if (-not (Test-Path -LiteralPath $executablePath -PathType Leaf)) {
    $executablePath = Join-Path $buildRoot "bin\gdgs_ply_model_smoke.exe"
}
if (-not (Test-Path -LiteralPath $executablePath -PathType Leaf)) {
    throw "PLY model smoke executable was not produced."
}

$runStdout = Join-Path $artifactRoot "run.stdout.log"
$runStderr = Join-Path $artifactRoot "run.stderr.log"
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $executablePath $generatedFixtureRoot 1> $runStdout 2> $runStderr
$runExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
$resultLine = Get-Content -LiteralPath $runStdout | Where-Object { $_.StartsWith('{') } | Select-Object -Last 1
if ([string]::IsNullOrWhiteSpace($resultLine)) {
    Get-Content -LiteralPath $runStderr -Tail 100 -ErrorAction SilentlyContinue
    throw "PLY model smoke did not emit its JSON result."
}
$result = $resultLine | ConvertFrom-Json

$conflictStdout = Join-Path $artifactRoot "registration-conflict.stdout.log"
$conflictStderr = Join-Path $artifactRoot "registration-conflict.stderr.log"
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $executablePath --registration-conflict 1> $conflictStdout 2> $conflictStderr
$conflictExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
$conflictResultLine = Get-Content -LiteralPath $conflictStdout | Where-Object { $_.StartsWith('{') } | Select-Object -Last 1
if ([string]::IsNullOrWhiteSpace($conflictResultLine)) {
    Get-Content -LiteralPath $conflictStderr -Tail 100 -ErrorAction SilentlyContinue
    throw "PLY registration conflict probe did not emit its JSON result."
}
$conflictResult = $conflictResultLine | ConvertFrom-Json

$fixtureManifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
$fixtureEvidence = @()
$fixtureHashesMatch = $true
foreach ($fixture in $fixtureManifest.fixtures) {
    $fixturePath = Join-Path $generatedFixtureRoot $fixture.path
    if (-not (Test-Path -LiteralPath $fixturePath -PathType Leaf)) {
        throw "Generated fixture missing: $fixturePath"
    }
    $actualBytes = (Get-Item -LiteralPath $fixturePath).Length
    $actualHash = (Get-FileHash -LiteralPath $fixturePath -Algorithm SHA256).Hash.ToLowerInvariant()
    $expectedReady = $fixture.sha256 -notlike "PENDING_*" -and [int64]$fixture.bytes -gt 0
    if ($expectedReady) {
        $fixtureHashesMatch = $fixtureHashesMatch -and
            $actualBytes -eq [int64]$fixture.bytes -and
            $actualHash -eq ([string]$fixture.sha256).ToLowerInvariant()
    }
    $fixtureEvidence += [ordered]@{
        path = $fixture.path
        bytes = $actualBytes
        sha256 = $actualHash
        manifest_locked = $expectedReady
        matches_manifest = if ($expectedReady) {
            $actualBytes -eq [int64]$fixture.bytes -and $actualHash -eq ([string]$fixture.sha256).ToLowerInvariant()
        } else {
            $false
        }
    }
}

$khrReadme = Join-Path $KhrCandidateDirectory "extensions\2.0\Khronos\KHR_gaussian_splatting\README.md"
$khrSchema = Join-Path $KhrCandidateDirectory "extensions\2.0\Khronos\KHR_gaussian_splatting\schema\mesh.primitive.KHR_gaussian_splatting.schema.json"
$focusedClosure = [ordered]@{}
foreach ($package in $requiredPackages) {
    $focusedClosure[$package] = $true
}
$focusedClosure["spz"] = Test-Path -LiteralPath (Join-Path $VcpkgInstalledTripletDirectory "share\spz") -PathType Container
$focusedClosure["ms-gsl"] = Test-Path -LiteralPath (Join-Path $VcpkgInstalledTripletDirectory "share\ms-gsl") -PathType Container

$ok = $runExit -eq 0 -and [bool]$result.ok -and
    $conflictExit -eq 0 -and [bool]$conflictResult.ok -and
    $fixtureHashesMatch
$summary = [ordered]@{
    schema = "gdgs-dg4-ply-model-smoke-summary-v1"
    captured_at = (Get-Date).ToUniversalTime().ToString("o")
    ok = $ok
    scope = "Section 2 upstream registry/Future/Model spike only; not the full DG-4 composite/render-ready gate."
    source_root = $sourceRoot
    build_root = $buildRoot
    dependencies = [ordered]@{
        cesium_native_commit = $actualCesiumCommit
        cesium_native_license_sha256 = (Get-FileHash -LiteralPath (Join-Path $CesiumNativeDirectory "LICENSE") -Algorithm SHA256).Hash.ToLowerInvariant()
        khr_candidate_commit = $actualKhrCommit
        khr_readme_sha256 = (Get-FileHash -LiteralPath $khrReadme -Algorithm SHA256).Hash.ToLowerInvariant()
        khr_schema_sha256 = (Get-FileHash -LiteralPath $khrSchema -Algorithm SHA256).Hash.ToLowerInvariant()
        vcpkg_triplet_directory = $VcpkgInstalledTripletDirectory
        focused_cached_packages = $focusedClosure
        full_cesium_dependency_closure = $false
        test_only_shared_asset_stub = $true
    }
    executable = [ordered]@{
        bytes = (Get-Item -LiteralPath $executablePath).Length
        sha256 = (Get-FileHash -LiteralPath $executablePath -Algorithm SHA256).Hash.ToLowerInvariant()
        configuration = "Release"
        crt = "MultiThreaded (/MT)"
    }
    generated_fixtures = $fixtureEvidence
    observations = $result
    registration_conflict = $conflictResult
    limitations = @(
        "The converter and registry call the exact pinned upstream API, but this focused executable does not link the full Cesium production dependency closure.",
        "GltfSharedAssetSystem::getDefault is replaced only inside this no-external-asset test executable.",
        "Copy/move and peak-memory counters cover converter-owned work; Future/runtime-internal allocator moves are not observable here.",
        "Composite prepare, Godot render-thread readiness, cancellation, free, mesh GLB control, and teardown remain for later DG-4 sections."
    )
}
$summaryPath = Join-Path $artifactRoot "summary.json"
$summary | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $summaryPath -Encoding UTF8

Write-Host "[gdgs-ply-model] Summary: $summaryPath"
foreach ($fixture in $fixtureEvidence) {
    Write-Host "[gdgs-ply-model] Fixture $($fixture.path): bytes=$($fixture.bytes) sha256=$($fixture.sha256)"
}
if (-not $ok) {
    Get-Content -LiteralPath $runStderr -Tail 120 -ErrorAction SilentlyContinue
    exit 1
}
Write-Host "[gdgs-ply-model] PASS: exact upstream registry -> Future -> pinned KHR in-memory Model"
exit 0
