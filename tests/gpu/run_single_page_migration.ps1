param(
    [string]$GodotExecutable = "",
    [string]$SourcePath = "",
    [string]$ExtensionBinary = ""
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$artifactRoot = Join-Path $repoRoot "tests\.artifacts\gpu-safety"
$fixtureRoot = Join-Path $repoRoot "tests\.artifacts\gpu-fixtures"
$runProjectRoot = $repoRoot
New-Item -ItemType Directory -Force -Path $artifactRoot, $fixtureRoot | Out-Null

if (-not [string]::IsNullOrWhiteSpace($ExtensionBinary)) {
    if (-not (Test-Path -LiteralPath $ExtensionBinary -PathType Leaf)) {
        throw "GDExtension binary not found: $ExtensionBinary"
    }
    $runProjectRoot = Join-Path $artifactRoot "single-page-native-project"
    if (Test-Path -LiteralPath $runProjectRoot) {
        Remove-Item -LiteralPath $runProjectRoot -Recurse -Force
    }
    New-Item -ItemType Directory -Force -Path $runProjectRoot | Out-Null
    Copy-Item `
        -LiteralPath (Join-Path $repoRoot "project.godot") `
        -Destination $runProjectRoot `
        -Force
    Copy-Item `
        -LiteralPath (Join-Path $repoRoot "addons") `
        -Destination $runProjectRoot `
        -Recurse `
        -Force
    New-Item `
        -ItemType Directory `
        -Force `
        -Path (Join-Path $runProjectRoot "tests") | Out-Null
    Copy-Item `
        -LiteralPath (Join-Path $repoRoot "tests\gpu") `
        -Destination (Join-Path $runProjectRoot "tests") `
        -Recurse `
        -Force
    Copy-Item `
        -LiteralPath (Resolve-Path $ExtensionBinary).Path `
        -Destination (Join-Path $runProjectRoot "gdspatial_complete.dll") `
        -Force
    Copy-Item `
        -LiteralPath (Join-Path $repoRoot "tests\native\gaussian_runtime_smoke\project\gdspatial.gdextension") `
        -Destination (Join-Path $runProjectRoot "gdspatial.gdextension") `
        -Force
    $fixtureRoot = Join-Path $runProjectRoot "tests\.artifacts\gpu-fixtures"
    New-Item -ItemType Directory -Force -Path $fixtureRoot | Out-Null
}

if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    if (-not [string]::IsNullOrWhiteSpace($env:GDGS_GODOT)) {
        $GodotExecutable = $env:GDGS_GODOT
    } else {
        $workspaceRoot = Split-Path $repoRoot -Parent
        $GodotExecutable = @(
            (Join-Path $workspaceRoot "godot_work\bin\godot.windows.editor.x86_64.mono.console.exe"),
            (Join-Path $workspaceRoot "godot_work\bin\godot.windows.editor.x86_64.console.exe")
        ) | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
    }
}
if ([string]::IsNullOrWhiteSpace($GodotExecutable) -or -not (Test-Path -LiteralPath $GodotExecutable -PathType Leaf)) {
    throw "Godot executable not found: $GodotExecutable"
}
if ([string]::IsNullOrWhiteSpace($SourcePath) -and -not [string]::IsNullOrWhiteSpace($env:GDGS_GPU_SOURCE)) {
    $SourcePath = $env:GDGS_GPU_SOURCE
}
if ([string]::IsNullOrWhiteSpace($SourcePath)) {
    throw "Migration fixture source is required. Pass -SourcePath or set GDGS_GPU_SOURCE."
}
if (-not (Test-Path -LiteralPath $SourcePath -PathType Leaf)) {
    throw "Migration fixture source not found: $SourcePath"
}

$vulkanInfo = Get-Command vulkaninfo.exe -ErrorAction SilentlyContinue
if ($null -eq $vulkanInfo) {
    throw "vulkaninfo.exe is required to prove that VK_LAYER_KHRONOS_validation is installed."
}
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
$vulkanSummaryLines = @(& $vulkanInfo.Source --summary 2>&1 | ForEach-Object { "$_" })
$vulkanInfoExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
if ($vulkanInfoExit -ne 0) {
    throw "vulkaninfo.exe --summary failed with exit code $vulkanInfoExit."
}
$validationLayer = "VK_LAYER_KHRONOS_validation"
if (($vulkanSummaryLines -join [Environment]::NewLine) -notmatch [regex]::Escape($validationLayer)) {
    throw "$validationLayer is not available."
}

