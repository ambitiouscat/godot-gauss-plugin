[CmdletBinding()]
param(
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$AssetDirectory = "",
    [string]$OutputDirectory = ""
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$workspaceRoot = Split-Path -Parent $repositoryRoot
if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $GodotExecutable = Join-Path `
        $workspaceRoot `
        "godot_work\bin\godot.windows.editor.x86_64.mono.console.exe"
}
if ([string]::IsNullOrWhiteSpace($BuildDirectory)) {
    $BuildDirectory = Join-Path `
        $repositoryRoot `
        "tests\.artifacts\legacy-ldg\windows-gaussian-build"
}
if ([string]::IsNullOrWhiteSpace($AssetDirectory)) {
    $AssetDirectory = [Environment]::GetEnvironmentVariable("GDGS_LDG_ASSET_DIRECTORY")
}
if ([string]::IsNullOrWhiteSpace($AssetDirectory)) {
    throw "Pass -AssetDirectory or set GDGS_LDG_ASSET_DIRECTORY."
}
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path `
        $repositoryRoot `
        "tests\.artifacts\legacy-ldg\pck-closure-v1"
}
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$OutputDirectory = (Resolve-Path -LiteralPath $OutputDirectory).Path

$assetManifestPath = Join-Path `
    $PSScriptRoot `
    "fixtures\legacy-ldg-v1-assets.json"
$assetManifest = Get-Content `
    -LiteralPath $assetManifestPath `
    -Raw `
    -Encoding UTF8 | ConvertFrom-Json
$expectedContents = @($assetManifest.contents)
if ($expectedContents.Count -ne 39) {
    throw "Frozen Legacy LDG asset manifest must contain 39 PLY entries."
}

foreach ($required in @(
    $GodotExecutable,
    (Join-Path $BuildDirectory "gdspatial_gaussian.dll"),
    (Join-Path $AssetDirectory $assetManifest.tileset.uri)
)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "Legacy LDG PCK input is missing: $required"
    }
}

$sourceRecords = @()
$sourceInputs = @(
    [ordered]@{
        uri = [string]$assetManifest.tileset.uri
        bytes = [int64]$assetManifest.tileset.bytes
        sha256 = [string]$assetManifest.tileset.sha256
        kind = "manifest"
    }
)
foreach ($content in $expectedContents) {
    $sourceInputs += [ordered]@{
        uri = [string]$content.uri
        bytes = [int64]$content.bytes
        sha256 = [string]$content.sha256
        kind = "ply"
    }
}
foreach ($expected in $sourceInputs) {
    $sourcePath = Join-Path $AssetDirectory $expected.uri
    if (-not (Test-Path -LiteralPath $sourcePath -PathType Leaf)) {
        throw "Frozen Legacy LDG closure input is missing: $sourcePath"
    }
    $actualBytes = (Get-Item -LiteralPath $sourcePath).Length
    $actualHash = (
        Get-FileHash -LiteralPath $sourcePath -Algorithm SHA256
    ).Hash.ToLowerInvariant()
    if ($actualBytes -ne $expected.bytes -or
        $actualHash -ne $expected.sha256) {
        throw "Frozen Legacy LDG closure input drifted: $($expected.uri)"
    }
    $sourceRecords += [ordered]@{
        uri = $expected.uri
        kind = $expected.kind
        bytes = $actualBytes
        sha256 = $actualHash
    }
}

$runRoot = Join-Path $OutputDirectory "run-$PID"
$exportProject = Join-Path $runRoot "export-project"
$assetRoot = Join-Path $exportProject "legacy_ldg_v1"
$runtimeDirectory = Join-Path $runRoot "runtime"
New-Item `
    -ItemType Directory `
    -Path $runRoot, $exportProject, $assetRoot `
    -Force | Out-Null

function Write-Utf8File {
    param(
        [string]$Path,
        [string]$Content
    )
    [IO.File]::WriteAllText(
        $Path,
        $Content,
        [Text.UTF8Encoding]::new($false))
}

Write-Utf8File -Path (Join-Path $exportProject "project.godot") -Content @"
[application]
config/name="GDSpatial Legacy LDG PCK closure"
run/main_scene="res://main.tscn"

