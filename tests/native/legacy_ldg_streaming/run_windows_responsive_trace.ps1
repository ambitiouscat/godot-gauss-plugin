[CmdletBinding()]
param(
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$AssetDirectory = "",
    [string]$OutputDirectory = "",
    [ValidateSet("legacy", "manual", "manual_v2", "manual_v3")]
    [string]$GaussianStreamingProfileMode = "manual",
    [ValidateRange(0.001, 4096.0)]
    [double]$MaximumScreenSpaceError = 16.0,
    [ValidateSet("frozen", "observe")]
    [string]$TraceExpectationMode = "frozen",
    [switch]$CollectPairDistribution,
    [switch]$CaptureForegroundRear,
    [ValidatePattern('^$|^[0-9a-fA-F]{64}$')]
    [string]$ExpectedTilesetSha256 = "",
    [ValidatePattern('^legacy-ldg-v1-cold-[0-9]{3}$')]
    [string]$ColdPartition = "legacy-ldg-v1-cold-901",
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
        "tests\.artifacts\responsive-page-streaming\responsive-trace"
}

New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$OutputDirectory = (Resolve-Path $OutputDirectory).Path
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

foreach ($required in @(
    $GodotExecutable,
    (Join-Path $BuildDirectory "gdspatial_gaussian.dll"),
    (Join-Path $AssetDirectory "tileSet.json")
)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "Responsive trace input is missing: $required"
    }
}
$plyCount = @(Get-ChildItem `
    -LiteralPath $AssetDirectory `
    -Filter "*.ply" `
    -File).Count
if ($plyCount -ne 39) {
    throw "Responsive trace requires exactly 39 PLY contents; found $plyCount."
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
if ($actualTilesetHash -ne $requiredTilesetHash) {
    throw "Controlled tileSet.json SHA-256 mismatch."
}

$runId = [guid]::NewGuid().ToString("N")
$projectDirectory = Join-Path $OutputDirectory "project-$runId"
$binDirectory = Join-Path $projectDirectory "bin"
$godotCacheDirectory = Join-Path $projectDirectory ".godot"
$addonDirectory = Join-Path $projectDirectory "addons"
New-Item `
    -ItemType Directory `
    -Path $projectDirectory, $binDirectory, $godotCacheDirectory, $addonDirectory `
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
New-Item `
    -ItemType Junction `
    -Path $assetLink `
    -Target (Resolve-Path -LiteralPath $AssetDirectory).Path | Out-Null

$stdoutPath = Join-Path $OutputDirectory "godot.stdout.log"
$stderrPath = Join-Path $OutputDirectory "godot.stderr.log"
$reportPath = Join-Path $OutputDirectory "runtime-report.json"
$foregroundRearFirstPath = Join-Path `
    $OutputDirectory `
    "foreground-rear-first.png"
$foregroundRearSecondPath = Join-Path `
    $OutputDirectory `
    "foreground-rear-second.png"
$importStdoutPath = Join-Path $OutputDirectory "import.stdout.log"
$importStderrPath = Join-Path $OutputDirectory "import.stderr.log"
$importProcess = Start-Process `
    -FilePath $GodotExecutable `
    -ArgumentList @(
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
    throw "Responsive trace project import failed. See $OutputDirectory"
}

$maximumScreenSpaceErrorText = $MaximumScreenSpaceError.ToString(
    "R",
    [Globalization.CultureInfo]::InvariantCulture
)
$previousReport = $env:GDSPATIAL_LEGACY_LDG_RUNTIME_REPORT
$previousRunId = $env:GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID
$previousPartition = $env:GDSPATIAL_LEGACY_LDG_COLD_PARTITION
$previousProfileMode = $env:GDSPATIAL_TEST_GAUSSIAN_STREAMING_PROFILE_MODE
$previousMaximumScreenSpaceError =
    $env:GDSPATIAL_TEST_GAUSSIAN_STREAMING_MAXIMUM_SCREEN_SPACE_ERROR
$previousTraceExpectationMode =
    $env:GDSPATIAL_TEST_RESPONSIVE_TRACE_EXPECTATION_MODE
$previousCollectPairDistribution =
    $env:GDSPATIAL_TEST_RESPONSIVE_TRACE_COLLECT_PAIR_DISTRIBUTION
$previousCaptureForegroundRear =
    $env:GDSPATIAL_TEST_RESPONSIVE_TRACE_CAPTURE_FOREGROUND_REAR
$previousForegroundRearFirst =
    $env:GDSPATIAL_TEST_RESPONSIVE_TRACE_FOREGROUND_REAR_FIRST
$previousForegroundRearSecond =
    $env:GDSPATIAL_TEST_RESPONSIVE_TRACE_FOREGROUND_REAR_SECOND
$runtimeResolution = "$($RuntimeWidth)x$($RuntimeHeight)"
$process = $null
try {
    $env:GDSPATIAL_LEGACY_LDG_RUNTIME_REPORT = $reportPath
    $env:GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID = $runId
    $env:GDSPATIAL_LEGACY_LDG_COLD_PARTITION = $ColdPartition
    $env:GDSPATIAL_TEST_GAUSSIAN_STREAMING_PROFILE_MODE =
        $GaussianStreamingProfileMode
    $env:GDSPATIAL_TEST_GAUSSIAN_STREAMING_MAXIMUM_SCREEN_SPACE_ERROR =
        $maximumScreenSpaceErrorText
    $env:GDSPATIAL_TEST_RESPONSIVE_TRACE_EXPECTATION_MODE =
        $TraceExpectationMode
    $env:GDSPATIAL_TEST_RESPONSIVE_TRACE_COLLECT_PAIR_DISTRIBUTION =
        $(if ($CollectPairDistribution) { "1" } else { "0" })
    $env:GDSPATIAL_TEST_RESPONSIVE_TRACE_CAPTURE_FOREGROUND_REAR =
        $(if ($CaptureForegroundRear) { "1" } else { "0" })
    $env:GDSPATIAL_TEST_RESPONSIVE_TRACE_FOREGROUND_REAR_FIRST =
        $foregroundRearFirstPath
    $env:GDSPATIAL_TEST_RESPONSIVE_TRACE_FOREGROUND_REAR_SECOND =
        $foregroundRearSecondPath
    $process = Start-Process `
        -FilePath $GodotExecutable `
        -ArgumentList @(
            "--path", $projectDirectory,
            "res://responsive_trace.tscn",
            "--resolution", $runtimeResolution,
            "--audio-driver", "Dummy",
            "--rendering-driver", "vulkan",
            "--rendering-method", "forward_plus",
            "--gpu-validation",
            "--quit-after", "5400"
        ) `
        -NoNewWindow `
        -Wait `
        -PassThru `
        -RedirectStandardOutput $stdoutPath `
        -RedirectStandardError $stderrPath
}
finally {
    $env:GDSPATIAL_LEGACY_LDG_RUNTIME_REPORT = $previousReport
    $env:GDSPATIAL_LEGACY_LDG_RUNTIME_RUN_ID = $previousRunId
    $env:GDSPATIAL_LEGACY_LDG_COLD_PARTITION = $previousPartition
    $env:GDSPATIAL_TEST_GAUSSIAN_STREAMING_PROFILE_MODE = $previousProfileMode
    $env:GDSPATIAL_TEST_GAUSSIAN_STREAMING_MAXIMUM_SCREEN_SPACE_ERROR =
        $previousMaximumScreenSpaceError
    $env:GDSPATIAL_TEST_RESPONSIVE_TRACE_EXPECTATION_MODE =
        $previousTraceExpectationMode
    $env:GDSPATIAL_TEST_RESPONSIVE_TRACE_COLLECT_PAIR_DISTRIBUTION =
        $previousCollectPairDistribution
    $env:GDSPATIAL_TEST_RESPONSIVE_TRACE_CAPTURE_FOREGROUND_REAR =
        $previousCaptureForegroundRear
    $env:GDSPATIAL_TEST_RESPONSIVE_TRACE_FOREGROUND_REAR_FIRST =
        $previousForegroundRearFirst
    $env:GDSPATIAL_TEST_RESPONSIVE_TRACE_FOREGROUND_REAR_SECOND =
        $previousForegroundRearSecond
}

