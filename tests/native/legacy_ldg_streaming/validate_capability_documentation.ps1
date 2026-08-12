param(
    [string]$RepositoryRoot = ""
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

if ([string]::IsNullOrWhiteSpace($RepositoryRoot)) {
    $RepositoryRoot = (
        Resolve-Path (Join-Path $PSScriptRoot "..\..\..")
    ).Path
} else {
    $RepositoryRoot = (Resolve-Path $RepositoryRoot).Path
}

$checks = 0

function Require-True {
    param(
        [bool]$Condition,
        [string]$Message
    )

    $script:checks += 1
    if (-not $Condition) {
        throw "Legacy LDG capability documentation invariant failed: $Message"
    }
}

function Read-Document {
    param([string]$RelativePath)

    $path = Join-Path $RepositoryRoot $RelativePath
    Require-True (Test-Path -LiteralPath $path -PathType Leaf) "missing $RelativePath"
    return [IO.File]::ReadAllText($path, [Text.Encoding]::UTF8)
}

$readme = Read-Document "README.md"
$readmeCn = Read-Document "README_CN.md"
$architecture = Read-Document "docs\architecture.md"
$capability = Read-Document "docs\legacy-ldg-compatibility.md"

$profileName = "Legacy LDG compatibility profile"
foreach ($entry in @(
    @{ name = "README.md"; text = $readme },
    @{ name = "README_CN.md"; text = $readmeCn },
    @{ name = "docs/architecture.md"; text = $architecture },
    @{ name = "docs/legacy-ldg-compatibility.md"; text = $capability }
)) {
    Require-True ($entry.text.Contains($profileName)) "$($entry.name) does not use the frozen profile name"
}

foreach ($token in @(
    "legacy-ldg-manifest-v1",
    "strict",
    "Compatibility mode",
    "GDGS_LDG_PROFILE_REQUIRED",
    "WGS84",
    "GCJ02",
    "GDGS_LDG_GCJ02_PROVIDER_REQUIRED",
    "GDGS_LDG_GCJ02_PROVIDER_NOT_APPROVED",
    "request_load()",
    "pause_streaming()",
    "resume_streaming()",
    "unload()",
    "first_content_ready",
    "BUDGET_EXCEEDED",
    "legacy-ldg-streaming-disabled-v1",
    "zero PLY body reads"
)) {
    Require-True ($capability.Contains($token)) "capability document is missing '$token'"
}
Require-True ([regex]::IsMatch($capability, "all\s+39 PLY files")) "capability document does not prohibit all-39 fallback"
Require-True ([regex]::IsMatch($capability, "not a standard 3D Tiles conformance\s+claim")) "capability document omits the conformance disclaimer"

Require-True ($readme.Contains("native Gaussian Edition")) "English README omits the native Edition boundary"
Require-True ($readme.Contains('GDScript-only `addons/gdgs` package')) "English README omits the addons-only boundary"
Require-True ($readmeCn.Contains("Gaussian Edition")) "Chinese README omits the native Edition boundary"
Require-True ($architecture.Contains("Cesium alone owns")) "architecture omits the single Cesium authority"
Require-True ($architecture.Contains("No second scheduler")) "architecture omits the no-second-pipeline boundary"

$profileDocuments = $readme + $readmeCn + $architecture + $capability
foreach ($token in @(
    "GDSpatialGaussianStreamingProfile",
    "DEVICE_BALANCED",
    "DEVICE_MEMORY_UNAVAILABLE",
    "MANUAL",
    "maximum_screen_space_error",
    "RenderingDevice",
    "not LOD selectors",
    "unloaded-only",
    "reference-high"
)) {
    Require-True ($profileDocuments.Contains($token)) "profile documentation is missing '$token'"
}
Require-True ([regex]::IsMatch($capability, "Selected counts and pages are outputs")) "capability document does not define selected counts as outputs"
Require-True ([regex]::IsMatch($capability, "not fixed page-count rules")) "capability document still permits fixed page-count quality rules"
Require-True ($capability.Contains("no direct Vulkan calls")) "capability document omits the no-direct-Vulkan boundary"
Require-True ($capability.Contains("never silently grows a budget")) "capability document omits manual no-growth behavior"
Require-True ($capability.Contains("5/8/22")) "capability document does not classify locked selected-count evidence"
Require-True ($capability.Contains("512 MiB or 1 GiB")) "capability document does not classify locked budget evidence"

$publicDocuments = $readme + $readmeCn + $architecture
foreach ($stale in @(
    "A later TileSet manager will",
    "are intentionally outside this single-asset loader"
)) {
    Require-True (-not ($publicDocuments.Contains($stale))) "stale future-TileSet wording remains: $stale"
}

$allDocuments = $publicDocuments + $capability
foreach ($forbidden in @(
    "Legacy LDG 3D Tiles",
    "standard Legacy LDG",
    "3D Tiles Legacy LDG"
)) {
    Require-True (-not ($allDocuments.Contains($forbidden))) "forbidden profile alias remains: $forbidden"
}

Write-Host "[legacy-ldg-capability-docs] PASS ($checks checks)"
