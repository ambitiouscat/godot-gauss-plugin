param(
    [string]$GodotExecutable = "",
    [string]$GodotCppDirectory = "",
    [string]$CesiumNativeDirectory = "",
    [string]$KhrCandidateDirectory = "",
    [string]$VcpkgInstalledTripletDirectory = "",
    [string]$LdgTilesetPath = "",
    [string]$Generator = "Visual Studio 17 2022"
)

$ErrorActionPreference = "Stop"
$sourceRoot = $PSScriptRoot
$repoRoot = (Resolve-Path (Join-Path $sourceRoot "..\..\..")).Path
$workspaceRoot = (Resolve-Path (Join-Path $repoRoot "..")).Path
$artifactRoot = Join-Path $repoRoot "tests\.artifacts\composite-prepare-smoke"
$buildRoot = Join-Path $artifactRoot "build"
$glbControlProject = Join-Path $buildRoot "glb_control_project"

if ([string]::IsNullOrWhiteSpace($LdgTilesetPath)) {
    $LdgTilesetPath = Join-Path $workspaceRoot "gauss-test\ldg_plys\tileSet.json"
}
if (-not (Test-Path -LiteralPath $LdgTilesetPath -PathType Leaf)) {
    throw "Controlled Legacy LDG tileset not found: $LdgTilesetPath"
}
$LdgTilesetPath = (Resolve-Path -LiteralPath $LdgTilesetPath).Path
$expectedLdgHash = "e55c27caf6f08112ae8db32a07e3fb49c65ea2f241d5f919b90c32e628057201"
$actualLdgHash = (Get-FileHash -LiteralPath $LdgTilesetPath -Algorithm SHA256).Hash.ToLowerInvariant()
if ($actualLdgHash -ne $expectedLdgHash) {
    throw "Controlled Legacy LDG hash mismatch. Expected $expectedLdgHash, got $actualLdgHash"
}
$ldgDocument = Get-Content -LiteralPath $LdgTilesetPath -Raw -Encoding UTF8 | ConvertFrom-Json
$nodeQueue = [System.Collections.Generic.Queue[object]]::new()
$nodeQueue.Enqueue($ldgDocument.root)
$selectedLdgUri = $null
while ($nodeQueue.Count -gt 0 -and [string]::IsNullOrWhiteSpace($selectedLdgUri)) {
    $node = $nodeQueue.Dequeue()
    if ($null -ne $node.content -and -not [string]::IsNullOrWhiteSpace([string]$node.content.uri)) {
        $selectedLdgUri = [string]$node.content.uri
        break
    }
    if ($null -ne $node.children) {
        foreach ($child in $node.children) {
            $nodeQueue.Enqueue($child)
        }
    }
}
if ([string]::IsNullOrWhiteSpace($selectedLdgUri)) {
    throw "Controlled Legacy LDG has no selected PLY URI."
}
$ldgRoot = [IO.Path]::GetFullPath((Split-Path -Parent $LdgTilesetPath))
$ldgRootPrefix = $ldgRoot.TrimEnd([IO.Path]::DirectorySeparatorChar, [IO.Path]::AltDirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
$selectedLdgPly = [IO.Path]::GetFullPath((Join-Path $ldgRoot $selectedLdgUri))
if (-not $selectedLdgPly.StartsWith($ldgRootPrefix, [StringComparison]::OrdinalIgnoreCase) -or
    -not (Test-Path -LiteralPath $selectedLdgPly -PathType Leaf)) {
    throw "Normalized Legacy LDG selected URI escaped its controlled root or is missing: $selectedLdgUri"
}
$selectedLdgPlyHash = (Get-FileHash -LiteralPath $selectedLdgPly -Algorithm SHA256).Hash.ToLowerInvariant()
$expectedPageAUri = "14_13479_4529.ply"
$expectedPageAHash = "150f080698b476d2ad54433f722d66258f25a7d73d6a87d48ef2f2c43f50d3a4"
if ($selectedLdgUri -ne $expectedPageAUri -or $selectedLdgPlyHash -ne $expectedPageAHash) {
    throw "Controlled Legacy LDG breadth-first selection is not the frozen Page A fixture."
}
$pageASourceIdentity = "sha256:$selectedLdgPlyHash"

if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $GodotExecutable = $env:GDGS_GODOT
}
if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $GodotExecutable = Join-Path $workspaceRoot "godot_work\bin\godot.windows.editor.x86_64.mono.console.exe"
}
if ([string]::IsNullOrWhiteSpace($GodotExecutable) -or -not (Test-Path -LiteralPath $GodotExecutable -PathType Leaf)) {
    throw "Godot executable not found: $GodotExecutable"
}
$GodotExecutable = (Resolve-Path -LiteralPath $GodotExecutable).Path

