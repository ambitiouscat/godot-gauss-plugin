param(
    [string]$GodotExecutable = $env:GDGS_GODOT,
    [string]$OutputPath,
    [switch]$ExpectLegacyImport
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path

if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $workspaceRoot = Split-Path $repoRoot -Parent
    $candidates = @(
        (Join-Path $workspaceRoot 'godot_work\bin\godot.windows.editor.x86_64.mono.console.exe'),
        (Join-Path $workspaceRoot 'godot_work\bin\godot.windows.editor.x86_64.console.exe')
    )
    $GodotExecutable = $candidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
}
if ([string]::IsNullOrWhiteSpace($GodotExecutable) -or -not (Test-Path -LiteralPath $GodotExecutable -PathType Leaf)) {
    throw 'Godot editor executable not found. Pass -GodotExecutable or set GDGS_GODOT.'
}

$artifactRoot = Join-Path $repoRoot 'tests\.artifacts'
New-Item -ItemType Directory -Path $artifactRoot -Force | Out-Null
if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    $OutputPath = Join-Path $artifactRoot 'editor-scan-baseline.json'
} elseif (-not [IO.Path]::IsPathRooted($OutputPath)) {
    $OutputPath = Join-Path $repoRoot $OutputPath
}

# Generate and verify the deterministic fixtures first. The fixture report
# contains the exact user:// path created by Godot.
& (Join-Path $repoRoot 'tests\run_headless.ps1') -GodotExecutable $GodotExecutable
if ($LASTEXITCODE -ne 0) {
    throw "Fixture smoke suite failed with exit code $LASTEXITCODE"
}
$fixtureReport = Get-Content -LiteralPath (Join-Path $artifactRoot 'headless-tests.json') -Raw -Encoding UTF8 | ConvertFrom-Json
$fixturePath = $fixtureReport.details.fixtures.valid_standard_3.path
if (-not (Test-Path -LiteralPath $fixturePath -PathType Leaf)) {
    throw "Generated scan fixture not found: $fixturePath"
}

$runId = '{0}-{1}' -f (Get-Date -Format 'yyyyMMdd-HHmmss-fff'), $PID
$projectRoot = Join-Path $artifactRoot "editor-scan-project-$runId"
New-Item -ItemType Directory -Path $projectRoot -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $repoRoot 'tests\editor_scan_project\project.godot') -Destination (Join-Path $projectRoot 'project.godot')
New-Item -ItemType Directory -Path (Join-Path $projectRoot 'addons') -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $repoRoot 'addons\gdgs') -Destination (Join-Path $projectRoot 'addons\gdgs') -Recurse
New-Item -ItemType Directory -Path (Join-Path $projectRoot 'assets') -Force | Out-Null
Copy-Item -LiteralPath $fixturePath -Destination (Join-Path $projectRoot 'assets\scan_fixture.ply')

$diagnosticsPath = Join-Path $projectRoot 'diagnostics.json'
$env:GDGS_DIAGNOSTICS = '1'
$env:GDGS_DIAGNOSTICS_REPORT = $diagnosticsPath
$stopwatch = [Diagnostics.Stopwatch]::StartNew()
& $GodotExecutable --headless --path $projectRoot --import
$exitCode = $LASTEXITCODE
$stopwatch.Stop()
if ($exitCode -ne 0) {
    throw "Godot editor import failed with exit code $exitCode"
}
if (-not (Test-Path -LiteralPath $diagnosticsPath -PathType Leaf)) {
    throw "Diagnostics report was not written: $diagnosticsPath"
}

