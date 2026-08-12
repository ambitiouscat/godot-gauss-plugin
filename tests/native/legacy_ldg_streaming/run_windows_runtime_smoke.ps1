[CmdletBinding()]
param(
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$AssetDirectory = "",
    [string]$ExpectedTilesetSha256 = "",
    [string]$OutputDirectory = "",
    [string]$MountedAssetPack = "",
    [ValidateSet(
        "res://main.tscn",
        "res://pck.tscn",
        "res://trace.tscn",
        "res://stress.tscn",
        "res://lifecycle.tscn",
        "res://refinement.tscn",
        "res://first_content_failure.tscn",
        "res://depth_failure.tscn",
        "res://upload_frame_cap.tscn",
        "res://budget_cap.tscn",
        "res://profile_budget.tscn",
        "res://near_motion.tscn",
        "res://reload_profile.tscn",
        "res://occlusion_profile.tscn"
    )]
    [string]$ScenePath = "res://main.tscn",
    [string]$ColdPartition = "",
    [ValidateRange(30, 7200)]
    [int]$StressDurationSeconds = 1800,
    [ValidateRange(0, 5000)]
    [int]$TestResAccessorDelayMs = 0,
    [ValidateSet(
        "none",
        "request",
        "decoded",
        "staging",
        "gpu",
        "transition",
        "page",
        "renderer_transition",
        "workspace"
    )]
    [string]$FailureScenario = "none",
    [ValidateSet(
        "none",
        "io",
        "malformed",
        "decode",
        "budget",
        "upload",
        "cancellation"
    )]
    [string]$DepthFailureMode = "none",
    [ValidateRange(1, 4)]
    [int]$TreeDepth = 1,
    [ValidateSet(
        "none",
        "request_concurrency",
        "decoded_cpu",
        "physical_gpu",
        "staging",
        "core_transition",
        "upload_frame",
        "overlap",
        "workspace",
        "renderer_transition",
        "renderer_resident"
    )]
    [string]$BudgetCapScenario = "none",
    [ValidateSet(
        "legacy",
        "manual",
        "manual_v2",
        "manual_v3",
        "device_balanced_fail_closed"
    )]
    [string]$GaussianStreamingProfileMode = "legacy",
    [ValidateRange(320, 16384)]
    [int]$RuntimeWidth = 1920,
    [ValidateRange(240, 16384)]
    [int]$RuntimeHeight = 1080
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$workspaceRoot = Split-Path -Parent $repositoryRoot
if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $GodotExecutable = Join-Path `
        $workspaceRoot `
        "godot_work\bin\godot.windows.editor.x86_64.mono.console.exe"
}
if ([string]::IsNullOrWhiteSpace($BuildDirectory)) {
    $BuildDirectory = Join-Path `
        $repositoryRoot `
        "tests\.artifacts\legacy-ldg\windows-gaussian-build"
}
if ([string]::IsNullOrWhiteSpace($AssetDirectory)) {
    $AssetDirectory = [Environment]::GetEnvironmentVariable("GDGS_LDG_ASSET_DIRECTORY")
}
if ([string]::IsNullOrWhiteSpace($AssetDirectory)) {
    throw "Pass -AssetDirectory or set GDGS_LDG_ASSET_DIRECTORY."
}
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path `
        $repositoryRoot `
        "tests\.artifacts\legacy-ldg\runtime-smoke"
}
New-Item -ItemType Directory -Path $OutputDirectory -Force |
    Out-Null
$OutputDirectory = (Resolve-Path $OutputDirectory).Path

