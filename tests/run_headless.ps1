param(
    [string]$GodotExecutable = $env:GDGS_GODOT
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path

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
$env:GDGS_DIAGNOSTICS = '1'
$env:GDGS_TEST_REPORT = Join-Path $artifactRoot 'headless-tests.json'
if (Test-Path -LiteralPath $env:GDGS_TEST_REPORT -PathType Leaf) {
    Remove-Item -LiteralPath $env:GDGS_TEST_REPORT -Force
}

$stdoutPath = Join-Path $artifactRoot 'headless-stdout.log'
$stderrPath = Join-Path $artifactRoot 'headless-stderr.log'
foreach ($logPath in @($stdoutPath, $stderrPath)) {
    if (Test-Path -LiteralPath $logPath -PathType Leaf) {
        Remove-Item -LiteralPath $logPath -Force
    }
}
$process = Start-Process -FilePath $GodotExecutable -ArgumentList @(
    '--headless',
    '--path', $repoRoot,
    '--script', 'res://tests/headless/run_tests.gd'
) -NoNewWindow -Wait -PassThru -RedirectStandardOutput $stdoutPath -RedirectStandardError $stderrPath
$exitCode = $process.ExitCode
$stdout = @(Get-Content -LiteralPath $stdoutPath -ErrorAction SilentlyContinue)
$stderr = @(Get-Content -LiteralPath $stderrPath -ErrorAction SilentlyContinue)
$stdout | ForEach-Object { Write-Output $_ }
$stderr | ForEach-Object { Write-Output $_ }
$processOutput = @($stdout) + @($stderr)
if ($exitCode -ne 0) {
    exit $exitCode
}
if (($processOutput -join "`n") -match '(?m)(SCRIPT ERROR:|^ERROR:)') {
    throw 'Godot emitted a script/runtime error despite returning exit code 0.'
}
if (-not (Test-Path -LiteralPath $env:GDGS_TEST_REPORT -PathType Leaf)) {
    throw 'Godot exited without writing a fresh headless test report.'
}
exit 0