$diagnostics = Get-Content -LiteralPath $diagnosticsPath -Raw -Encoding UTF8 | ConvertFrom-Json
$importedFiles = @(Get-ChildItem -LiteralPath (Join-Path $projectRoot '.godot\imported') -File -ErrorAction SilentlyContinue)
$importedResources = @($importedFiles | Where-Object { $_.Extension -in @('.res', '.tres') })
$sourceImportMetadata = Join-Path $projectRoot 'assets\scan_fixture.ply.import'
$gaussianDestination = $null
if (Test-Path -LiteralPath $sourceImportMetadata -PathType Leaf) {
    $metadataText = Get-Content -LiteralPath $sourceImportMetadata -Raw -Encoding UTF8
    $destinationMatch = [regex]::Match($metadataText, '(?m)^path="res://([^"]+)"')
    if ($destinationMatch.Success) {
        $candidate = Join-Path $projectRoot ($destinationMatch.Groups[1].Value -replace '/', '\')
        if (Test-Path -LiteralPath $candidate -PathType Leaf) {
            $gaussianDestination = Get-Item -LiteralPath $candidate
        }
    }
}
$result = [ordered]@{
    schema = if ($ExpectLegacyImport) { 'gdgs-editor-scan-baseline-v1' } else { 'gdgs-editor-scan-lazy-v2' }
    captured_at = (Get-Date).ToString('o')
    godot_version = (& $GodotExecutable --version | Select-Object -First 1)
    clean_project = $projectRoot
    source = [ordered]@{
        filename = 'scan_fixture.ply'
        bytes = (Get-Item -LiteralPath (Join-Path $projectRoot 'assets\scan_fixture.ply')).Length
        sha256 = (Get-FileHash -LiteralPath (Join-Path $projectRoot 'assets\scan_fixture.ply') -Algorithm SHA256).Hash.ToLowerInvariant()
        point_count = 3
    }
    wall_time_ms = $stopwatch.Elapsed.TotalMilliseconds
    import_metadata_present = Test-Path -LiteralPath $sourceImportMetadata -PathType Leaf
    gaussian_imported_resource = if ($gaussianDestination) { [ordered]@{
        filename = $gaussianDestination.Name
        bytes = [long]$gaussianDestination.Length
        sha256 = (Get-FileHash -LiteralPath $gaussianDestination.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    } } else { $null }
    all_imported_resource_count = $importedResources.Count
    all_imported_resource_bytes = ($importedResources | Measure-Object Length -Sum).Sum
    diagnostics = $diagnostics
}

if ($ExpectLegacyImport) {
    if (-not $result.import_metadata_present) {
        throw 'Godot did not create source import metadata for the recognized PLY.'
    }
    if (-not $gaussianDestination) {
        throw 'Godot import metadata did not resolve to a Gaussian .res artifact.'
    }
    if ($diagnostics.import_invocations -ne 1 -or $diagnostics.decoder_invocations -ne 1 -or $diagnostics.builder_invocations -ne 1) {
        throw "Expected one automatic import/decode/build, got import=$($diagnostics.import_invocations), decode=$($diagnostics.decoder_invocations), build=$($diagnostics.builder_invocations)"
    }
} else {
    if ($gaussianDestination) {
        throw "Lazy scan unexpectedly generated Gaussian resource: $($gaussianDestination.FullName)"
    }
    if ($diagnostics.import_invocations -ne 0 -or $diagnostics.decoder_invocations -ne 0 -or $diagnostics.builder_invocations -ne 0) {
        throw "Expected zero automatic import/decode/build calls, got import=$($diagnostics.import_invocations), decode=$($diagnostics.decoder_invocations), build=$($diagnostics.builder_invocations)"
    }
}

[IO.File]::WriteAllText($OutputPath, ($result | ConvertTo-Json -Depth 10), [Text.UTF8Encoding]::new($false))
Write-Output "editor_scan_report=$OutputPath"
Write-Output "wall_time_ms=$($stopwatch.Elapsed.TotalMilliseconds)"
Write-Output "import_invocations=$($diagnostics.import_invocations)"
Write-Output "decoder_invocations=$($diagnostics.decoder_invocations)"
Write-Output "builder_invocations=$($diagnostics.builder_invocations)"
Write-Output "gaussian_imported_resource_bytes=$(if ($result.gaussian_imported_resource) { $result.gaussian_imported_resource.bytes } else { 0 })"