$runtimeExitCode = if ($null -ne $process) {
    $process.Refresh()
    $process.ExitCode
}
else {
    -1
}
$stdout = if (Test-Path -LiteralPath $stdoutPath -PathType Leaf) {
    Get-Content -LiteralPath $stdoutPath -Raw -Encoding UTF8
}
else {
    ""
}
$stderr = if (Test-Path -LiteralPath $stderrPath -PathType Leaf) {
    Get-Content -LiteralPath $stderrPath -Raw -Encoding UTF8
}
else {
    ""
}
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
$marker = $stdout.Contains("[gdspatial-responsive-trace]")
$expectedPhaseOrder = @(
    "far_settle",
    "far_orbit",
    "near_settle",
    "near_orbit_translation",
    "settle"
)
if ($CaptureForegroundRear) {
    $expectedPhaseOrder += "foreground_rear_settle"
}
$expectedPhaseOrder += @("reverse_mid_settle", "reverse_far_settle")
$foregroundRearCapture = if ($null -ne $report) {
    $report.foreground_rear_capture
}
else {
    $null
}
$runtimePassed = (
    $runtimeExitCode -eq 0 -and
    $null -ne $report -and
    [string]$report.schema -eq
        "gdspatial-responsive-gaussian-runtime-trace-v1" -and
    $report.passed -eq $true -and
    [int64]$report.runtime_process_id -gt 0 -and
    [string]$report.runtime_run_id -eq $runId -and
    $fatalDiagnostics -eq 0 -and
    $marker
)
$checks = [ordered]@{
    runtime_exit_zero = $runtimeExitCode -eq 0
    report_present = $null -ne $report
    input_configuration_present = (
        $null -ne $report -and
        $null -ne $report.input_configuration
    )
    input_maximum_screen_space_error = (
        $null -ne $report -and
        $null -ne $report.input_configuration -and
        [double]$report.input_configuration.maximum_screen_space_error -eq
            $MaximumScreenSpaceError
    )
    input_trace_expectation_mode = (
        $null -ne $report -and
        $null -ne $report.input_configuration -and
        [string]$report.input_configuration.trace_expectation_mode -eq
            $TraceExpectationMode
    )
    input_collect_pair_distribution = (
        $null -ne $report -and
        $null -ne $report.input_configuration -and
        [bool]$report.input_configuration.collect_pair_distribution -eq
            [bool]$CollectPairDistribution
    )
    input_capture_foreground_rear = (
        $null -ne $report -and
        $null -ne $report.input_configuration -and
        [bool]$report.input_configuration.capture_foreground_rear -eq
            [bool]$CaptureForegroundRear
    )
    pair_distribution_present_when_requested = (
        -not $CollectPairDistribution -or (
            $null -ne $report -and
            $null -ne $report.near_pair_distribution -and
            [bool]$report.near_pair_distribution.accepted
        )
    )
    report_schema = (
        $null -ne $report -and
        [string]$report.schema -eq
            "gdspatial-responsive-gaussian-runtime-trace-v1"
    )
    report_passed = ($null -ne $report -and $report.passed -eq $true)
    runtime_process_id = (
        $null -ne $report -and [int64]$report.runtime_process_id -gt 0
    )
    runtime_run_id_match = (
        $null -ne $report -and [string]$report.runtime_run_id -eq $runId
    )
    no_fatal_diagnostics = $fatalDiagnostics -eq 0
    responsive_trace_marker = $marker
    exact_content_count = (
        $null -ne $report -and [int]$report.content_count -eq 39
    )
    required_phase_order = (
        $null -ne $report -and
        (@($report.trace_contract.phase_order) -join ",") -eq
            ($expectedPhaseOrder -join ",")
    )
    foreground_rear_capture_present_when_requested = (
        -not $CaptureForegroundRear -or (
            $null -ne $foregroundRearCapture -and
            [bool]$foregroundRearCapture.accepted -and
            (Test-Path -LiteralPath $foregroundRearFirstPath -PathType Leaf) -and
            (Test-Path -LiteralPath $foregroundRearSecondPath -PathType Leaf) -and
            [string]$foregroundRearCapture.first.sha256 -eq (
                Get-FileHash `
                    -LiteralPath $foregroundRearFirstPath `
                    -Algorithm SHA256
            ).Hash.ToLowerInvariant() -and
            [string]$foregroundRearCapture.second.sha256 -eq (
                Get-FileHash `
                    -LiteralPath $foregroundRearSecondPath `
                    -Algorithm SHA256
            ).Hash.ToLowerInvariant()
        )
    )
    unavailable_telemetry_declared = (
        $null -ne $report -and
        @($report.unavailable_v3_telemetry).Count -ge 1
    )
}
$failedChecks = @(
    $checks.GetEnumerator() |
        Where-Object { -not $_.Value } |
        ForEach-Object { $_.Key }
)
$summary = [ordered]@{
    schema = "gdspatial-responsive-gaussian-runtime-trace-summary-v1"
    passed = $failedChecks.Count -eq 0
    source_revision = (& git -C $repositoryRoot rev-parse HEAD).Trim()
    runtime_profile_mode = $GaussianStreamingProfileMode
    maximum_screen_space_error = [double]$MaximumScreenSpaceError
    trace_expectation_mode = $TraceExpectationMode
    collect_pair_distribution = [bool]$CollectPairDistribution
    cold_partition = $ColdPartition
    runtime_resolution = $runtimeResolution
    input_configuration = [ordered]@{
        gaussian_streaming_profile_mode = $GaussianStreamingProfileMode
        maximum_screen_space_error = [double]$MaximumScreenSpaceError
        trace_expectation_mode = $TraceExpectationMode
        collect_pair_distribution = [bool]$CollectPairDistribution
        capture_foreground_rear = [bool]$CaptureForegroundRear
        cold_partition = $ColdPartition
        runtime_resolution = $runtimeResolution
    }
    content_count = $plyCount
    tileset_sha256 = $actualTilesetHash
    report_sha256 = if (Test-Path -LiteralPath $reportPath -PathType Leaf) {
        (Get-FileHash -LiteralPath $reportPath -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    else {
        ""
    }
    checks = $checks
    failed_checks = $failedChecks
    report = $report
}
$summaryPath = Join-Path $OutputDirectory "responsive-trace-summary.json"
[IO.File]::WriteAllText(
    $summaryPath,
    ($summary | ConvertTo-Json -Depth 100) + "`n",
    [Text.UTF8Encoding]::new($false))
if (-not $summary.passed) {
    Write-Warning (
        (
            "Responsive trace gate failed: exit={0}; diagnostics={1}; " +
            "failed={2}; see {3}"
        ) -f
            $runtimeExitCode,
            $fatalDiagnostics,
            ($failedChecks -join ", "),
            $OutputDirectory
    )
    Get-Content -LiteralPath $stdoutPath -Tail 180 -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $stderrPath -Tail 180 -ErrorAction SilentlyContinue
    throw "Responsive Gaussian trace failed. See $OutputDirectory"
}
Write-Host (
    "[gdspatial-responsive-trace] PASS; report={0}; summary={1}" -f
        $reportPath,
        $summaryPath
)
