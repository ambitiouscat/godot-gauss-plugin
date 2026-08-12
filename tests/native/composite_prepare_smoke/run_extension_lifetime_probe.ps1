param(
    [string]$GodotExecutable = "",
    [string]$ProjectDirectory = ""
)

$ErrorActionPreference = "Stop"
$sourceRoot = $PSScriptRoot
$repoRoot = (Resolve-Path (Join-Path $sourceRoot "..\..\..")).Path
$workspaceRoot = (Resolve-Path (Join-Path $repoRoot "..")).Path
$artifactRoot = Join-Path $repoRoot "tests\.artifacts\composite-prepare-smoke"

if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $GodotExecutable = Join-Path $workspaceRoot "godot_work\bin\godot.windows.editor.x86_64.mono.console.exe"
}
if (-not (Test-Path -LiteralPath $GodotExecutable -PathType Leaf)) {
    throw "Godot executable not found: $GodotExecutable"
}
$GodotExecutable = (Resolve-Path -LiteralPath $GodotExecutable).Path

if ([string]::IsNullOrWhiteSpace($ProjectDirectory)) {
    $ProjectDirectory = Join-Path $artifactRoot "build\glb_control_project"
}
if (-not (Test-Path -LiteralPath (Join-Path $ProjectDirectory "bin\gdgs_composite_bridge_smoke.windows.editor.x86_64.dll") -PathType Leaf)) {
    throw "Built composite bridge project not found. Run run_composite_prepare_smoke.ps1 first: $ProjectDirectory"
}

$supportedResultPath = Join-Path $artifactRoot "supported-lifetime-result.json"
$supportedStdoutPath = Join-Path $artifactRoot "supported-lifetime.stdout.log"
$supportedStderrPath = Join-Path $artifactRoot "supported-lifetime.stderr.log"
$boundaryResultPath = Join-Path $artifactRoot "direct-unload-boundary-result.json"
$boundaryStdoutPath = Join-Path $artifactRoot "direct-unload-boundary.stdout.log"
$boundaryStderrPath = Join-Path $artifactRoot "direct-unload-boundary.stderr.log"
$summaryPath = Join-Path $artifactRoot "extension-lifetime-summary.json"
foreach ($stalePath in @(
    $supportedResultPath,
    $supportedStdoutPath,
    $supportedStderrPath,
    $boundaryResultPath,
    $boundaryStdoutPath,
    $boundaryStderrPath,
    $summaryPath
)) {
    if (Test-Path -LiteralPath $stalePath -PathType Leaf) {
        Remove-Item -LiteralPath $stalePath -Force
    }
}

$previousSupportedEnvironment = $env:GDGS_SUPPORTED_LIFETIME_RESULT
$env:GDGS_SUPPORTED_LIFETIME_RESULT = $supportedResultPath
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
try {
    & $GodotExecutable --headless --path $ProjectDirectory --script res://supported_lifetime_control.gd 1> $supportedStdoutPath 2> $supportedStderrPath
    $supportedExit = $LASTEXITCODE
} finally {
    $ErrorActionPreference = $previousErrorAction
    $env:GDGS_SUPPORTED_LIFETIME_RESULT = $previousSupportedEnvironment
}

if ($supportedExit -ne 0 -or -not (Test-Path -LiteralPath $supportedResultPath -PathType Leaf)) {
    Get-Content -LiteralPath $supportedStdoutPath -Tail 80 -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $supportedStderrPath -Tail 80 -ErrorAction SilentlyContinue
    throw "Supported extension lifetime control did not complete: exit $supportedExit"
}
$supportedResult = Get-Content -LiteralPath $supportedResultPath -Raw -Encoding UTF8 | ConvertFrom-Json
$supportedLog = @(
    (Get-Content -LiteralPath $supportedStdoutPath -Raw -ErrorAction SilentlyContinue),
    (Get-Content -LiteralPath $supportedStderrPath -Raw -ErrorAction SilentlyContinue)
) -join "`n"
$supportedErrors = @($supportedLog -split "`r?`n" | Where-Object {
    $_ -match "^SCRIPT ERROR:" -or $_ -match "^ERROR:" -or $_ -match "VUID-"
})
$supportedOk = [bool]$supportedResult.ok -and $supportedErrors.Count -eq 0

$previousBoundaryEnvironment = $env:GDGS_LIFETIME_RESULT
$env:GDGS_LIFETIME_RESULT = $boundaryResultPath
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
try {
    & $GodotExecutable --headless --editor --path $ProjectDirectory --script res://lifetime_control.gd 1> $boundaryStdoutPath 2> $boundaryStderrPath
    $boundaryExit = $LASTEXITCODE
} finally {
    $ErrorActionPreference = $previousErrorAction
    $env:GDGS_LIFETIME_RESULT = $previousBoundaryEnvironment
}

if ($boundaryExit -ne 0 -or -not (Test-Path -LiteralPath $boundaryResultPath -PathType Leaf)) {
    Get-Content -LiteralPath $boundaryStdoutPath -Tail 80 -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $boundaryStderrPath -Tail 80 -ErrorAction SilentlyContinue
    throw "Direct manager boundary probe did not complete: exit $boundaryExit"
}
$boundaryResult = Get-Content -LiteralPath $boundaryResultPath -Raw -Encoding UTF8 | ConvertFrom-Json
$boundaryObserved = [bool]$boundaryResult.probe_ok -and [bool]$boundaryResult.reload_rejected

$ok = $supportedOk -and $boundaryObserved
$summary = [ordered]@{
    schema = "gdgs-stock-godot-lifetime-gate-v1"
    captured_at = (Get-Date).ToUniversalTime().ToString("o")
    ok = $ok
    contract = "Supported feature disable keeps the process-lifetime native extension loaded; native changes require restart. Direct GDExtensionManager unload is an explicitly unsupported host operation."
    supported_control = [ordered]@{
        process_exit = $supportedExit
        target_error_count = $supportedErrors.Count
        result = $supportedResult
        stdout_sha256 = (Get-FileHash -LiteralPath $supportedStdoutPath -Algorithm SHA256).Hash.ToLowerInvariant()
        stderr_sha256 = (Get-FileHash -LiteralPath $supportedStderrPath -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    unsupported_direct_manager_boundary = [ordered]@{
        process_exit = $boundaryExit
        observed = $boundaryObserved
        result = $boundaryResult
        stdout_sha256 = (Get-FileHash -LiteralPath $boundaryStdoutPath -Algorithm SHA256).Hash.ToLowerInvariant()
        stderr_sha256 = (Get-FileHash -LiteralPath $boundaryStderrPath -Algorithm SHA256).Hash.ToLowerInvariant()
    }
}
$summary | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $summaryPath -Encoding UTF8

Write-Host "[gdgs-lifetime] Summary: $summaryPath"
if (-not $ok) {
    throw "Stock-Godot supported lifetime gate failed."
}
Write-Host "[gdgs-lifetime] PASS: supported disable keeps native registration resident; direct manager unload remains outside the supported contract"
exit 0
