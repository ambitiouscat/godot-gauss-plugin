param(
    [string]$GaussTestPath,
    [string]$GodotExecutable = $env:GDGS_GODOT,
    [string]$OutputPath
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$workspaceRoot = Split-Path $repoRoot -Parent
if ([string]::IsNullOrWhiteSpace($GaussTestPath)) {
    $GaussTestPath = Join-Path $workspaceRoot 'gauss-test'
}
$GaussTestPath = (Resolve-Path -LiteralPath $GaussTestPath).Path

if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $candidates = @(
        (Join-Path $workspaceRoot 'godot_work\bin\godot.windows.editor.x86_64.mono.console.exe'),
        (Join-Path $workspaceRoot 'godot_work\bin\godot.windows.editor.x86_64.console.exe')
    )
    $GodotExecutable = $candidates | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
}
if ([string]::IsNullOrWhiteSpace($GodotExecutable) -or -not (Test-Path -LiteralPath $GodotExecutable -PathType Leaf)) {
    throw 'Godot editor executable not found. Pass -GodotExecutable or set GDGS_GODOT.'
}

$sourceRoot = Join-Path $GaussTestPath 'ldg_plys'
$tileSetPath = Join-Path $sourceRoot 'tileSet.json'
$plyFiles = @(Get-ChildItem -LiteralPath $sourceRoot -Filter '*.ply' -File | Sort-Object Name)
if ($plyFiles.Count -ne 39) {
    throw "Expected 39 PLY files in $sourceRoot, found $($plyFiles.Count)."
}
if (-not (Test-Path -LiteralPath $tileSetPath -PathType Leaf)) {
    throw "Expected TileSet manifest: $tileSetPath"
}

$artifactRoot = Join-Path $repoRoot 'tests\.artifacts'
New-Item -ItemType Directory -Path $artifactRoot -Force | Out-Null
if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    $OutputPath = Join-Path $artifactRoot 'gauss-test-acceptance.json'
} elseif (-not [IO.Path]::IsPathRooted($OutputPath)) {
    $OutputPath = Join-Path $repoRoot $OutputPath
}
$runId = '{0}-{1}' -f (Get-Date -Format 'yyyyMMdd-HHmmss-fff'), $PID
$projectRoot = Join-Path $artifactRoot "gauss-test-acceptance-project-$runId"
New-Item -ItemType Directory -Path $projectRoot -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $repoRoot 'tests\editor_scan_project\project.godot') -Destination $projectRoot
Copy-Item -LiteralPath (Join-Path $repoRoot 'tests\acceptance\gauss_test_acceptance.gd') -Destination $projectRoot
New-Item -ItemType Directory -Path (Join-Path $projectRoot 'addons') -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $repoRoot 'addons\gdgs') -Destination (Join-Path $projectRoot 'addons\gdgs') -Recurse
New-Item -ItemType Directory -Path (Join-Path $projectRoot 'ldg_plys') -Force | Out-Null
Copy-Item -LiteralPath $tileSetPath -Destination (Join-Path $projectRoot 'ldg_plys\tileSet.json')

$stagingModes = [Collections.Generic.HashSet[string]]::new()
foreach ($source in $plyFiles) {
    $destination = Join-Path $projectRoot "ldg_plys\$($source.Name)"
    try {
        New-Item -ItemType HardLink -Path $destination -Target $source.FullName -ErrorAction Stop | Out-Null
        $null = $stagingModes.Add('hardlink')
    } catch {
        Copy-Item -LiteralPath $source.FullName -Destination $destination
        $null = $stagingModes.Add('copy')
    }
}

