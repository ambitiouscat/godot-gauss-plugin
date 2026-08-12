param(
    [string]$GodotExecutable = "",
    [string]$GodotCppDirectory = "",
    [string]$LocalTilesetPath = "",
    [string]$Generator = "Visual Studio 17 2022"
)

$ErrorActionPreference = "Stop"
$sourceRoot = $PSScriptRoot
$repoRoot = (Resolve-Path (Join-Path $sourceRoot "..\..\..")).Path
$artifactRoot = Join-Path $repoRoot "tests\.artifacts\native-bridge-smoke"
$runtimeProject = Join-Path $artifactRoot "build\runtime_project"
$libraryPath = Join-Path $runtimeProject "bin\gdgs_bridge_smoke.windows.editor.x86_64.dll"
$resultPath = Join-Path $runtimeProject "ldg-normalizer-result.json"
$placementPath = Join-Path $runtimeProject "ldg-placement.png"
$summaryPath = Join-Path $artifactRoot "dg3-legacy-ldg-summary.json"
$expectedDatasetHash = "e55c27caf6f08112ae8db32a07e3fb49c65ea2f241d5f919b90c32e628057201"
$fixtureManifestPath = Join-Path $sourceRoot "fixtures\ldg\manifest.json"

$fixtureManifest = Get-Content -LiteralPath $fixtureManifestPath -Raw | ConvertFrom-Json
foreach ($fixture in $fixtureManifest.fixtures) {
    $fixturePath = Join-Path (Split-Path $fixtureManifestPath -Parent) $fixture.path
    if (-not (Test-Path -LiteralPath $fixturePath -PathType Leaf)) {
        throw "Declared Legacy LDG fixture not found: $fixturePath"
    }
    $actualFixtureHash = (Get-FileHash -LiteralPath $fixturePath -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actualFixtureHash -ne $fixture.sha256) {
        throw "Legacy LDG fixture hash mismatch for $($fixture.path). Expected $($fixture.sha256), got $actualFixtureHash"
    }
}

if ([string]::IsNullOrWhiteSpace($LocalTilesetPath)) {
    $LocalTilesetPath = $env:GDGS_LDG_TILESET
}
if ([string]::IsNullOrWhiteSpace($LocalTilesetPath) -or -not (Test-Path -LiteralPath $LocalTilesetPath -PathType Leaf)) {
    throw "Controlled local tileSet.json not found: $LocalTilesetPath"
}
$LocalTilesetPath = (Resolve-Path -LiteralPath $LocalTilesetPath).Path
$actualDatasetHash = (Get-FileHash -LiteralPath $LocalTilesetPath -Algorithm SHA256).Hash.ToLowerInvariant()
if ($actualDatasetHash -ne $expectedDatasetHash) {
    throw "Controlled local tileSet.json hash mismatch. Expected $expectedDatasetHash, got $actualDatasetHash"
}

$bridgeArguments = @{
    Generator = $Generator
}
if (-not [string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $bridgeArguments.GodotExecutable = $GodotExecutable
}
if (-not [string]::IsNullOrWhiteSpace($GodotCppDirectory)) {
    $bridgeArguments.GodotCppDirectory = $GodotCppDirectory
}
& (Join-Path $sourceRoot "run_bridge_smoke.ps1") @bridgeArguments
if ($LASTEXITCODE -ne 0) {
    throw "DG-2A prerequisite smoke failed with exit code $LASTEXITCODE."
}

if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $GodotExecutable = $env:GDGS_GODOT
}
if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $searchRoot = $repoRoot
    for ($depth = 0; $depth -lt 6; $depth++) {
        $candidate = Join-Path $searchRoot "godot_work\bin\godot.windows.editor.x86_64.mono.console.exe"
        if (Test-Path -LiteralPath $candidate -PathType Leaf) {
            $GodotExecutable = $candidate
            break
        }
        $parent = Split-Path $searchRoot -Parent
        if ([string]::IsNullOrWhiteSpace($parent) -or $parent -eq $searchRoot) {
            break
        }
        $searchRoot = $parent
    }
}
if ([string]::IsNullOrWhiteSpace($GodotExecutable) -or -not (Test-Path -LiteralPath $GodotExecutable -PathType Leaf)) {
    throw "Godot executable not found after DG-2A smoke: $GodotExecutable"
}
$GodotExecutable = (Resolve-Path -LiteralPath $GodotExecutable).Path