if ([string]::IsNullOrWhiteSpace($GodotCppDirectory)) {
    $GodotCppDirectory = $env:GDGS_GODOT_CPP
}
if ([string]::IsNullOrWhiteSpace($GodotCppDirectory)) {
    $GodotCppDirectory = Join-Path $workspaceRoot "gaussian-reference\godot-cpp"
}
if ([string]::IsNullOrWhiteSpace($GodotCppDirectory) -or -not (Test-Path -LiteralPath $GodotCppDirectory -PathType Container)) {
    throw "godot-cpp checkout not found: $GodotCppDirectory"
}
$GodotCppDirectory = (Resolve-Path -LiteralPath $GodotCppDirectory).Path
$expectedGodotCppCommit = "ba0edfed90512ec64aba51d4295a3e7e30112f86"
$actualGodotCppCommit = (git -C $GodotCppDirectory rev-parse HEAD).Trim()
if ($actualGodotCppCommit -ne $expectedGodotCppCommit) {
    throw "godot-cpp commit mismatch. Expected $expectedGodotCppCommit, got $actualGodotCppCommit"
}
$bridgeArtifactRoot = Join-Path $repoRoot "tests\.artifacts\native-bridge-smoke"
$godotCppLibrary = Join-Path $bridgeArtifactRoot "build\bin\libgodot-cpp.windows.editor.x86_64.lib"
$godotCppGeneratedInclude = Join-Path $bridgeArtifactRoot "build\godot-cpp\gen\include"
foreach ($requiredBridgePath in @($godotCppLibrary, $godotCppGeneratedInclude)) {
    if (-not (Test-Path -LiteralPath $requiredBridgePath)) {
        throw "Validated DG-2A godot-cpp artifact is missing; run tests/native/bridge_smoke/run_bridge_smoke.ps1 first: $requiredBridgePath"
    }
}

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
    throw "Pinned cesium-native tracked content differs from HEAD."
}
$expectedKhrCommit = "e0ec12ac9a059764d481f7cb6681ebec3d1dc987"
$actualKhrCommit = (git -C $KhrCandidateDirectory rev-parse HEAD).Trim()
if ($actualKhrCommit -ne $expectedKhrCommit) {
    throw "KHR Gaussian candidate commit mismatch. Expected $expectedKhrCommit, got $actualKhrCommit"
}
$null = git -C $KhrCandidateDirectory diff --quiet --ignore-submodules HEAD --
$khrDiffExit = $LASTEXITCODE
if ($khrDiffExit -ne 0) {
    throw "Pinned KHR Gaussian candidate tracked content differs from HEAD."
}

$plyRunner = Join-Path $repoRoot "tests\native\ply_model_smoke\run_ply_model_smoke.ps1"
& $plyRunner `
    -CesiumNativeDirectory $CesiumNativeDirectory `
    -KhrCandidateDirectory $KhrCandidateDirectory `
    -VcpkgInstalledTripletDirectory $VcpkgInstalledTripletDirectory `
    -Generator $Generator
if ($LASTEXITCODE -ne 0) {
    throw "Prerequisite PLY model smoke failed."
}
$generatedPly = Join-Path $repoRoot "tests\.artifacts\ply-model-smoke\generated-fixtures\graphdeco_lf_dc.ply"
if (-not (Test-Path -LiteralPath $generatedPly -PathType Leaf)) {
    throw "Prerequisite generated PLY fixture is missing: $generatedPly"
}

