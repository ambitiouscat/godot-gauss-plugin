[CmdletBinding()]
param(
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$OutputDirectory = ""
)

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$workspaceRoot = Split-Path -Parent $repositoryRoot
if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $GodotExecutable = Join-Path $workspaceRoot "godot_work\bin\godot.windows.editor.x86_64.mono.console.exe"
}
if ([string]::IsNullOrWhiteSpace($BuildDirectory)) {
    $BuildDirectory = Join-Path $workspaceRoot "g\build\w-native-complete"
}
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $repositoryRoot "tests\.artifacts\spatial-core-feature-lifecycle"
}

$sourceLibrary = Join-Path $BuildDirectory "gdspatial_feature_lifecycle_conformance_smoke.dll"
$fixtureRoot = Join-Path $repositoryRoot "tests\fixtures\spatial\core_tileset_profile_v1"
foreach ($requiredFile in @(
    $GodotExecutable,
    $sourceLibrary,
    (Join-Path $fixtureRoot "positive-explicit-add.json"),
    (Join-Path $fixtureRoot "positive-explicit-replace.json")
)) {
    if (-not (Test-Path -LiteralPath $requiredFile -PathType Leaf)) {
        throw "Required feature-lifecycle input not found: $requiredFile"
    }
}

$utf8 = [Text.UTF8Encoding]::new($false)
function Write-Utf8File {
    param([string]$Path, [string]$Content)
    [IO.File]::WriteAllText($Path, $Content, $utf8)
}

function New-TriangleGlb {
    $json = '{"asset":{"version":"2.0"},"buffers":[{"byteLength":36}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}],"meshes":[{"primitives":[{"attributes":{"POSITION":0},"mode":4}]}],"nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0}'
    while (($utf8.GetByteCount($json) % 4) -ne 0) {
        $json += ' '
    }
    $jsonBytes = $utf8.GetBytes($json)
    $positions = [single[]]@(0, 0, 0, 1, 0, 0, 0, 1, 0)
    $stream = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($stream, [Text.Encoding]::UTF8, $true)
    try {
        $totalLength = [uint32](12 + 8 + $jsonBytes.Length + 8 + 36)
        $writer.Write([uint32]0x46546c67)
        $writer.Write([uint32]2)
        $writer.Write($totalLength)
        $writer.Write([uint32]$jsonBytes.Length)
        $writer.Write([uint32]0x4e4f534a)
        $writer.Write($jsonBytes)
        $writer.Write([uint32]36)
        $writer.Write([uint32]0x004e4942)
        foreach ($value in $positions) {
            $writer.Write([single]$value)
        }
        $writer.Flush()
        return $stream.ToArray()
    }
    finally {
        $writer.Dispose()
        $stream.Dispose()
    }
}

function New-B3dm {
    param([byte[]]$Glb)
    $featureJson = '{"BATCH_LENGTH":0}'
    while (((28 + $utf8.GetByteCount($featureJson)) % 8) -ne 0) {
        $featureJson += ' '
    }
    $featureBytes = $utf8.GetBytes($featureJson)
    $stream = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($stream, [Text.Encoding]::UTF8, $true)
    try {
        $writer.Write($utf8.GetBytes('b3dm'))
        $writer.Write([uint32]1)
        $writer.Write([uint32](28 + $featureBytes.Length + $Glb.Length))
        $writer.Write([uint32]$featureBytes.Length)
        $writer.Write([uint32]0)
        $writer.Write([uint32]0)
        $writer.Write([uint32]0)
        $writer.Write($featureBytes)
        $writer.Write($Glb)
        $writer.Flush()
        return $stream.ToArray()
    }
    finally {
        $writer.Dispose()
        $stream.Dispose()
    }
}

$runDirectory = Join-Path $OutputDirectory "run-$PID"
$projectDirectory = Join-Path $runDirectory "project"
$binDirectory = Join-Path $projectDirectory "bin"
$fixtureDirectory = Join-Path $projectDirectory "feature_lifecycle_conformance"
New-Item -ItemType Directory -Path $binDirectory, $fixtureDirectory -Force | Out-Null