Remove-Item -LiteralPath $resultPath -Force -ErrorAction SilentlyContinue
Remove-Item -LiteralPath $placementPath -Force -ErrorAction SilentlyContinue
$stdoutPath = Join-Path $artifactRoot "dg3.stdout.log"
$stderrPath = Join-Path $artifactRoot "dg3.stderr.log"
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $GodotExecutable --path $runtimeProject --audio-driver Dummy --rendering-driver vulkan --rendering-method forward_plus res://ldg_normalizer_smoke.tscn -- "--gdgs-local-tileset=$LocalTilesetPath" 1> $stdoutPath 2> $stderrPath
$runExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction

$combinedLog = @(
    (Get-Content -LiteralPath $stdoutPath -Raw -ErrorAction SilentlyContinue),
    (Get-Content -LiteralPath $stderrPath -Raw -ErrorAction SilentlyContinue)
) -join "`n"
$targetErrors = @($combinedLog -split "`r?`n" | Where-Object {
    $_ -match "^SCRIPT ERROR:" -or
    $_ -match "^ERROR:" -or
    $_ -match "GDGS_LDG_RESULT_WRITE_FAILED"
})
if ($runExit -ne 0 -or -not (Test-Path -LiteralPath $resultPath -PathType Leaf)) {
    $targetErrors | Select-Object -First 60 | ForEach-Object { Write-Warning $_ }
    Get-Content -LiteralPath $stdoutPath -Tail 80 -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $stderrPath -Tail 80 -ErrorAction SilentlyContinue
    throw "Legacy LDG normalizer smoke failed with exit code $runExit."
}

$result = Get-Content -LiteralPath $resultPath -Raw | ConvertFrom-Json
$ok = [bool]$result.ok -and [bool]$result.visible_placement.ok -and (Test-Path -LiteralPath $placementPath -PathType Leaf) -and $targetErrors.Count -eq 0
$summary = [ordered]@{
    schema = "gdgs-dg3-legacy-ldg-summary-v1"
    captured_at = (Get-Date).ToUniversalTime().ToString("o")
    ok = $ok
    controlled_local_dataset = [ordered]@{
        redistributed = $false
        sha256 = $actualDatasetHash
        bytes = (Get-Item -LiteralPath $LocalTilesetPath).Length
        node_count = [int64]$result.local_dataset.stats.node_count
        uri_count = [int64]$result.local_dataset.stats.uri_count
        replace_count = [int64]$result.local_dataset.stats.replace_count
    }
    fixtures = @($fixtureManifest.fixtures)
    native_library = [ordered]@{
        packaged = $false
        bytes = (Get-Item -LiteralPath $libraryPath).Length
        sha256 = (Get-FileHash -LiteralPath $libraryPath -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    strict_errors = @($result.fixture.strict_errors)
    compatibility_rewrite_count = @($result.fixture.provenance).Count
    coordinate = $result.fixture.coordinate
    gcj02 = $result.gcj02
    camera_golden = $result.camera_golden
    visible_placement = [ordered]@{
        ok = [bool]$result.visible_placement.ok
        image_size = @($result.visible_placement.image_size)
        center_pixel = @($result.visible_placement.center_pixel)
        center_contrast = [double]$result.visible_placement.center_contrast
        png_bytes = if (Test-Path -LiteralPath $placementPath -PathType Leaf) { (Get-Item -LiteralPath $placementPath).Length } else { 0 }
        png_sha256 = if (Test-Path -LiteralPath $placementPath -PathType Leaf) { (Get-FileHash -LiteralPath $placementPath -Algorithm SHA256).Hash.ToLowerInvariant() } else { "" }
    }
    validation_error_count = $targetErrors.Count
    failures = @($result.failures)
}
$summary | ConvertTo-Json -Depth 30 | Set-Content -LiteralPath $summaryPath -Encoding UTF8

Write-Host "[gdgs-dg3] Summary: $summaryPath"
if (-not $ok) {
    $targetErrors | Select-Object -First 60 | ForEach-Object { Write-Warning $_ }
    exit 1
}
Write-Host "[gdgs-dg3] PASS: Legacy LDG strict rejection, bounded normalization, URI preservation, and coordinate policy"
exit 0