New-Item -ItemType Directory -Force -Path $artifactRoot | Out-Null
$configureLog = Join-Path $artifactRoot "configure.log"
$configureArguments = @(
    "-S", $sourceRoot,
    "-B", $buildRoot,
    "-G", $Generator,
    "-A", "x64",
    "-DGDGS_CESIUM_NATIVE_DIR=$CesiumNativeDirectory",
    "-DGDGS_VCPKG_INSTALLED_TRIPLET_DIR=$VcpkgInstalledTripletDirectory",
    "-DGDGS_GODOT_CPP_DIR=$GodotCppDirectory",
    "-DGDGS_GODOT_CPP_LIBRARY=$godotCppLibrary",
    "-DGDGS_GODOT_CPP_GENERATED_INCLUDE=$godotCppGeneratedInclude",
    "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded"
)
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& cmake @configureArguments *> $configureLog
$configureExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
if ($configureExit -ne 0) {
    Get-Content -LiteralPath $configureLog -Tail 160
    throw "Composite prepare configure failed with exit code $configureExit."
}

$buildLog = Join-Path $artifactRoot "build.log"
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& cmake --build $buildRoot --config Release --target gdgs_composite_prepare_smoke gdgs_composite_bridge_smoke --parallel *> $buildLog
$buildExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
if ($buildExit -ne 0) {
    Get-Content -LiteralPath $buildLog -Tail 220
    throw "Composite prepare build failed with exit code $buildExit."
}

$executablePath = Join-Path $buildRoot "bin\Release\gdgs_composite_prepare_smoke.exe"
if (-not (Test-Path -LiteralPath $executablePath -PathType Leaf)) {
    $executablePath = Join-Path $buildRoot "bin\gdgs_composite_prepare_smoke.exe"
}
$extensionLibrary = Join-Path $glbControlProject "bin\gdgs_composite_bridge_smoke.windows.editor.x86_64.dll"
if (-not (Test-Path -LiteralPath $extensionLibrary -PathType Leaf)) {
    throw "Composite bridge GDExtension was not produced: $extensionLibrary"
}
if (-not (Test-Path -LiteralPath $executablePath -PathType Leaf)) {
    throw "Composite prepare executable was not produced."
}

$runStdout = Join-Path $artifactRoot "run.stdout.log"
$runStderr = Join-Path $artifactRoot "run.stderr.log"
$generatedGlb = Join-Path $artifactRoot "generated-fixtures\generated_triangle.glb"
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $executablePath $generatedPly $generatedGlb $selectedLdgPly $pageASourceIdentity 1> $runStdout 2> $runStderr
$runExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
$resultLine = Get-Content -LiteralPath $runStdout | Where-Object { $_.StartsWith('{') } | Select-Object -Last 1
if ([string]::IsNullOrWhiteSpace($resultLine)) {
    Get-Content -LiteralPath $runStderr -Tail 100 -ErrorAction SilentlyContinue
    throw "Composite prepare smoke did not emit JSON."
}
$result = $resultLine | ConvertFrom-Json
$nativeOk = $runExit -eq 0 -and [bool]$result.ok
if (-not $nativeOk) {
    Get-Content -LiteralPath $runStderr -Tail 120 -ErrorAction SilentlyContinue
    throw "Composite native prepare phase failed with exit code $runExit."
}

$runtimeGlb = Join-Path $glbControlProject "fixtures\generated_triangle.glb"
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $runtimeGlb) | Out-Null
Copy-Item -LiteralPath $generatedGlb -Destination $runtimeGlb -Force
$generatedGlbHash = (Get-FileHash -LiteralPath $generatedGlb -Algorithm SHA256).Hash.ToLowerInvariant()
$runtimeGlbHash = (Get-FileHash -LiteralPath $runtimeGlb -Algorithm SHA256).Hash.ToLowerInvariant()
$sameGlb = $generatedGlbHash -eq $runtimeGlbHash

$importStdout = Join-Path $artifactRoot "glb-import.stdout.log"
$importStderr = Join-Path $artifactRoot "glb-import.stderr.log"
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $GodotExecutable --path $glbControlProject --editor --import --audio-driver Dummy --rendering-driver vulkan --rendering-method forward_plus --quit-after 4 1> $importStdout 2> $importStderr
$importExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
if ($importExit -ne 0) {
    throw "Godot GLB control import failed with exit code $importExit."
}