Copy-Item -LiteralPath (Join-Path $fixtureRoot "positive-explicit-add.json") -Destination $fixtureDirectory -Force
Copy-Item -LiteralPath (Join-Path $fixtureRoot "positive-explicit-replace.json") -Destination $fixtureDirectory -Force
Write-Utf8File -Path (Join-Path $fixtureDirectory "cancel.json") -Content @'
{"asset":{"version":"1.1"},"geometricError":0,"root":{"boundingVolume":{"sphere":[0,0,0,10]},"geometricError":0,"refine":"REPLACE","content":{"uri":"cancel.glb"}}}
'@

$glb = New-TriangleGlb
$b3dm = New-B3dm -Glb $glb
foreach ($relative in @("detail.glb", "parent.glb", "left.glb", "right.glb", "cancel.glb")) {
    [IO.File]::WriteAllBytes((Join-Path $fixtureDirectory $relative), $glb)
}
[IO.File]::WriteAllBytes((Join-Path $fixtureDirectory "parent.b3dm"), $b3dm)

$libraryName = "gdspatial_feature_lifecycle_conformance_smoke.windows.editor.x86_64.dll"
Copy-Item -LiteralPath $sourceLibrary -Destination (Join-Path $binDirectory $libraryName) -Force
Write-Utf8File -Path (Join-Path $projectDirectory "project.godot") -Content @"
[application]
config/name="GDSpatial Core feature lifecycle conformance"
run/main_scene="res://main.tscn"

[display]
window/size/viewport_width=320
window/size/viewport_height=180
window/size/window_width_override=320
window/size/window_height_override=180

[rendering]
renderer/rendering_method="forward_plus"
renderer/rendering_method.mobile="forward_plus"
"@
Write-Utf8File -Path (Join-Path $projectDirectory "feature_lifecycle.gdextension") -Content @"
[configuration]
entry_symbol = "gdspatial_feature_lifecycle_conformance_library_init"
compatibility_minimum = "4.7"
reloadable = false

[libraries]
windows.debug.x86_64 = "res://bin/$libraryName"
windows.release.x86_64 = "res://bin/$libraryName"
"@
Write-Utf8File -Path (Join-Path $projectDirectory "main.tscn") -Content @"
[gd_scene format=3]

[node name="FeatureLifecycleConformance" type="GodotFeatureLifecycleConformanceSmoke"]
"@

$godotCacheDirectory = Join-Path $projectDirectory ".godot"
New-Item -ItemType Directory -Path $godotCacheDirectory -Force | Out-Null
Write-Utf8File -Path (Join-Path $godotCacheDirectory ".gdignore") -Content ""
Write-Utf8File -Path (Join-Path $godotCacheDirectory "extension_list.cfg") -Content "res://feature_lifecycle.gdextension`n"