foreach ($required in @(
    $GodotExecutable,
    (Join-Path $BuildDirectory "gdspatial_gaussian.dll"),
    (Join-Path $AssetDirectory "tileSet.json")
)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "Required runtime-smoke input is missing: $required"
    }
}
if ($ScenePath -eq "res://trace.tscn" -and
    $ColdPartition -notmatch '^legacy-ldg-v1-cold-[0-9]{3}$') {
    throw "The deterministic trace requires a frozen cold-partition ID."
}
if ($ScenePath -eq "res://pck.tscn" -and
    (-not (Test-Path -LiteralPath $MountedAssetPack -PathType Leaf))) {
    throw "The PCK scene requires an existing -MountedAssetPack."
}
if ($ScenePath -ne "res://pck.tscn" -and
    -not [string]::IsNullOrWhiteSpace($MountedAssetPack)) {
    throw "-MountedAssetPack is limited to the PCK scene."
}
if ($ScenePath -eq "res://first_content_failure.tscn" -and
    $FailureScenario -eq "none") {
    throw "The first-content failure scene requires a failure scenario."
}
if ($ScenePath -ne "res://first_content_failure.tscn" -and
    $FailureScenario -ne "none") {
    throw "Failure scenarios are limited to the first-content failure scene."
}
if ($ScenePath -eq "res://depth_failure.tscn" -and
    $DepthFailureMode -eq "none") {
    throw "The depth-failure scene requires a depth failure mode."
}
if ($ScenePath -ne "res://depth_failure.tscn" -and
    $DepthFailureMode -ne "none") {
    throw "Depth failure modes are limited to the depth-failure scene."
}
if ($ScenePath -eq "res://budget_cap.tscn" -and
    $BudgetCapScenario -eq "none") {
    throw "The budget-cap scene requires an independent cap scenario."
}
if ($ScenePath -ne "res://budget_cap.tscn" -and
    $BudgetCapScenario -ne "none") {
    throw "Budget-cap scenarios are limited to the budget-cap scene."
}

$assetManifestPath = Join-Path `
    $PSScriptRoot `
    "fixtures\legacy-ldg-v1-assets.json"
$assetManifest = Get-Content `
    -LiteralPath $assetManifestPath `
    -Raw `
    -Encoding UTF8 | ConvertFrom-Json
$expectedTileset = $assetManifest.tileset
if ($null -eq $expectedTileset) {
    throw "Frozen asset manifest does not declare tileSet.json."
}
$actualTilesetHash = (
    Get-FileHash `
        -LiteralPath (Join-Path $AssetDirectory "tileSet.json") `
        -Algorithm SHA256
).Hash.ToLowerInvariant()
$requiredTilesetHash = if (
    [string]::IsNullOrWhiteSpace($ExpectedTilesetSha256)
) {
    [string]$expectedTileset.sha256
}
else {
    $ExpectedTilesetSha256.ToLowerInvariant()
}
if ($requiredTilesetHash -notmatch '^[0-9a-f]{64}$') {
    throw "Expected tileSet.json SHA-256 is invalid."
}
if ($actualTilesetHash -ne $requiredTilesetHash) {
    throw "Controlled tileSet.json hash mismatch."
}

$projectDirectory = Join-Path $OutputDirectory "project-$PID"
$binDirectory = Join-Path $projectDirectory "bin"
$godotCacheDirectory = Join-Path $projectDirectory ".godot"
$addonDirectory = Join-Path $projectDirectory "addons"
New-Item `
    -ItemType Directory `
    -Path `
        $projectDirectory, `
        $binDirectory, `
        $godotCacheDirectory, `
        $addonDirectory `
    -Force | Out-Null
Copy-Item `
    -Path (Join-Path $PSScriptRoot "project\*") `
    -Destination $projectDirectory `
    -Recurse `
    -Force
Copy-Item `
    -LiteralPath (Join-Path $repositoryRoot "addons\gdgs") `
    -Destination (Join-Path $addonDirectory "gdgs") `
    -Recurse `
    -Force
Copy-Item `
    -LiteralPath (Join-Path $BuildDirectory "gdspatial_gaussian.dll") `
    -Destination (
        Join-Path `
            $binDirectory `
            "gdspatial_gaussian.windows.editor.x86_64.dll"
    ) `
    -Force
[IO.File]::WriteAllText(
    (Join-Path $godotCacheDirectory ".gdignore"),
    "",
    [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText(
    (Join-Path $godotCacheDirectory "extension_list.cfg"),
    "res://gdspatial.gdextension`n",
    [Text.UTF8Encoding]::new($false))