$scenarios = @(
    [PSCustomObject]@{ Name = "success_glb"; RuntimeScenario = "success"; ContentKind = "mesh"; ContentPath = $runtimeGlb; RequiresPreCapture = $true },
    [PSCustomObject]@{ Name = "success_ldg_ply"; RuntimeScenario = "success"; ContentKind = "gaussian"; ContentPath = $selectedLdgPly; RequiresPreCapture = $true },
    [PSCustomObject]@{ Name = "upload_failure"; RuntimeScenario = "upload_failure"; ContentKind = "mesh"; ContentPath = $runtimeGlb; RequiresPreCapture = $false },
    [PSCustomObject]@{ Name = "cancel_stale_completion"; RuntimeScenario = "cancel"; ContentKind = "mesh"; ContentPath = $runtimeGlb; RequiresPreCapture = $false },
    [PSCustomObject]@{ Name = "content_unload"; RuntimeScenario = "unload"; ContentKind = "mesh"; ContentPath = $runtimeGlb; RequiresPreCapture = $false },
    [PSCustomObject]@{ Name = "scene_exit"; RuntimeScenario = "scene_exit"; ContentKind = "mesh"; ContentPath = $runtimeGlb; RequiresPreCapture = $false },
    [PSCustomObject]@{ Name = "process_shutdown"; RuntimeScenario = "process_shutdown"; ContentKind = "mesh"; ContentPath = $runtimeGlb; RequiresPreCapture = $false }
)
$scenarioEvidence = @()
$allTargetErrors = @()
$allScenarioOk = $true
$previousResultEnvironment = $env:GDGS_GLB_CONTROL_RESULT
$previousPrePngEnvironment = $env:GDGS_GLB_PRE_READY_PNG
$previousPngEnvironment = $env:GDGS_GLB_CONTROL_PNG
$previousScenarioEnvironment = $env:GDGS_BRIDGE_SCENARIO
$previousContentKindEnvironment = $env:GDGS_BRIDGE_CONTENT_KIND
$previousContentPathEnvironment = $env:GDGS_BRIDGE_CONTENT_PATH
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
try {
    foreach ($scenario in $scenarios) {
        $resultPath = Join-Path $artifactRoot ("{0}.result.json" -f $scenario.Name)
        $prePngPath = Join-Path $artifactRoot ("{0}.pre-ready.png" -f $scenario.Name)
        $postPngPath = Join-Path $artifactRoot ("{0}.outcome.png" -f $scenario.Name)
        $stdoutPath = Join-Path $artifactRoot ("{0}.stdout.log" -f $scenario.Name)
        $stderrPath = Join-Path $artifactRoot ("{0}.stderr.log" -f $scenario.Name)
        foreach ($stalePath in @($resultPath, $prePngPath, $postPngPath)) {
            if (Test-Path -LiteralPath $stalePath -PathType Leaf) {
                Remove-Item -LiteralPath $stalePath -Force
            }
        }
        $env:GDGS_GLB_CONTROL_RESULT = $resultPath
        $env:GDGS_GLB_PRE_READY_PNG = $prePngPath
        $env:GDGS_GLB_CONTROL_PNG = $postPngPath
        $env:GDGS_BRIDGE_SCENARIO = $scenario.RuntimeScenario
        $env:GDGS_BRIDGE_CONTENT_KIND = $scenario.ContentKind
        $env:GDGS_BRIDGE_CONTENT_PATH = $scenario.ContentPath
        & $GodotExecutable --path $glbControlProject --audio-driver Dummy --rendering-driver vulkan --rendering-method forward_plus --gpu-validation --quit-after 1200 1> $stdoutPath 2> $stderrPath
        $scenarioExit = $LASTEXITCODE
        $scenarioLog = @(
            (Get-Content -LiteralPath $stdoutPath -Raw -ErrorAction SilentlyContinue),
            (Get-Content -LiteralPath $stderrPath -Raw -ErrorAction SilentlyContinue)
        ) -join "`n"
        $scenarioErrors = @($scenarioLog -split "`r?`n" | Where-Object {
            $_ -match "^SCRIPT ERROR:" -or
            $_ -match "^ERROR:" -or
            $_ -match "VUID-" -or
            $_ -match "^GDGS_GLB_CONTROL_FAILED:"
        })
        $initializerObserved = $scenarioLog.Contains(
            "[gdgs-composite-bridge] initialize stock-Godot restart-only owner")
        $terminatorObserved = $scenarioLog.Contains(
            "[gdgs-composite-bridge] process exit terminates scene owner")
        $validationLayerLoaded = $scenarioLog.Contains(
            'Insert instance layer "VK_LAYER_KHRONOS_validation"')
        $allTargetErrors += $scenarioErrors
        $resultExists = Test-Path -LiteralPath $resultPath -PathType Leaf
        $scenarioResult = if ($resultExists) {
            Get-Content -LiteralPath $resultPath -Raw -Encoding UTF8 | ConvertFrom-Json
        } else {
            $null
        }
        $prePngExists = Test-Path -LiteralPath $prePngPath -PathType Leaf
        $postPngExists = Test-Path -LiteralPath $postPngPath -PathType Leaf
        $scenarioOk =
            $scenarioExit -eq 0 -and
            $null -ne $scenarioResult -and
            [bool]$scenarioResult.ok -and
            $scenarioErrors.Count -eq 0 -and
            $validationLayerLoaded -and
            $postPngExists -and
            $initializerObserved -and
            ($scenario.RuntimeScenario -ne "process_shutdown" -or $terminatorObserved) -and
            (-not $scenario.RequiresPreCapture -or $prePngExists)
        $allScenarioOk = $allScenarioOk -and $scenarioOk
        $scenarioEvidence += [ordered]@{
            name = $scenario.Name
            runtime_scenario = $scenario.RuntimeScenario
            content_kind = $scenario.ContentKind
            exit_code = $scenarioExit
            ok = $scenarioOk
            validation_layer_loaded = $validationLayerLoaded
            validation_layer = "VK_LAYER_KHRONOS_validation"
            validation_error_count = $scenarioErrors.Count
            extension_initializer_observed = $initializerObserved
            extension_terminator_observed = $terminatorObserved
            source_bytes = if ($null -ne $scenarioResult) { $scenarioResult.outcome_state.source_bytes } else { $null }
            source_sha256 = (Get-FileHash -LiteralPath $scenario.ContentPath -Algorithm SHA256).Hash.ToLowerInvariant()
            result = $scenarioResult
            pre_ready_png_bytes = if ($prePngExists) { (Get-Item -LiteralPath $prePngPath).Length } else { $null }
            pre_ready_png_sha256 = if ($prePngExists) { (Get-FileHash -LiteralPath $prePngPath -Algorithm SHA256).Hash.ToLowerInvariant() } else { $null }
            outcome_png_bytes = if ($postPngExists) { (Get-Item -LiteralPath $postPngPath).Length } else { $null }
            outcome_png_sha256 = if ($postPngExists) { (Get-FileHash -LiteralPath $postPngPath -Algorithm SHA256).Hash.ToLowerInvariant() } else { $null }
            stdout_sha256 = (Get-FileHash -LiteralPath $stdoutPath -Algorithm SHA256).Hash.ToLowerInvariant()
            stderr_sha256 = (Get-FileHash -LiteralPath $stderrPath -Algorithm SHA256).Hash.ToLowerInvariant()
        }
    }
} finally {
    $ErrorActionPreference = $previousErrorAction
    $env:GDGS_GLB_CONTROL_RESULT = $previousResultEnvironment
    $env:GDGS_GLB_PRE_READY_PNG = $previousPrePngEnvironment
    $env:GDGS_GLB_CONTROL_PNG = $previousPngEnvironment
    $env:GDGS_BRIDGE_SCENARIO = $previousScenarioEnvironment
    $env:GDGS_BRIDGE_CONTENT_KIND = $previousContentKindEnvironment
    $env:GDGS_BRIDGE_CONTENT_PATH = $previousContentPathEnvironment
}
$importLog = @(
    (Get-Content -LiteralPath $importStdout -Raw -ErrorAction SilentlyContinue),
    (Get-Content -LiteralPath $importStderr -Raw -ErrorAction SilentlyContinue)
) -join "`n"
$importErrors = @($importLog -split "`r?`n" | Where-Object {
    $_ -match "^SCRIPT ERROR:" -or
    $_ -match "^ERROR:" -or
    $_ -match "VUID-"
})
$allTargetErrors += $importErrors
$implementationFiles = @(
    Get-ChildItem -LiteralPath (Join-Path $sourceRoot "src") -File | Where-Object { $_.Extension -in ".cpp", ".h" }
    Get-Item -LiteralPath (Join-Path $sourceRoot "CMakeLists.txt")
)
$digitalEarthImplementationReferences = @(
    $implementationFiles | Select-String -SimpleMatch "digitalearth-dev"
)
$ok =
    $nativeOk -and
    $allScenarioOk -and
    $allTargetErrors.Count -eq 0 -and
    $sameGlb -and
    $digitalEarthImplementationReferences.Count -eq 0