$importStdout = Join-Path $artifactRoot "migration-import.stdout.log"
$importStderr = Join-Path $artifactRoot "migration-import.stderr.log"
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $GodotExecutable `
    --path $runProjectRoot `
    --editor `
    --import `
    --rendering-driver vulkan `
    --rendering-method forward_plus `
    --quit-after 3 `
    1> $importStdout 2> $importStderr
$importExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
if ($importExit -ne 0) {
    throw "Forward+ shader import failed with exit code $importExit. See $importStdout and $importStderr"
}

$stagedSource = Join-Path $fixtureRoot "real_source.ply"
if (Test-Path -LiteralPath $stagedSource) {
    Remove-Item -LiteralPath $stagedSource -Force
}
try {
    New-Item -ItemType HardLink -Path $stagedSource -Target (Resolve-Path $SourcePath).Path | Out-Null
} catch {
    Copy-Item -LiteralPath $SourcePath -Destination $stagedSource -Force
}

$jsonPath = Join-Path $artifactRoot "single_page_migration.json"
$stdoutPath = Join-Path $artifactRoot "single_page_migration.stdout.log"
$stderrPath = Join-Path $artifactRoot "single_page_migration.stderr.log"
Remove-Item -LiteralPath $jsonPath, $stdoutPath, $stderrPath -Force -ErrorAction SilentlyContinue

$arguments = @(
    "--path", $runProjectRoot,
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "--gpu-validation",
    "--resolution", "640x360",
    "--script", "res://tests/gpu/single_page_migration_probe.gd",
    "--",
    "--size=1920x1080",
    "--source=res://tests/.artifacts/gpu-fixtures/real_source.ply",
    "--output=$jsonPath"
)

Write-Host "[gdgs-migration] Running single-page migration comparison (1920x1080)"
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $GodotExecutable @arguments 1> $stdoutPath 2> $stderrPath
$processExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction

$combinedLog = @(
    (Get-Content -LiteralPath $stdoutPath -Raw -ErrorAction SilentlyContinue),
    (Get-Content -LiteralPath $stderrPath -Raw -ErrorAction SilentlyContinue)
) -join "`n"
$validationMatches = @($combinedLog -split "`r?`n" | Where-Object {
    $_ -match "VUID-" -or
    $_ -match "(?i)validation.*(error|out.of.bounds|uninitialized|use.after.free)" -or
    $_ -match "(?i)(out.of.bounds|uninitialized.access|use.after.free).*validation"
})
$scriptErrors = @($combinedLog -split "`r?`n" | Where-Object {
    $_ -match "^SCRIPT ERROR:" -or $_ -match "^ERROR:"
})
$report = $null
if (Test-Path -LiteralPath $jsonPath -PathType Leaf) {
    $report = Get-Content -LiteralPath $jsonPath -Raw | ConvertFrom-Json
}
$passed = $processExit -eq 0 -and $null -ne $report -and $report.ok -and $validationMatches.Count -eq 0 -and $scriptErrors.Count -eq 0

$summary = [ordered]@{
    schema = "gdgs-single-page-migration-matrix-v1"
    captured_at = (Get-Date).ToUniversalTime().ToString("o")
    godot_executable = (Resolve-Path $GodotExecutable).Path
    validation_layer = $validationLayer
    source = [ordered]@{
        path = (Resolve-Path $SourcePath).Path
        bytes = (Get-Item -LiteralPath $SourcePath).Length
        sha256 = (Get-FileHash -LiteralPath $SourcePath -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    scenario = [ordered]@{
        ok = $passed
        process_exit = $processExit
        validation_error_count = $validationMatches.Count
        script_error_count = $scriptErrors.Count
        result_path = $jsonPath
        stdout_path = $stdoutPath
        stderr_path = $stderrPath
    }
    ok = $passed
}
$summaryPath = Join-Path $artifactRoot "single-page-migration-summary.json"
$summary | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $summaryPath -Encoding UTF8
Write-Host "[gdgs-migration] Summary: $summaryPath"
if (-not $passed) {
    $validationMatches | Select-Object -First 20 | ForEach-Object { Write-Warning $_ }
    $scriptErrors | Select-Object -First 20 | ForEach-Object { Write-Warning $_ }
    exit 1
}
exit 0
