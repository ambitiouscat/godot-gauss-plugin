param(
    [Parameter(Mandatory)][string]$SourcePath,
    [string]$GodotExecutable = $env:GDGS_GODOT,
    [string]$OutputPath
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$SourcePath = (Resolve-Path -LiteralPath $SourcePath).Path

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

if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    $OutputPath = Join-Path $repoRoot 'tests\.artifacts\single-file-baseline.json'
} elseif (-not [IO.Path]::IsPathRooted($OutputPath)) {
    $OutputPath = Join-Path $repoRoot $OutputPath
}
New-Item -ItemType Directory -Path (Split-Path $OutputPath -Parent) -Force | Out-Null

$env:GDGS_DIAGNOSTICS = '1'
& $GodotExecutable --headless --path $repoRoot --quit-after 600 --script 'res://tests/headless/current_pipeline_baseline.gd' -- "--source=$SourcePath" "--output=$OutputPath"
exit $LASTEXITCODE