[rendering]
renderer/rendering_method="gl_compatibility"
renderer/rendering_method.mobile="gl_compatibility"
"@
Write-Utf8File -Path (Join-Path $exportProject "main.tscn") -Content @"
[gd_scene format=3]

[node name="LegacyLdgPckExportMarker" type="Node"]
"@
Write-Utf8File `
    -Path (Join-Path $exportProject "export_presets.cfg") `
    -Content @"
[preset.0]

name="LegacyLdgPck"
platform="Windows Desktop"
runnable=false
dedicated_server=false
advanced_options=false
custom_features=""
export_filter="all_resources"
include_filter="legacy_ldg_v1/*.json,legacy_ldg_v1/*.ply"
exclude_filter=""
export_path="build/unused.exe"
patches=PackedStringArray()
encryption_include_filters=""
encryption_exclude_filters=""
seed=0
encrypt_pck=false
encrypt_directory=false
script_export_mode=2

[preset.0.options]

custom_template/debug=""
custom_template/release=""
debug/export_console_wrapper=1
binary_format/embed_pck=false
texture_format/s3tc_bptc=true
texture_format/etc2_astc=false
texture_format/no_bptc_fallbacks=true
"@

foreach ($record in $sourceRecords) {
    New-Item `
        -ItemType HardLink `
        -Path (Join-Path $assetRoot $record.uri) `
        -Target (Join-Path $AssetDirectory $record.uri) | Out-Null
}

$packPath = Join-Path $runRoot "legacy-ldg-v1.pck"
$exportStdoutPath = Join-Path $runRoot "export.stdout.log"
$exportStderrPath = Join-Path $runRoot "export.stderr.log"
$exportProcess = Start-Process `
    -FilePath $GodotExecutable `
    -ArgumentList @(
        "--headless",
        "--path", $exportProject,
        "--export-pack", "LegacyLdgPck", $packPath
    ) `
    -NoNewWindow `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $exportStdoutPath `
    -RedirectStandardError $exportStderrPath
if ($exportProcess.ExitCode -ne 0 -or
    -not (Test-Path -LiteralPath $packPath -PathType Leaf)) {
    Get-Content `
        -LiteralPath $exportStdoutPath `
        -Tail 160 `
        -ErrorAction SilentlyContinue
    Get-Content `
        -LiteralPath $exportStderrPath `
        -Tail 160 `
        -ErrorAction SilentlyContinue
    throw "Legacy LDG PCK export failed. See $runRoot"
}

& (Join-Path $PSScriptRoot "run_windows_runtime_smoke.ps1") `
    -GodotExecutable $GodotExecutable `
    -BuildDirectory $BuildDirectory `
    -AssetDirectory $AssetDirectory `
    -OutputDirectory $runtimeDirectory `
    -MountedAssetPack $packPath `
    -ScenePath "res://pck.tscn"

$runtimeReportPath = Join-Path $runtimeDirectory "runtime-report.json"
if (-not (Test-Path -LiteralPath $runtimeReportPath -PathType Leaf)) {
    throw "PCK runtime did not emit its report."
}
$runtimeReport = Get-Content `
    -LiteralPath $runtimeReportPath `
    -Raw `
    -Encoding UTF8 | ConvertFrom-Json
$delivery = $runtimeReport.source_delivery
$startup = $runtimeReport.edition_isolation.startup
$contentEvents = @($runtimeReport.streaming.stats.content_events)
$allContentUrisAreRes = @(
    $contentEvents | Where-Object {
        -not ([string]$_.source_uri).StartsWith(
            "res://legacy_ldg_v1/",
            [StringComparison]::Ordinal
        )
    }
).Count -eq 0
$runtimeChecks = [ordered]@{
    runtime_passed = $runtimeReport.passed -eq $true
    pack_mounted = $delivery.pack_mounted -eq $true
    no_host_manifest_before_mount =
        $delivery.manifest_virtual_exists_before_mount -eq $false
    manifest_available_after_mount =
        $delivery.manifest_virtual_exists_after_mount -eq $true
    no_physical_asset_root_before_mount =
        $delivery.physical_asset_root_exists_before_mount -eq $false
    no_physical_asset_root_after_mount =
        $delivery.physical_asset_root_exists_after_mount -eq $false
    closure_matches =
        $delivery.closure_matches -eq $true -and
        [int64]$delivery.closure_file_count -eq 40 -and
        [int64]$delivery.closure_ply_count -eq 39
    res_accessor_forbids_os_fallback =
        $startup.res_accessor_scheme -eq "res" -and
        $startup.res_accessor_read_api -eq
            "godot::FileAccess virtual filesystem" -and
        $startup.res_accessor_os_path_fallback_allowed -eq $false
    root_metadata_read_no_ply =
        @($runtimeReport.root_baseline.stats.content_events).Count -eq 0
    selected_content_count =
        @($runtimeReport.streaming.stats.selected_g).Count -eq 5
    selected_content_all_res = $allContentUrisAreRes
    source_io_once =
        [int64]$runtimeReport.streaming.stats.content_io_started_count -eq 5
    converter_once =
        [int64]$runtimeReport.streaming.stats.converter_invocation_count -eq 5
    ready_once =
        [int64]$runtimeReport.streaming.stats.render_ready_publications -eq 5
}
foreach ($entry in $runtimeChecks.GetEnumerator()) {
    if (-not $entry.Value) {
        throw "Legacy LDG PCK runtime check failed: $($entry.Key)"
    }
}

$packItem = Get-Item -LiteralPath $packPath
$summary = [ordered]@{
    schema = "gdspatial-legacy-ldg-pck-closure-smoke-v1"
    result = "PASS"
    source_profile = [ordered]@{
        fixture_id = $assetManifest.fixture_id
        manifest_uri = $assetManifest.tileset.uri
        manifest_sha256 = $assetManifest.tileset.sha256
        closure_file_count = $sourceRecords.Count
        closure_ply_count = $expectedContents.Count
        closure_source_bytes = (
            $sourceRecords |
                ForEach-Object {
                    [int64]$_['bytes']
                } |
                Measure-Object -Sum
        ).Sum
        files = $sourceRecords
    }
    exported_pack = [ordered]@{
        path = $packPath
        bytes = $packItem.Length
        sha256 = (
            Get-FileHash -LiteralPath $packPath -Algorithm SHA256
        ).Hash.ToLowerInvariant()
        export_exit_code = $exportProcess.ExitCode
        export_stdout_sha256 = (
            Get-FileHash `
                -LiteralPath $exportStdoutPath `
                -Algorithm SHA256
        ).Hash.ToLowerInvariant()
        export_stderr_sha256 = (
            Get-FileHash `
                -LiteralPath $exportStderrPath `
                -Algorithm SHA256
        ).Hash.ToLowerInvariant()
    }
    runtime_checks = $runtimeChecks
    runtime = [ordered]@{
        report_path = $runtimeReportPath
        report_sha256 = (
            Get-FileHash `
                -LiteralPath $runtimeReportPath `
                -Algorithm SHA256
        ).Hash.ToLowerInvariant()
        process_id = [int64]$runtimeReport.runtime_process_id
        run_id = $runtimeReport.runtime_run_id
        source_uri = $runtimeReport.source_uri
        source_delivery = $delivery
        selected = @($runtimeReport.streaming.stats.selected_g)
        requested = @($runtimeReport.streaming.stats.requested_g)
        decoded = @($runtimeReport.streaming.stats.decoded_g)
        ready = @($runtimeReport.streaming.stats.ready_g)
        resident = @($runtimeReport.streaming.stats.resident_g)
        retiring = @($runtimeReport.streaming.stats.retiring_g)
        content_events = $contentEvents
        accessor_contract = [ordered]@{
            scheme = $startup.res_accessor_scheme
            read_api = $startup.res_accessor_read_api
            os_path_fallback_allowed =
                $startup.res_accessor_os_path_fallback_allowed
        }
    }
}
$summaryPath = Join-Path $OutputDirectory "summary.json"
Write-Utf8File `
    -Path $summaryPath `
    -Content (($summary | ConvertTo-Json -Depth 30) + "`n")

Write-Host "[gdspatial-legacy-ldg-pck] PASS"
Write-Host "[gdspatial-legacy-ldg-pck] Summary: $summaryPath"