$assetLink = Join-Path $projectDirectory "legacy_ldg_v1"
if (Test-Path -LiteralPath $assetLink) {
    throw "Generated runtime-smoke asset link already exists: $assetLink"
}
$depth4UploadIsolation = (
    $ScenePath -eq "res://depth_failure.tscn" -and
    $DepthFailureMode -eq "upload" -and
    $TreeDepth -eq 4
)
$selectionFixtureProfile = ""
$selectionFixtureManifestHash = ""
if ($ScenePath -eq "res://pck.tscn") {
    # The runtime host intentionally has no legacy_ldg_v1 directory. The
    # scene mounts the exported content pack before request_load(), so every
    # successful res:// body read must resolve through Godot's PCK VFS.
}
elseif ($depth4UploadIsolation) {
    # The controlled Legacy manifest's level-17 boxes overlap so broadly that
    # the locked near keyframe selects all 22 leaves. Their aggregate fixed
    # view buffer exceeds the portable Vulkan storage-buffer range before the
    # real native upload hook can run. Build an isolated, test-only selection
    # manifest that retains the target leaf and all 39 original PLY payloads,
    # but moves every non-target level-17 box out of the camera frustum.
    # Cesium remains the sole selection authority and the target still takes
    # the production accessor, converter, prepare and upload path.
    New-Item -ItemType Directory -Path $assetLink -Force | Out-Null
    foreach ($ply in Get-ChildItem `
        -LiteralPath $AssetDirectory `
        -Filter "*.ply" `
        -File) {
        New-Item `
            -ItemType HardLink `
            -Path (Join-Path $assetLink $ply.Name) `
            -Target $ply.FullName | Out-Null
    }
    $isolatedManifest = Get-Content `
        -LiteralPath (Join-Path $AssetDirectory "tileSet.json") `
        -Raw `
        -Encoding UTF8 | ConvertFrom-Json
    $targetLeafUri = "17_107838_36235.ply"
    $leafOrdinal = 0
    function Set-IsolatedDepth4Bounds {
        param(
            [Parameter(Mandatory = $true)]
            [object]$Node,
            [Parameter(Mandatory = $true)]
            [int]$Depth
        )
        if ($Depth -eq 4) {
            $leafUri = [string]$Node.content.uri
            if ($leafUri -ne $targetLeafUri) {
                $offset = 100000000.0 + 100000.0 * $script:leafOrdinal
                $Node.boundingVolume.box = @(
                    $offset, $offset, $offset,
                    1.0, 0.0, 0.0,
                    0.0, 1.0, 0.0,
                    0.0, 0.0, 1.0
                )
            }
            ++$script:leafOrdinal
        }
        if ($null -ne $Node.children) {
            foreach ($child in @($Node.children)) {
                Set-IsolatedDepth4Bounds `
                    -Node $child `
                    -Depth ($Depth + 1)
            }
        }
    }
    Set-IsolatedDepth4Bounds -Node $isolatedManifest.root -Depth 0
    $isolatedManifestPath = Join-Path $assetLink "tileSet.json"
    [IO.File]::WriteAllText(
        $isolatedManifestPath,
        ($isolatedManifest | ConvertTo-Json -Depth 64),
        [Text.UTF8Encoding]::new($false))
    $selectionFixtureProfile = (
        "legacy-ldg-depth4-upload-target-isolation-v1"
    )
    $selectionFixtureManifestHash = (
        Get-FileHash `
            -LiteralPath $isolatedManifestPath `
            -Algorithm SHA256
    ).Hash.ToLowerInvariant()
}
else {
    New-Item `
        -ItemType Junction `
        -Path $assetLink `
        -Target (Resolve-Path $AssetDirectory).Path | Out-Null
}

