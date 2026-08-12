[CmdletBinding()]
param(
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$AssetDirectory = "",
    [string]$OutputDirectory = ""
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
        "tests\.artifacts\legacy-ldg\gaussian-edition-independence-v1"
}
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$OutputDirectory = (Resolve-Path -LiteralPath $OutputDirectory).Path

$cachePath = Join-Path $BuildDirectory "CMakeCache.txt"
$targetGraphPath = Join-Path $BuildDirectory "gdspatial-target-graph.txt"
$ninjaPath = Join-Path $BuildDirectory "build.ninja"
$dllPath = Join-Path $BuildDirectory "gdspatial_gaussian.dll"
foreach ($required in @(
    $GodotExecutable,
    $cachePath,
    $targetGraphPath,
    $ninjaPath,
    $dllPath,
    (Join-Path $AssetDirectory "tileSet.json")
)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "Gaussian Edition independence input is missing: $required"
    }
}

$cache = Get-Content -LiteralPath $cachePath -Raw -Encoding UTF8
$targetGraph = Get-Content -LiteralPath $targetGraphPath -Raw -Encoding UTF8
$ninja = Get-Content -LiteralPath $ninjaPath -Raw -Encoding UTF8
$linkEdge = [regex]::Match(
    $ninja,
    "(?m)^build gdspatial_gaussian\.dll gdspatial_gaussian\.lib: .+$"
).Value
if ([string]::IsNullOrWhiteSpace($linkEdge)) {
    throw "Unable to locate the Gaussian Edition DLL link edge."
}

$configurationChecks = [ordered]@{
    cache_edition_gaussian =
        $cache.Contains("GDSPATIAL_EDITION:STRING=gaussian")
    target_graph_edition_gaussian =
        $targetGraph.Contains("edition=gaussian")
    target_graph_gaussian_enabled =
        $targetGraph.Contains("with_gaussian=ON")
    target_graph_mesh_disabled =
        $targetGraph.Contains("with_mesh_3d_tiles=OFF")
    target_graph_gaussian_feature_only =
        $targetGraph.Contains(
            "feature_targets=gdspatial_gaussian_feature"
        )
    target_graph_no_mesh_feature_target =
        -not $targetGraph.Contains("gdspatial_mesh_3d_tiles_feature")
    link_has_gaussian_feature =
        $linkEdge.Contains("gdspatial_gaussian_feature.lib")
    link_has_gaussian_renderer =
        $linkEdge.Contains("gdspatial_gaussian_renderer.lib")
    link_has_no_mesh_feature =
        -not $linkEdge.Contains("gdspatial_mesh_3d_tiles_feature")
}
foreach ($entry in $configurationChecks.GetEnumerator()) {
    if (-not $entry.Value) {
        throw "Gaussian Edition configuration check failed: $($entry.Key)"
    }
}

$dllBytes = [IO.File]::ReadAllBytes($dllPath)
$dllAscii = [Text.Encoding]::ASCII.GetString($dllBytes)
$requiredGaussianMarkers = @(
    "gdspatial.gaussian.gdscript_glsl_bridge.v1",
    "legacy-ldg-manifest-v1",
    "LegacyLdgGaussianResource"
)
$forbiddenMeshMarkers = @(
    "gdspatial.mesh.profile.v1",
    "gdspatial.mesh_3d_tiles.feature_adapter.v1",
    "mesh-profile-v1-strict-no-optional-codecs",
    "indexed-triangles-flat-normal-fallback-v1"
)
$markerChecks = [ordered]@{}
foreach ($marker in $requiredGaussianMarkers) {
    $present = $dllAscii.Contains($marker)
    $markerChecks["required:$marker"] = $present
    if (-not $present) {
        throw "Gaussian Edition DLL is missing required marker: $marker"
    }
}
foreach ($marker in $forbiddenMeshMarkers) {
    $absent = -not $dllAscii.Contains($marker)
    $markerChecks["forbidden:$marker"] = $absent
    if (-not $absent) {
        throw "Gaussian Edition DLL contains forbidden Mesh marker: $marker"
    }
}