$sceneLines = [Collections.Generic.List[string]]::new()
$sceneLines.Add('[gd_scene load_steps=2 format=3]')
$sceneLines.Add('')
$sceneLines.Add('[ext_resource type="Script" path="res://addons/gdgs/runtime/nodes/gaussian_splat_node.gd" id="1_node"]')
$sceneLines.Add('')
$sceneLines.Add('[node name="LazyGaussianSources" type="Node3D"]')
for ($index = 0; $index -lt $plyFiles.Count; $index++) {
    $sceneLines.Add('')
    $sceneLines.Add("[node name=`"GaussianSource$index`" type=`"VisualInstance3D`" parent=`".`"]")
    $sceneLines.Add('script = ExtResource("1_node")')
    $sceneLines.Add("source_path = `"res://ldg_plys/$($plyFiles[$index].Name)`"")
}
[IO.File]::WriteAllLines((Join-Path $projectRoot 'lazy_scene.tscn'), $sceneLines, [Text.UTF8Encoding]::new($false))

function Invoke-GodotChecked {
    param(
        [Parameter(Mandatory)][string[]]$Arguments,
        [Parameter(Mandatory)][string]$Label
    )
    $stdoutPath = Join-Path $projectRoot "$Label-stdout.log"
    $stderrPath = Join-Path $projectRoot "$Label-stderr.log"
    foreach ($logPath in @($stdoutPath, $stderrPath)) {
        if (Test-Path -LiteralPath $logPath -PathType Leaf) {
            Remove-Item -LiteralPath $logPath -Force
        }
    }
    $process = Start-Process -FilePath $GodotExecutable -ArgumentList $Arguments -NoNewWindow -Wait -PassThru -RedirectStandardOutput $stdoutPath -RedirectStandardError $stderrPath
    $stdout = @(Get-Content -LiteralPath $stdoutPath -ErrorAction SilentlyContinue)
    $stderr = @(Get-Content -LiteralPath $stderrPath -ErrorAction SilentlyContinue)
    $stdout | ForEach-Object { Write-Output $_ }
    $stderr | ForEach-Object { Write-Output $_ }
    $combined = (@($stdout) + @($stderr)) -join "`n"
    if ($combined -match '(?m)(SCRIPT ERROR:|^ERROR:)') {
        throw "Godot emitted a script/runtime error during $Label."
    }
    return [pscustomobject]@{ ExitCode = $process.ExitCode; Stdout = $stdoutPath; Stderr = $stderrPath }
}

$diagnosticsPath = Join-Path $projectRoot 'editor-scan-diagnostics.json'
$env:GDGS_DIAGNOSTICS = '1'
$env:GDGS_DIAGNOSTICS_REPORT = $diagnosticsPath
$scanWatch = [Diagnostics.Stopwatch]::StartNew()
$scan = Invoke-GodotChecked -Arguments @('--headless', '--path', $projectRoot, '--import') -Label 'editor-scan'
if ($scan.ExitCode -eq -1073741819) {
    if (Test-Path -LiteralPath $diagnosticsPath -PathType Leaf) {
        Remove-Item -LiteralPath $diagnosticsPath -Force
    }
    Write-Warning 'Godot hit the known first-scan access violation; retrying this isolated scan once.'
    $scan = Invoke-GodotChecked -Arguments @('--headless', '--path', $projectRoot, '--import') -Label 'editor-scan-retry'
}
$scanWatch.Stop()
if ($scan.ExitCode -ne 0) {
    throw "Godot editor scan failed with exit code $($scan.ExitCode)."
}
if (-not (Test-Path -LiteralPath $diagnosticsPath -PathType Leaf)) {
    throw "Editor scan did not write diagnostics: $diagnosticsPath"
}
$scanDiagnostics = Get-Content -LiteralPath $diagnosticsPath -Raw -Encoding UTF8 | ConvertFrom-Json
if ($scanDiagnostics.import_invocations -ne 0 -or $scanDiagnostics.decoder_invocations -ne 0 -or $scanDiagnostics.builder_invocations -ne 0) {
    throw "Expected zero automatic Gaussian work, got import=$($scanDiagnostics.import_invocations), decode=$($scanDiagnostics.decoder_invocations), build=$($scanDiagnostics.builder_invocations)."
}
$sourceImportMetadata = @(Get-ChildItem -LiteralPath (Join-Path $projectRoot 'ldg_plys') -Filter '*.ply.import' -File -ErrorAction SilentlyContinue)
if ($sourceImportMetadata.Count -ne 0) {
    throw "Editor scan created $($sourceImportMetadata.Count) PLY import sidecar(s)."
}
$largeImportedResources = @(Get-ChildItem -LiteralPath (Join-Path $projectRoot '.godot\imported') -File -ErrorAction SilentlyContinue | Where-Object { $_.Extension -in @('.res', '.tres') -and $_.Length -gt 2MB })
if ($largeImportedResources.Count -ne 0) {
    throw "Editor scan created $($largeImportedResources.Count) expanded resource artifact(s) larger than 2 MiB."
}

$representative = $plyFiles | Where-Object { $_.Name -eq '17_107840_36239.ply' } | Select-Object -First 1
if ($null -eq $representative) {
    $representative = $plyFiles | Sort-Object Length | Select-Object -Index ([Math]::Floor($plyFiles.Count / 2))
}
$runtimePath = Join-Path $projectRoot 'gauss-test-runtime.json'
if (Test-Path -LiteralPath $runtimePath -PathType Leaf) {
    Remove-Item -LiteralPath $runtimePath -Force
}
$runtime = Invoke-GodotChecked -Arguments @(
    '--headless',
    '--path', $projectRoot,
    '--quit-after', '120000',
    '--script', 'res://gauss_test_acceptance.gd',
    '--',
    "--source=res://ldg_plys/$($representative.Name)",
    '--scene=res://lazy_scene.tscn',
    "--output=$runtimePath"
) -Label 'runtime-acceptance'
if ($runtime.ExitCode -ne 0) {
    throw "Godot runtime acceptance failed with exit code $($runtime.ExitCode)."
}
if (-not (Test-Path -LiteralPath $runtimePath -PathType Leaf)) {
    throw "Runtime acceptance did not write a fresh report: $runtimePath"
}
$runtimeReport = Get-Content -LiteralPath $runtimePath -Raw -Encoding UTF8 | ConvertFrom-Json
if (-not $runtimeReport.ok) {
    throw "Runtime acceptance report failed: $($runtimeReport.failures -join '; ')"
}

$result = [ordered]@{
    schema = 'gdgs-gauss-test-acceptance-summary-v1'
    captured_at = (Get-Date).ToString('o')
    repository_commit_before_change = (git -C $repoRoot rev-parse HEAD).Trim()
    godot_version = (& $GodotExecutable --version | Select-Object -First 1)
    isolated_project = $projectRoot
    source_staging = @($stagingModes | Sort-Object)
    dataset = [ordered]@{
        path = $sourceRoot
        redistribution_status = 'Local acceptance dataset only; no source asset is copied into the repository history'
        ply_count = $plyFiles.Count
        source_bytes = [long](($plyFiles | Measure-Object Length -Sum).Sum)
        tileset_bytes = (Get-Item -LiteralPath $tileSetPath).Length
        tileset_sha256 = (Get-FileHash -LiteralPath $tileSetPath -Algorithm SHA256).Hash.ToLowerInvariant()
        representative_source = $representative.Name
    }
    editor_scan = [ordered]@{
        wall_time_ms = $scanWatch.Elapsed.TotalMilliseconds
        automatic_import_invocations = $scanDiagnostics.import_invocations
        automatic_decoder_invocations = $scanDiagnostics.decoder_invocations
        automatic_builder_invocations = $scanDiagnostics.builder_invocations
        ply_import_sidecar_count = $sourceImportMetadata.Count
        expanded_gaussian_resource_count = $largeImportedResources.Count
        diagnostics = $scanDiagnostics
    }
    runtime = $runtimeReport
}
[IO.File]::WriteAllText($OutputPath, ($result | ConvertTo-Json -Depth 20), [Text.UTF8Encoding]::new($false))
Write-Output "gauss_test_acceptance_report=$OutputPath"
Write-Output "scan_wall_time_ms=$($scanWatch.Elapsed.TotalMilliseconds)"
Write-Output "automatic_decoder_invocations=$($scanDiagnostics.decoder_invocations)"
Write-Output "automatic_builder_invocations=$($scanDiagnostics.builder_invocations)"
Write-Output "representative_source=$($representative.Name)"
Write-Output "representative_load_usec=$($runtimeReport.runtime_lifecycle.shared_retry_elapsed_usec)"
