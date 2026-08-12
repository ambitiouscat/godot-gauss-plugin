[CmdletBinding()]
param(
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$AssetDirectory = "",
    [string]$OutputDirectory = ""
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (
    Resolve-Path (Join-Path $PSScriptRoot "..\..\..")
).Path
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path `
        $repositoryRoot `
        "tests\.artifacts\legacy-ldg\reload-profile"
}
New-Item -ItemType Directory -Path $OutputDirectory -Force |
    Out-Null
$OutputDirectory = (Resolve-Path $OutputDirectory).Path

$runtimeScript = Join-Path `
    $PSScriptRoot `
    "run_windows_runtime_smoke.ps1"
$common = @{
    ScenePath = "res://reload_profile.tscn"
    GaussianStreamingProfileMode = "manual_v3"
    OutputDirectory = $OutputDirectory
}
if (-not [string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $common.GodotExecutable = $GodotExecutable
}
if (-not [string]::IsNullOrWhiteSpace($BuildDirectory)) {
    $common.BuildDirectory = $BuildDirectory
}
if (-not [string]::IsNullOrWhiteSpace($AssetDirectory)) {
    $common.AssetDirectory = $AssetDirectory
}

& $runtimeScript @common

$reportPath = Join-Path $OutputDirectory "runtime-report.json"
if (-not (Test-Path -LiteralPath $reportPath -PathType Leaf)) {
    throw "Reload-profile runtime report was not produced."
}
$report = Get-Content -LiteralPath $reportPath -Raw -Encoding UTF8 |
    ConvertFrom-Json
if ($report.passed -ne $true) {
    throw "Reload-profile lifecycle regression failed. See $reportPath"
}
Write-Host (
    "[gdspatial-legacy-ldg-reload-profile] PASS; report: {0}" -f
        $reportPath
)