$runtimeDirectory = Join-Path $OutputDirectory "runtime"
& (Join-Path $PSScriptRoot "run_windows_runtime_smoke.ps1") `
    -GodotExecutable $GodotExecutable `
    -BuildDirectory $BuildDirectory `
    -AssetDirectory $AssetDirectory `
    -OutputDirectory $runtimeDirectory `
    -ScenePath "res://main.tscn"

$runtimeReportPath = Join-Path $runtimeDirectory "runtime-report.json"
if (-not (Test-Path -LiteralPath $runtimeReportPath -PathType Leaf)) {
    throw "The full sample path did not emit its runtime report."
}
$runtimeReport = Get-Content `
    -LiteralPath $runtimeReportPath `
    -Raw `
    -Encoding UTF8 | ConvertFrom-Json
$editionIsolation = $runtimeReport.edition_isolation
$startup = $editionIsolation.startup
$streaming = $editionIsolation.streaming
$unload = $editionIsolation.unload
$runtimeChecks = [ordered]@{
    sample_passed = $runtimeReport.passed -eq $true
    startup_gaussian =
        $startup.edition -eq "gaussian" -and
        $startup.has_gaussian -eq $true
    startup_mesh_disabled =
        $startup.has_mesh_3d_tiles -eq $false
    gaussian_factory_registered =
        $startup.feature_factory_registered -eq $true -and
        $startup.feature_id -eq
            "gdspatial.gaussian.gdscript_glsl_bridge.v1"
    no_mesh_factory_registered =
        $startup.mesh_feature_factory_registered -eq $false -and
        [string]::IsNullOrEmpty([string]$startup.mesh_feature_id)
    gaussian_adapter_created =
        [int64]$streaming.feature_adapters_created -ge 1 -and
        [int64]$streaming.feature_live_adapters -ge 1
    no_mesh_adapter_created =
        [int64]$streaming.mesh_feature_adapters_created -eq 0 -and
        [int64]$streaming.mesh_feature_live_adapters -eq 0
    unload_drained_gaussian_adapter =
        [int64]$unload.feature_adapters_created -ge 1 -and
        [int64]$unload.feature_live_adapters -eq 0
    unload_has_no_mesh_adapter =
        [int64]$unload.mesh_feature_adapters_created -eq 0 -and
        [int64]$unload.mesh_feature_live_adapters -eq 0
}
foreach ($entry in $runtimeChecks.GetEnumerator()) {
    if (-not $entry.Value) {
        throw "Gaussian Edition runtime check failed: $($entry.Key)"
    }
}

$summary = [ordered]@{
    schema = "gdspatial-legacy-ldg-gaussian-edition-independence-v1"
    result = "PASS"
    dll = [ordered]@{
        path = $dllPath
        bytes = $dllBytes.Length
        sha256 = (
            Get-FileHash -LiteralPath $dllPath -Algorithm SHA256
        ).Hash.ToLowerInvariant()
    }
    configuration_checks = $configurationChecks
    binary_marker_checks = $markerChecks
    runtime_checks = $runtimeChecks
    runtime_report = [ordered]@{
        path = $runtimeReportPath
        sha256 = (
            Get-FileHash `
                -LiteralPath $runtimeReportPath `
                -Algorithm SHA256
        ).Hash.ToLowerInvariant()
        process_id = [int64]$runtimeReport.runtime_process_id
        selected = @($runtimeReport.streaming.stats.selected_g)
        decoded = @($runtimeReport.streaming.stats.decoded_g)
        ready = @($runtimeReport.streaming.stats.ready_g)
        resident = @($runtimeReport.streaming.stats.resident_g)
        startup_snapshot = $startup
        streaming_snapshot = $streaming
        unload_snapshot = $unload
    }
}
$summaryPath = Join-Path $OutputDirectory "summary.json"
[IO.File]::WriteAllText(
    $summaryPath,
    (($summary | ConvertTo-Json -Depth 20) + "`n"),
    [Text.UTF8Encoding]::new($false))

Write-Host "[gdspatial-legacy-ldg-edition] PASS"
Write-Host "[gdspatial-legacy-ldg-edition] Summary: $summaryPath"
