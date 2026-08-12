[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$GodotExecutable,
    [Parameter(Mandatory = $true)]
    [string]$BuildDirectory,
    [Parameter(Mandatory = $true)]
    [string]$AssetDirectory,
    [string]$ExpectedTilesetSha256 = "",
    [string]$OutputDirectory = ""
)

$ErrorActionPreference = "Stop"
$runtimeSmoke = Join-Path $PSScriptRoot "run_windows_runtime_smoke.ps1"
$arguments = @{
    GodotExecutable = $GodotExecutable
    BuildDirectory = $BuildDirectory
    AssetDirectory = $AssetDirectory
    ExpectedTilesetSha256 = $ExpectedTilesetSha256
    ScenePath = "res://occlusion_profile.tscn"
    GaussianStreamingProfileMode = "legacy"
}
if (-not [string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $arguments["OutputDirectory"] = $OutputDirectory
}

& $runtimeSmoke @arguments