$stdoutPath = Join-Path $OutputDirectory "godot.stdout.log"
$stderrPath = Join-Path $OutputDirectory "godot.stderr.log"
$reportPath = Join-Path $OutputDirectory "runtime-report.json"
$importStdoutPath = Join-Path $OutputDirectory "import.stdout.log"
$importStderrPath = Join-Path $OutputDirectory "import.stderr.log"
$importProcess = Start-Process `
    -FilePath $GodotExecutable `
    -ArgumentList @(
        # Godot 4.7's windowed editor import can leave
        # EditorHelp::_regen_script_doc_thread racing EditorFileSystem
        # destruction during automatic exit. Import preparation does not
        # exercise the runtime renderer, so use the supported headless editor
        # path here; the actual scene immediately below still runs Vulkan
        # Forward+ with GPU validation.
        "--headless",
        "--path", $projectDirectory,
        "--editor",
        "--import",
        "--audio-driver", "Dummy"
    ) `
    -NoNewWindow `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $importStdoutPath `
    -RedirectStandardError $importStderrPath
if ($importProcess.ExitCode -ne 0) {
    throw "Legacy LDG runtime-smoke import failed. See $OutputDirectory"
}
$previousReport = $env:GDSPATIAL_LEGACY_LDG_RUNTIME_REPORT
$previousColdPartition = $env:GDSPATIAL_LEGACY_LDG_COLD_PARTITION
$previousRunId = $env:GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID
$previousStressDuration =
    $env:GDSPATIAL_LEGACY_LDG_STRESS_DURATION_SECONDS
$previousResAccessorDelay =
    $env:GDSPATIAL_RES_TEST_CONTENT_DELAY_MS
$previousResAccessorDelayUri =
    $env:GDSPATIAL_RES_TEST_CONTENT_DELAY_URI
$previousIoFailureUri =
    $env:GDSPATIAL_RES_TEST_IO_FAILURE_URI
$previousMalformedUri =
    $env:GDSPATIAL_RES_TEST_MALFORMED_URI
$previousDecodeFailureUri =
    $env:GDSPATIAL_PLY_TEST_DECODE_FAILURE_URI
$previousDepthFailureMode =
    $env:GDSPATIAL_LEGACY_LDG_DEPTH_FAILURE_MODE
$previousTreeDepth =
    $env:GDSPATIAL_LEGACY_LDG_TREE_DEPTH
$previousFailureScenario =
    $env:GDSPATIAL_LEGACY_LDG_FAILURE_SCENARIO
$previousBudgetCapScenario =
    $env:GDSPATIAL_LEGACY_LDG_BUDGET_CAP_SCENARIO
$previousDeviceGpuBytes =
    $env:GDSPATIAL_TEST_DEVICE_GPU_BYTES
$previousDeviceStagingBytes =
    $env:GDSPATIAL_TEST_DEVICE_STAGING_BYTES
$previousWorldDecodedBytes =
    $env:GDSPATIAL_TEST_WORLD_DECODED_BYTES
$previousWorldTransitionBytes =
    $env:GDSPATIAL_TEST_WORLD_TRANSITION_BYTES
$previousMaximumLoads =
    $env:GDSPATIAL_TEST_MAXIMUM_SIMULTANEOUS_TILE_LOADS
$previousOccupiedLoads =
    $env:GDSPATIAL_TEST_OCCUPY_LOAD_ADMISSIONS
$previousSelectionFixtureProfile =
    $env:GDSPATIAL_TEST_SELECTION_FIXTURE_PROFILE
$previousSelectionFixtureManifestHash =
    $env:GDSPATIAL_TEST_SELECTION_FIXTURE_MANIFEST_SHA256
$previousPckPath =
    $env:GDSPATIAL_LEGACY_LDG_PCK_PATH
$previousPckExpectedFiles =
    $env:GDSPATIAL_LEGACY_LDG_PCK_EXPECTED_FILES
$previousGaussianStreamingProfileMode =
    $env:GDSPATIAL_TEST_GAUSSIAN_STREAMING_PROFILE_MODE
$runId = [guid]::NewGuid().ToString("N")
$depthFailureUris = @{
    1 = "14_13479_4529.ply"
    2 = "15_26959_9058.ply"
    3 = "16_53919_18117.ply"
    4 = "17_107838_36235.ply"
}
$depthFailureUri = $depthFailureUris[$TreeDepth]
$quitAfterFrames = if ($ScenePath -in @(
    "res://lifecycle.tscn",
    "res://stress.tscn"
)) {
    500000
}
else {
    5400
}
$runtimeResolution = "$($RuntimeWidth)x$($RuntimeHeight)"
try {
    $env:GDSPATIAL_LEGACY_LDG_RUNTIME_REPORT = $reportPath
    $env:GDSPATIAL_LEGACY_LDG_COLD_PARTITION = $ColdPartition
    $env:GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID = $runId
    $env:GDSPATIAL_TEST_GAUSSIAN_STREAMING_PROFILE_MODE =
        $GaussianStreamingProfileMode
    $env:GDSPATIAL_LEGACY_LDG_STRESS_DURATION_SECONDS =
        if ($ScenePath -eq "res://stress.tscn") {
            [string]$StressDurationSeconds
        }
        else {
            $null
        }
    $env:GDSPATIAL_RES_TEST_CONTENT_DELAY_MS =
        [string]$TestResAccessorDelayMs
    $env:GDSPATIAL_RES_TEST_CONTENT_DELAY_URI = $null
    $env:GDSPATIAL_RES_TEST_IO_FAILURE_URI = $null
    $env:GDSPATIAL_RES_TEST_MALFORMED_URI = $null
    $env:GDSPATIAL_PLY_TEST_DECODE_FAILURE_URI = $null
    $env:GDSPATIAL_LEGACY_LDG_DEPTH_FAILURE_MODE =
        $DepthFailureMode
    $env:GDSPATIAL_LEGACY_LDG_TREE_DEPTH =
        [string]$TreeDepth
    $env:GDSPATIAL_LEGACY_LDG_FAILURE_SCENARIO =
        $FailureScenario
    $env:GDSPATIAL_LEGACY_LDG_BUDGET_CAP_SCENARIO =
        $BudgetCapScenario
    $env:GDSPATIAL_TEST_DEVICE_GPU_BYTES = $null
    $env:GDSPATIAL_TEST_DEVICE_STAGING_BYTES = $null
    $env:GDSPATIAL_TEST_WORLD_DECODED_BYTES = $null
    $env:GDSPATIAL_TEST_WORLD_TRANSITION_BYTES = $null
    $env:GDSPATIAL_TEST_MAXIMUM_SIMULTANEOUS_TILE_LOADS =
        $null
    $env:GDSPATIAL_TEST_OCCUPY_LOAD_ADMISSIONS = $null
    $env:GDSPATIAL_TEST_SELECTION_FIXTURE_PROFILE =
        $selectionFixtureProfile
    $env:GDSPATIAL_TEST_SELECTION_FIXTURE_MANIFEST_SHA256 =
        $selectionFixtureManifestHash
    $env:GDSPATIAL_LEGACY_LDG_PCK_PATH =
        if ($ScenePath -eq "res://pck.tscn") {
            (Resolve-Path -LiteralPath $MountedAssetPack).Path
        }
        else {
            $null
        }
    $env:GDSPATIAL_LEGACY_LDG_PCK_EXPECTED_FILES =
        if ($ScenePath -eq "res://pck.tscn") {
            @(
                $expectedTileset.uri
                @($assetManifest.contents | ForEach-Object {
                    [string]$_.uri
                })
            ) -join ";"
        }
        else {
            $null
        }
    if ($FailureScenario -eq "request") {
        $env:GDSPATIAL_TEST_MAXIMUM_SIMULTANEOUS_TILE_LOADS = "1"
        $env:GDSPATIAL_TEST_OCCUPY_LOAD_ADMISSIONS = "1"
    }
    elseif ($FailureScenario -eq "decoded") {
        $env:GDSPATIAL_TEST_WORLD_DECODED_BYTES = "1"
        $env:GDSPATIAL_TEST_MAXIMUM_SIMULTANEOUS_TILE_LOADS = "1"
    }
    elseif ($FailureScenario -eq "staging") {
        $env:GDSPATIAL_TEST_DEVICE_STAGING_BYTES = "1"
        $env:GDSPATIAL_TEST_MAXIMUM_SIMULTANEOUS_TILE_LOADS = "1"
    }
    elseif ($FailureScenario -eq "gpu") {
        $env:GDSPATIAL_TEST_DEVICE_GPU_BYTES = "1"
        $env:GDSPATIAL_TEST_MAXIMUM_SIMULTANEOUS_TILE_LOADS = "1"
    }
    elseif ($FailureScenario -eq "transition") {
        $env:GDSPATIAL_TEST_WORLD_TRANSITION_BYTES = "1"
        $env:GDSPATIAL_TEST_MAXIMUM_SIMULTANEOUS_TILE_LOADS = "1"
    }
    if ($BudgetCapScenario -eq "request_concurrency") {
        $env:GDSPATIAL_TEST_MAXIMUM_SIMULTANEOUS_TILE_LOADS = "2"
    }
    elseif ($BudgetCapScenario -eq "decoded_cpu") {
        $env:GDSPATIAL_TEST_WORLD_DECODED_BYTES = "134217728"
    }
    elseif ($BudgetCapScenario -eq "physical_gpu") {
        $env:GDSPATIAL_TEST_DEVICE_GPU_BYTES = "134217728"
    }
    elseif ($BudgetCapScenario -eq "staging") {
        $env:GDSPATIAL_TEST_DEVICE_STAGING_BYTES = "134217728"
    }
    elseif ($BudgetCapScenario -eq "core_transition") {
        $env:GDSPATIAL_TEST_WORLD_TRANSITION_BYTES = "134217728"
    }
    if ($DepthFailureMode -eq "io") {
        $env:GDSPATIAL_RES_TEST_IO_FAILURE_URI =
            $depthFailureUri
    }
    elseif ($DepthFailureMode -eq "malformed") {
        $env:GDSPATIAL_RES_TEST_MALFORMED_URI =
            $depthFailureUri
    }
    elseif ($DepthFailureMode -eq "decode") {
        $env:GDSPATIAL_PLY_TEST_DECODE_FAILURE_URI =
            $depthFailureUri
    }
    elseif ($DepthFailureMode -eq "budget") {
        $decodedCaps = @{
            1 = 1
            2 = 67108864
            3 = 268435456
            4 = 1073741824
        }
        $env:GDSPATIAL_TEST_WORLD_DECODED_BYTES =
            [string]$decodedCaps[$TreeDepth]
    }
    elseif (
        $DepthFailureMode -eq "upload" -and
        $TreeDepth -eq 4
    ) {
        # The complete 22-member NEAR replacement plus its retained MID
        # parent exceeds the ordinary 512 MiB decoded cap. This case isolates
        # the upload failure contract, so keep budget admission out of the
        # failure surface; Task 5.4 independently proves the real cap.
        $isolatedUploadCap = "4294967296"
        $env:GDSPATIAL_TEST_WORLD_DECODED_BYTES =
            $isolatedUploadCap
        $env:GDSPATIAL_TEST_DEVICE_GPU_BYTES =
            $isolatedUploadCap
        $env:GDSPATIAL_TEST_DEVICE_STAGING_BYTES =
            $isolatedUploadCap
        $env:GDSPATIAL_TEST_WORLD_TRANSITION_BYTES =
            $isolatedUploadCap
    }
    elseif ($DepthFailureMode -eq "cancellation") {
        $env:GDSPATIAL_RES_TEST_CONTENT_DELAY_URI =
            $depthFailureUri
        $env:GDSPATIAL_RES_TEST_CONTENT_DELAY_MS = "1200"
    }
    $process = Start-Process `
        -FilePath $GodotExecutable `
        -ArgumentList @(
            "--path", $projectDirectory,
            $ScenePath,
            "--resolution", $runtimeResolution,
            "--audio-driver", "Dummy",
            "--rendering-driver", "vulkan",
            "--rendering-method", "forward_plus",
            "--gpu-validation",
            "--quit-after", [string]$quitAfterFrames
        ) `
        -NoNewWindow `
        -Wait `
        -PassThru `
        -RedirectStandardOutput $stdoutPath `
        -RedirectStandardError $stderrPath
}
finally {
    $env:GDSPATIAL_LEGACY_LDG_RUNTIME_REPORT = $previousReport
    $env:GDSPATIAL_LEGACY_LDG_COLD_PARTITION = $previousColdPartition
    $env:GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID = $previousRunId
    $env:GDSPATIAL_LEGACY_LDG_STRESS_DURATION_SECONDS =
        $previousStressDuration
    $env:GDSPATIAL_RES_TEST_CONTENT_DELAY_MS =
        $previousResAccessorDelay
    $env:GDSPATIAL_RES_TEST_CONTENT_DELAY_URI =
        $previousResAccessorDelayUri
    $env:GDSPATIAL_RES_TEST_IO_FAILURE_URI =
        $previousIoFailureUri
    $env:GDSPATIAL_RES_TEST_MALFORMED_URI =
        $previousMalformedUri
    $env:GDSPATIAL_PLY_TEST_DECODE_FAILURE_URI =
        $previousDecodeFailureUri
    $env:GDSPATIAL_LEGACY_LDG_DEPTH_FAILURE_MODE =
        $previousDepthFailureMode
    $env:GDSPATIAL_LEGACY_LDG_TREE_DEPTH =
        $previousTreeDepth
    $env:GDSPATIAL_LEGACY_LDG_FAILURE_SCENARIO =
        $previousFailureScenario
    $env:GDSPATIAL_LEGACY_LDG_BUDGET_CAP_SCENARIO =
        $previousBudgetCapScenario
    $env:GDSPATIAL_TEST_DEVICE_GPU_BYTES =
        $previousDeviceGpuBytes
    $env:GDSPATIAL_TEST_DEVICE_STAGING_BYTES =
        $previousDeviceStagingBytes
    $env:GDSPATIAL_TEST_WORLD_DECODED_BYTES =
        $previousWorldDecodedBytes
    $env:GDSPATIAL_TEST_WORLD_TRANSITION_BYTES =
        $previousWorldTransitionBytes
    $env:GDSPATIAL_TEST_MAXIMUM_SIMULTANEOUS_TILE_LOADS =
        $previousMaximumLoads
    $env:GDSPATIAL_TEST_OCCUPY_LOAD_ADMISSIONS =
        $previousOccupiedLoads
    $env:GDSPATIAL_TEST_SELECTION_FIXTURE_PROFILE =
        $previousSelectionFixtureProfile
    $env:GDSPATIAL_TEST_SELECTION_FIXTURE_MANIFEST_SHA256 =
        $previousSelectionFixtureManifestHash
    $env:GDSPATIAL_LEGACY_LDG_PCK_PATH =
        $previousPckPath
    $env:GDSPATIAL_LEGACY_LDG_PCK_EXPECTED_FILES =
        $previousPckExpectedFiles
    $env:GDSPATIAL_TEST_GAUSSIAN_STREAMING_PROFILE_MODE =
        $previousGaussianStreamingProfileMode
}