$summary = [ordered]@{
    schema = "gdgs-dg4-composite-prepare-smoke-summary-v2"
    captured_at = (Get-Date).ToUniversalTime().ToString("o")
    ok = $ok
    verdict = if ($ok) { "PASS" } else { "FAIL" }
    scope = "DG-4 tasks 3.1-5.6: upstream Model bridge, composite owner dispatch, fence-backed render readiness, cancellation and reverse teardown for one normalized LDG-selected PLY and one GLB control."
    source_root = $sourceRoot
    dependencies = [ordered]@{
        cesium_native_commit = $actualCesiumCommit
        khr_candidate_commit = $actualKhrCommit
        godot_cpp_commit = $actualGodotCppCommit
        upstream_interface = "Cesium3DTilesSelection::IPrepareRendererResources"
        ply_model_gate_summary_sha256 = (Get-FileHash -LiteralPath (Join-Path $repoRoot "tests\.artifacts\ply-model-smoke\summary.json") -Algorithm SHA256).Hash.ToLowerInvariant()
        generated_ply_sha256 = (Get-FileHash -LiteralPath $generatedPly -Algorithm SHA256).Hash.ToLowerInvariant()
        generated_glb_sha256 = $generatedGlbHash
        controlled_ldg_tileset_sha256 = $actualLdgHash
        controlled_ldg_selected_uri = $selectedLdgUri
        controlled_ldg_selected_ply_sha256 = $selectedLdgPlyHash
        dg3_normalizer_evidence_sha256 = (Get-FileHash -LiteralPath (Join-Path $repoRoot "docs\reviews\evidence\2026-07-20-dg3-legacy-ldg-normalizer.json") -Algorithm SHA256).Hash.ToLowerInvariant()
        full_cesium_dependency_closure = $false
        focused_gltf_optional_postprocessor_stubs = $true
    }
    executable = [ordered]@{
        bytes = (Get-Item -LiteralPath $executablePath).Length
        sha256 = (Get-FileHash -LiteralPath $executablePath -Algorithm SHA256).Hash.ToLowerInvariant()
        configuration = "Release"
        crt = "MultiThreaded (/MT)"
    }
    gdextension = [ordered]@{
        bytes = (Get-Item -LiteralPath $extensionLibrary).Length
        sha256 = (Get-FileHash -LiteralPath $extensionLibrary -Algorithm SHA256).Hash.ToLowerInvariant()
        reloadable = $false
        godot_cpp_library_sha256 = (Get-FileHash -LiteralPath $godotCppLibrary -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    observations = $result
    gaussian_attribute_view = [ordered]@{
        contract = "gdspatial.gaussian.attribute_view.spike.v1"
        source_identity = $result.page_a_source_identity
        point_count = $result.page_a_points
        model_payload_bytes = $result.page_a_model_payload_bytes
        renderer_payload_bytes = $result.page_a_renderer_payload_bytes
        owner_expired_after_free = $result.page_a_view_expired_after_free
        prepare_telemetry = [ordered]@{
            valid = $result.page_a_trace_valid
            source_bytes = $result.page_a_source_bytes
            source_span_acquisitions = $result.page_a_source_span_acquisitions
            header_bytes_read = $result.page_a_header_bytes_read
            source_payload_bytes_read = $result.page_a_source_payload_bytes_read
            scalar_read_operations = $result.page_a_scalar_read_operations
            scalar_copy_bytes = $result.page_a_scalar_copy_bytes
            whole_payload_copy_count = $result.page_a_whole_payload_copy_count
            model_output_write_operations = $result.page_a_model_output_write_operations
            model_output_write_bytes = $result.page_a_model_output_write_bytes
            model_metadata_bytes_estimate = $result.page_a_model_metadata_bytes_estimate
            model_owned_bytes_estimate = $result.page_a_model_owned_bytes_estimate
            converter_peak_owned_bytes_estimate = $result.page_a_converter_peak_owned_bytes_estimate
            converter_peak_referenced_bytes_estimate = $result.page_a_converter_peak_referenced_bytes_estimate
            factory_owner_copy_count = $result.page_a_factory_owner_copy_count
            factory_owner_copy_bytes = $result.page_a_factory_owner_copy_bytes
            factory_metadata_bytes_estimate = $result.page_a_factory_metadata_bytes_estimate
            copy_phase_count = $result.page_a_copy_phase_count
            observed_copy_operation_count = $result.page_a_observed_copy_operation_count
            observed_copy_bytes = $result.page_a_observed_copy_bytes
            factory_peak_owned_bytes_estimate = $result.page_a_factory_peak_owned_bytes_estimate
            factory_peak_referenced_bytes_estimate = $result.page_a_factory_peak_referenced_bytes_estimate
            end_to_end_peak_referenced_bytes_estimate = $result.page_a_end_to_end_peak_referenced_bytes_estimate
            zero_copy_proven = $result.page_a_zero_copy_proven
            zero_copy_claimed = $result.page_a_zero_copy_claimed
        }
        production_edition_linkage = $false
    }
    gaussian_rejection_matrix = [ordered]@{
        model_boundary_cases = $result.gaussian_rejection_cases
        model_boundary_cases_passed = $result.gaussian_rejection_cases_passed
        ply_error_cases = (Get-Content -LiteralPath (Join-Path $repoRoot "tests\.artifacts\ply-model-smoke\summary.json") -Raw -Encoding UTF8 | ConvertFrom-Json).observations.error_cases
        attribute_view_validation = "native/tests/gaussian_attribute_view_test.cpp"
    }
    runtime_matrix = [ordered]@{
        godot_executable_sha256 = (Get-FileHash -LiteralPath $GodotExecutable -Algorithm SHA256).Hash.ToLowerInvariant()
        rendering_driver = "vulkan"
        rendering_method = "forward_plus"
        completion_primitive = "RenderingDevice.buffer_get_data_async callback after the corresponding RenderingDevice frame fence is waited"
        validation_layer_loaded = @(
            $scenarioEvidence |
                Where-Object { -not $_.validation_layer_loaded }
        ).Count -eq 0
        validation_layer = "VK_LAYER_KHRONOS_validation"
        validation_error_count = $allTargetErrors.Count
        runtime_glb_sha256 = $runtimeGlbHash
        runtime_glb_matches_native_input = $sameGlb
        scenarios = $scenarioEvidence
    }
    provenance_audit = [ordered]@{
        cesium_native_exact_commit = $actualCesiumCommit
        cesium_native_tracked_tree_clean = $true
        cesium_fork_present = $false
        digitalearth_reference_linked_or_packaged = $false
        digitalearth_implementation_reference_count = $digitalEarthImplementationReferences.Count
        controlled_ldg_redistributed = $false
        controlled_ldg_rights_basis = "User-provided local project input; internal validation only; no redistribution rights assumed."
    }
    limitations = @(
        "The test class derives from the exact pinned IPrepareRendererResources interface, but test hooks invoke the shared main/free internals without constructing a Cesium Tile.",
        "The exact GltfReader core decodes the generated GLB with optional postprocessors disabled and test-stubbed; this is not the full Cesium production closure.",
        "The Gaussian visible control draws the exact selected PLY positions as normalized diagnostic points; it proves bridge ownership/readiness/draw, not final Gaussian SH/covariance visual quality or the production page renderer.",
        "Asynchronous buffer readback is a fence-backed spike completion proof. Production may replace its readback cost with a validated native fence/timeline equivalent while preserving the same generation contract.",
        "The wrapper models the Cesium-facing selected replacement set for one child plus one available ancestor; multi-tile/multi-view selection remains in downstream Core and residency changes."
    )
}
$summaryPath = Join-Path $artifactRoot "summary.json"
$summary | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $summaryPath -Encoding UTF8
Write-Host "[gdgs-composite] Summary: $summaryPath"
if (-not $ok) {
    $allTargetErrors | Select-Object -First 80 | ForEach-Object { Write-Warning $_ }
    Get-Content -LiteralPath $runStderr -Tail 120 -ErrorAction SilentlyContinue
    exit 1
}
Write-Host "[gdgs-composite] PASS: DG-4 upstream bridge, render-ready completion, failure matrix, and reverse teardown"
exit 0