$stdoutPath = Join-Path $runDirectory "godot.stdout.log"
$stderrPath = Join-Path $runDirectory "godot.stderr.log"
$process = Start-Process `
    -FilePath $GodotExecutable `
    -ArgumentList @(
        "--path", $projectDirectory,
        "--audio-driver", "Dummy",
        "--rendering-driver", "vulkan",
        "--rendering-method", "forward_plus",
        "--gpu-validation",
        "--quit-after", "20000"
    ) `
    -NoNewWindow `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $stdoutPath `
    -RedirectStandardError $stderrPath

$stdout = Get-Content -LiteralPath $stdoutPath -Raw -Encoding UTF8
$stderr = Get-Content -LiteralPath $stderrPath -Raw -Encoding UTF8
$combined = $stdout + "`n" + $stderr
$traceMatch = [regex]::Match(
    $stdout,
    '(?m)^\[gdspatial-feature-lifecycle\] PASS (\{.*\})\s*$'
)
$trace = if ($traceMatch.Success) {
    $traceMatch.Groups[1].Value | ConvertFrom-Json
} else {
    $null
}
$fatalDiagnostics = [regex]::Matches(
    $combined,
    "(?m)(SCRIPT ERROR|ERROR:|VUID-)"
).Count
$traceValid = $null -ne $trace -and
    $trace.schema -eq "gdspatial-feature-lifecycle-conformance-v1" -and
    [int]$trace.real_spatial_tileset_instances -eq 3 -and
    [int]$trace.add_selected_content -eq 2 -and
    [int]$trace.replace_parent_then_children -eq 3 -and
    [int]$trace.accepted_completions -eq 5 -and
    [int]$trace.logical_cancellations -eq 1 -and
    [int]$trace.suppressed_callbacks -eq 1 -and
    [int]$trace.composite_load_calls -ge 6 -and
    [int]$trace.composite_main_calls -eq [int]$trace.composite_load_calls -and
    [int]$trace.composite_free_calls -eq [int]$trace.composite_load_calls -and
    [int]$trace.final_active_work -eq 0 -and
    [int]$trace.final_active_workers -eq 0 -and
    [int]$trace.final_pending_completion_callbacks -eq 0 -and
    [int]$trace.final_budget_tickets -eq 0 -and
    [int]$trace.final_live_resources -eq 0 -and
    [int]$trace.final_pending_render_retirements -eq 0 -and
    [int]$trace.final_cesium_tilesets -eq 0 -and
    [int]$trace.final_composite_owners -eq 0 -and
    $trace.public_classdb_api -eq $false -and
    $trace.production_feature_registration -eq $false
$passed = $process.ExitCode -eq 0 -and $traceValid -and $fatalDiagnostics -eq 0

$fixtureHashes = [ordered]@{}
Get-ChildItem -LiteralPath $fixtureDirectory -File | Sort-Object Name | ForEach-Object {
    $fixtureHashes[$_.Name] = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
}
$summary = [ordered]@{
    schema_version = "gdspatial-feature-lifecycle-conformance-evidence-v1"
    captured_at = (Get-Date).ToString("o")
    result = if ($passed) { "PASS" } else { "FAIL" }
    exit_code = $process.ExitCode
    fatal_diagnostics = $fatalDiagnostics
    trace = $trace
    runtime = [ordered]@{
        worker = "Cesium worker through GodotWorkerTaskProcessor"
        main = "SpatialCompositePrepareRendererResources::prepareInMainThread"
        render = "RenderingServer::call_on_render_thread"
        completion = "RenderingDevice::buffer_get_data_async"
        free = "SpatialCompositePrepareRendererResources::free"
    }
    acceptance_effect = [ordered]@{
        tasks_closed = @("2.2", "2.4", "2.5")
        production_gaussian_mesh_binding_deferred = $true
        public_classdb_api = $false
        downstream_feature_adapters_authorized = $false
        core_exit_criteria_passed = $false
    }
    fixture_sha256 = $fixtureHashes
    dll_sha256 = (Get-FileHash -LiteralPath $sourceLibrary -Algorithm SHA256).Hash.ToLowerInvariant()
    godot_executable_sha256 = (Get-FileHash -LiteralPath $GodotExecutable -Algorithm SHA256).Hash.ToLowerInvariant()
    stdout_sha256 = (Get-FileHash -LiteralPath $stdoutPath -Algorithm SHA256).Hash.ToLowerInvariant()
    stderr_sha256 = (Get-FileHash -LiteralPath $stderrPath -Algorithm SHA256).Hash.ToLowerInvariant()
}
$summaryPath = Join-Path $OutputDirectory "summary.json"
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
Write-Utf8File -Path $summaryPath -Content (($summary | ConvertTo-Json -Depth 10) + "`n")

if (-not $passed) {
    Get-Content -LiteralPath $stdoutPath -Tail 200 -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $stderrPath -Tail 200 -ErrorAction SilentlyContinue
    throw "Spatial Core feature-lifecycle conformance smoke failed. See $runDirectory"
}

Write-Host "[gdspatial-feature-lifecycle] PASS (real composite queue/budget/readiness/free path)"
Write-Host "[gdspatial-feature-lifecycle] Summary: $summaryPath"