$process.Refresh()
$runtimeExitCode = $process.ExitCode
$stdout = Get-Content -LiteralPath $stdoutPath -Raw -Encoding UTF8
$stderr = Get-Content -LiteralPath $stderrPath -Raw -Encoding UTF8
$combined = $stdout + "`n" + $stderr
$fatalDiagnostics = [regex]::Matches(
    $combined,
    "(?m)(SCRIPT ERROR|ERROR:|VUID-)"
).Count
$report = if (Test-Path -LiteralPath $reportPath -PathType Leaf) {
    Get-Content -LiteralPath $reportPath -Raw -Encoding UTF8 |
        ConvertFrom-Json
}
else {
    $null
}
$passed = $runtimeExitCode -eq 0 -and
    $null -ne $report -and
    $report.passed -eq $true -and
    [int64]$report.runtime_process_id -gt 0 -and
    $report.runtime_run_id -eq $runId -and
    $fatalDiagnostics -eq 0 -and
    $stdout.Contains("[gdspatial-legacy-ldg-runtime] PASS")
if (-not $passed) {
    Write-Warning (
        (
            "Runtime gate details: exit={0}, report={1}, " +
            "report_passed={2}, pid={3}, run_id_match={4}, " +
            "fatal_diagnostics={5}, marker={6}"
        ) -f
            $runtimeExitCode,
            ($null -ne $report),
            ($null -ne $report -and $report.passed -eq $true),
            $(if ($null -ne $report) {
                [int64]$report.runtime_process_id
            } else {
                0
            }),
            ($null -ne $report -and $report.runtime_run_id -eq $runId),
            $fatalDiagnostics,
            $stdout.Contains("[gdspatial-legacy-ldg-runtime] PASS")
    )
    Get-Content `
        -LiteralPath $stdoutPath `
        -Tail 180 `
        -ErrorAction SilentlyContinue
    Get-Content `
        -LiteralPath $stderrPath `
        -Tail 180 `
        -ErrorAction SilentlyContinue
    throw "Legacy LDG runtime smoke failed. See $OutputDirectory"
}

Write-Host (
    "[gdspatial-legacy-ldg-runtime] PASS; report: {0}" -f
        $reportPath
)
