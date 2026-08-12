param(
    [string]$GodotExecutable = $env:GDGS_GODOT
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

& (Join-Path $repoRoot 'tests\run_headless.ps1') -GodotExecutable $GodotExecutable
if ($LASTEXITCODE -ne 0) {
    throw "Fixture smoke suite failed with exit code $LASTEXITCODE"
}

$artifactRoot = Join-Path $repoRoot 'tests\.artifacts'
$runId = '{0}-{1}' -f (Get-Date -Format 'yyyyMMdd-HHmmss-fff'), $PID
$projectRoot = Join-Path $artifactRoot "export-smoke-project-$runId"
New-Item -ItemType Directory -Path $projectRoot -Force | Out-Null

$templateRoot = Join-Path $repoRoot 'tests\export_smoke_project'
Copy-Item -LiteralPath (Join-Path $templateRoot 'project.godot') -Destination $projectRoot
Copy-Item -LiteralPath (Join-Path $templateRoot 'export_presets.cfg') -Destination $projectRoot
Copy-Item -LiteralPath (Join-Path $templateRoot 'main.tscn') -Destination $projectRoot
Copy-Item -LiteralPath (Join-Path $templateRoot 'runtime_smoke.gd') -Destination $projectRoot
New-Item -ItemType Directory -Path (Join-Path $projectRoot 'addons') -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $repoRoot 'addons\gdgs') -Destination (Join-Path $projectRoot 'addons\gdgs') -Recurse
New-Item -ItemType Directory -Path (Join-Path $projectRoot 'assets') -Force | Out-Null

$fixtureRoot = Join-Path $artifactRoot 'runtime-fixtures'
$fixtureNames = @(
    'valid_standard_3.ply',
    'valid_compressed_3.compressed.ply',
    'valid_legacy_3.splat',
    'valid_bundled_v2_3.sog'
)
foreach ($fixtureName in $fixtureNames) {
    Copy-Item -LiteralPath (Join-Path $fixtureRoot $fixtureName) -Destination (Join-Path $projectRoot 'assets')
}

New-Item -ItemType Directory -Path (Join-Path $projectRoot 'build') -Force | Out-Null
$packPath = Join-Path $projectRoot 'build\gdgs-smoke.pck'
$reportPath = Join-Path $projectRoot 'export-smoke-report.json'
$env:GDGS_DIAGNOSTICS = '1'

& $GodotExecutable --headless --path $projectRoot --export-pack 'GDGS Smoke' $packPath
$exportExitCode = $LASTEXITCODE
if ($exportExitCode -eq -1073741819) {
    Write-Warning 'Godot hit the known first-scan access violation; retrying this export once.'
    & $GodotExecutable --headless --path $projectRoot --export-pack 'GDGS Smoke' $packPath
    $exportExitCode = $LASTEXITCODE
}
if ($exportExitCode -ne 0) {
    throw "Export pack failed with exit code $exportExitCode"
}
if (-not (Test-Path -LiteralPath $packPath -PathType Leaf)) {
    throw "Export pack was not created: $packPath"
}

$env:GDGS_EXPORT_SMOKE_REPORT = $reportPath
& $GodotExecutable --headless --quit-after 6000 --main-pack $packPath
$runtimeExitCode = $LASTEXITCODE
if ($runtimeExitCode -ne 0) {
    throw "Exported smoke runtime failed with exit code $runtimeExitCode"
}
if (-not (Test-Path -LiteralPath $reportPath -PathType Leaf)) {
    throw "Exported smoke runtime did not write its report: $reportPath"
}
$report = Get-Content -LiteralPath $reportPath -Raw -Encoding UTF8 | ConvertFrom-Json
if (-not $report.ok) {
    throw "Exported smoke report failed: $($report | ConvertTo-Json -Depth 10 -Compress)"
}

Write-Output "export_smoke_report=$reportPath"
Write-Output "pack_path=$packPath"
Write-Output "pack_bytes=$((Get-Item -LiteralPath $packPath).Length)"
Write-Output "loaded_source_count=$(@($report.details.sources.PSObject.Properties).Count)"
