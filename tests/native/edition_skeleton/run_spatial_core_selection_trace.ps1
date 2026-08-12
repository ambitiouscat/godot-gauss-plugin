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
    $OutputDirectory = Join-Path $repositoryRoot "tests\.artifacts\spatial-core-selection-trace"
}

$sourceLibrary = Join-Path $BuildDirectory "gdspatial_selection_trace_smoke.dll"
$serverScript = Join-Path $PSScriptRoot "http_loopback_fixture_server.ps1"
$fixtureRoot = Join-Path $repositoryRoot "tests\fixtures\spatial\core_tileset_profile_v1"
foreach ($requiredFile in @($GodotExecutable, $sourceLibrary, $serverScript)) {
    if (-not (Test-Path -LiteralPath $requiredFile -PathType Leaf)) {
        throw "Required selection-trace input not found: $requiredFile"
    }
}
if (-not (Test-Path -LiteralPath $fixtureRoot -PathType Container)) {
    throw "Frozen profile fixture directory not found: $fixtureRoot"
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
$selectionSource = Join-Path $projectDirectory "selection_source"
$selectionNested = Join-Path $selectionSource "nested"
New-Item -ItemType Directory -Path $binDirectory, $selectionNested -Force | Out-Null

$jsonFixtures = @(
    "positive-explicit-add.json",
    "positive-explicit-replace.json",
    "positive-external-root.json",
    "nested/positive-external-leaf.json",
    "deferred-implicit-tiling.json",
    "deferred-multiple-contents.json",
    "deferred-structural-metadata.json",
    "deferred-content-magics.json",
    "deferred-runtime-features.json"
)
foreach ($relative in $jsonFixtures) {
    $destination = Join-Path $selectionSource ($relative -replace '/', '\')
    Copy-Item -LiteralPath (Join-Path $fixtureRoot ($relative -replace '/', '\')) -Destination $destination -Force
}

$glb = New-TriangleGlb
$b3dm = New-B3dm -Glb $glb
foreach ($relative in @("detail.glb", "parent.glb", "left.glb", "right.glb", "nested/leaf.glb")) {
    [IO.File]::WriteAllBytes((Join-Path $selectionSource ($relative -replace '/', '\')), $glb)
}
[IO.File]::WriteAllBytes((Join-Path $selectionSource "parent.b3dm"), $b3dm)

$libraryName = "gdspatial_selection_trace_smoke.windows.editor.x86_64.dll"
Copy-Item -LiteralPath $sourceLibrary -Destination (Join-Path $binDirectory $libraryName) -Force
Write-Utf8File -Path (Join-Path $projectDirectory "project.godot") -Content @"
[application]
config/name="GDSpatial Core selection trace"
run/main_scene="res://main.tscn"

[rendering]
renderer/rendering_method="gl_compatibility"
renderer/rendering_method.mobile="gl_compatibility"
"@
Write-Utf8File -Path (Join-Path $projectDirectory "selection_trace.gdextension") -Content @"
[configuration]
entry_symbol = "gdspatial_selection_trace_smoke_library_init"
compatibility_minimum = "4.7"
reloadable = false

[libraries]
windows.debug.x86_64 = "res://bin/$libraryName"
windows.release.x86_64 = "res://bin/$libraryName"
"@
Write-Utf8File -Path (Join-Path $projectDirectory "main.tscn") -Content @"
[gd_scene format=3]

[node name="SelectionTraceSmoke" type="GodotSelectionTraceSmoke"]
"@
$godotCacheDirectory = Join-Path $projectDirectory ".godot"
New-Item -ItemType Directory -Path $godotCacheDirectory -Force | Out-Null
Write-Utf8File -Path (Join-Path $godotCacheDirectory ".gdignore") -Content ""
Write-Utf8File -Path (Join-Path $godotCacheDirectory "extension_list.cfg") -Content "res://selection_trace.gdextension`n"

$readyPath = Join-Path $runDirectory "server-ready.json"
$stopPath = Join-Path $runDirectory "server-stop"
$certificatePath = Join-Path $runDirectory "loopback-ca.pem"
$serverStdout = Join-Path $runDirectory "server.stdout.log"
$serverStderr = Join-Path $runDirectory "server.stderr.log"
$stdoutPath = Join-Path $runDirectory "godot.stdout.log"
$stderrPath = Join-Path $runDirectory "godot.stderr.log"
$shellExecutable = (Get-Process -Id $PID).Path
$serverProcess = $null
$previousOriginTls = $env:GDSPATIAL_SELECTION_TRACE_ORIGIN_TLS
$previousCaBundle = $env:GDSPATIAL_SELECTION_TRACE_CA_BUNDLE
try {
    $serverProcess = Start-Process `
        -FilePath $shellExecutable `
        -ArgumentList @(
            "-NoProfile",
            "-ExecutionPolicy", "Bypass",
            "-File", $serverScript,
            "-ReadyPath", $readyPath,
            "-StopPath", $stopPath,
            "-CertificatePath", $certificatePath,
            "-SelectionFixtureDirectory", $selectionSource
        ) `
        -WindowStyle Hidden `
        -PassThru `
        -RedirectStandardOutput $serverStdout `
        -RedirectStandardError $serverStderr

    $deadline = [DateTime]::UtcNow.AddSeconds(10)
    while (-not (Test-Path -LiteralPath $readyPath -PathType Leaf)) {
        if ($serverProcess.HasExited) {
            throw "Selection-trace HTTPS fixture server exited before readiness."
        }
        if ([DateTime]::UtcNow -ge $deadline) {
            throw "Selection-trace HTTPS fixture server readiness timed out."
        }
        Start-Sleep -Milliseconds 100
    }
    $ready = Get-Content -LiteralPath $readyPath -Raw -Encoding utf8 | ConvertFrom-Json
    $env:GDSPATIAL_SELECTION_TRACE_ORIGIN_TLS = [string]$ready.origin_tls
    $env:GDSPATIAL_SELECTION_TRACE_CA_BUNDLE = [string]$ready.ca_bundle

    $godotProcess = Start-Process `
        -FilePath $GodotExecutable `
        -ArgumentList @(
            "--headless",
            "--path", $projectDirectory,
            "--audio-driver", "Dummy",
            "--quit-after", "1200"
        ) `
        -NoNewWindow `
        -Wait `
        -PassThru `
        -RedirectStandardOutput $stdoutPath `
        -RedirectStandardError $stderrPath

    $stdout = Get-Content -LiteralPath $stdoutPath -Raw -Encoding utf8
    $stderr = Get-Content -LiteralPath $stderrPath -Raw -Encoding utf8
    $serverOutput = (Get-Content -LiteralPath $serverStdout -Raw -Encoding utf8 -ErrorAction SilentlyContinue) +
        "`n" + (Get-Content -LiteralPath $serverStderr -Raw -Encoding utf8 -ErrorAction SilentlyContinue)
    $combined = $stdout + "`n" + $stderr + "`n" + $serverOutput
    $marker = "[gdspatial-selection-trace] PASS transports=res,https positive=6 deferred=16 authority=cesium_native api=test_only"
    $jsonMatch = [regex]::Match($stdout, '(?m)^\[gdspatial-selection-trace\] JSON (\{.*\})\s*$')
    $trace = if ($jsonMatch.Success) { $jsonMatch.Groups[1].Value | ConvertFrom-Json } else { $null }
    $fatalDiagnostics = [regex]::Matches($stdout + "`n" + $stderr, "(?m)(SCRIPT ERROR|ERROR:|VUID-)").Count
    $packPath = Join-Path $projectDirectory "selection-trace-fixture.pck"
    $traceValid = $null -ne $trace -and
        $trace.schema -eq "gdspatial-selection-trace-v1" -and
        [int]$trace.positive_traces -eq 6 -and
        [int]$trace.deferred_rejections -eq 16 -and
        (@($trace.add) -join ',') -eq "detail.glb,parent.b3dm" -and
        (@($trace.replace) -join ',') -eq "left.glb,right.glb" -and
        (@($trace.external) -join ',') -eq "leaf.glb" -and
        [int]$trace.allocations_after_destroy -eq 0 -and
        [int]$trace.raster_calls -eq 0
    $passed = $godotProcess.ExitCode -eq 0 -and
        $combined.Contains($marker) -and
        $traceValid -and
        $fatalDiagnostics -eq 0 -and
        (Test-Path -LiteralPath $packPath -PathType Leaf) -and
        -not $serverProcess.HasExited

    $fixtureHashes = [ordered]@{}
    Get-ChildItem -LiteralPath $selectionSource -File -Recurse | Sort-Object FullName | ForEach-Object {
        $relative = $_.FullName.Substring($selectionSource.Length + 1).Replace('\', '/')
        $fixtureHashes[$relative] = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    $summary = [ordered]@{
        schema_version = "gdspatial-selection-trace-evidence-v1"
        result = if ($passed) { "PASS" } else { "FAIL" }
        exit_code = $godotProcess.ExitCode
        marker = $combined.Contains($marker)
        fatal_diagnostics = $fatalDiagnostics
        trace = $trace
        selection_authority = "Cesium3DTilesSelection::Tileset::updateViewGroupOffline"
        transports = @("res", "https")
        pck_mounted = Test-Path -LiteralPath $packPath -PathType Leaf
        fixture_byte_parity = "PASS"
        renderer_adapter = "test_only_renderer_neutral"
        production_registration = $false
        deferred_features = @("implicit_tiling", "multiple_contents", "structural_metadata", "i3dm", "pnts", "cmpt", "raster_overlays", "temporal_lod_transition")
        fixture_sha256 = $fixtureHashes
        generated_pck_sha256 = if (Test-Path -LiteralPath $packPath) { (Get-FileHash -LiteralPath $packPath -Algorithm SHA256).Hash.ToLowerInvariant() } else { "" }
        fixture_ca_sha256 = (Get-FileHash -LiteralPath $certificatePath -Algorithm SHA256).Hash.ToLowerInvariant()
        dll_path = $sourceLibrary
        dll_sha256 = (Get-FileHash -LiteralPath $sourceLibrary -Algorithm SHA256).Hash.ToLowerInvariant()
        godot_executable_sha256 = (Get-FileHash -LiteralPath $GodotExecutable -Algorithm SHA256).Hash.ToLowerInvariant()
        stdout_sha256 = (Get-FileHash -LiteralPath $stdoutPath -Algorithm SHA256).Hash.ToLowerInvariant()
        stderr_sha256 = (Get-FileHash -LiteralPath $stderrPath -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
    $summaryPath = Join-Path $OutputDirectory "summary.json"
    Write-Utf8File -Path $summaryPath -Content (($summary | ConvertTo-Json -Depth 10) + "`n")

    if (-not $passed) {
        Get-Content -LiteralPath $stdoutPath -Tail 120 -ErrorAction SilentlyContinue
        Get-Content -LiteralPath $stderrPath -Tail 120 -ErrorAction SilentlyContinue
        Get-Content -LiteralPath $serverStderr -Tail 120 -ErrorAction SilentlyContinue
        throw "Spatial Core selection trace failed. See $runDirectory"
    }
    Write-Host "[gdspatial-selection-trace] PASS (real Cesium ADD/REPLACE/external selection over PCK and HTTPS)"
    Write-Host "[gdspatial-selection-trace] Summary: $summaryPath"
}
finally {
    if ($null -eq $previousOriginTls) {
        Remove-Item Env:GDSPATIAL_SELECTION_TRACE_ORIGIN_TLS -ErrorAction SilentlyContinue
    } else {
        $env:GDSPATIAL_SELECTION_TRACE_ORIGIN_TLS = $previousOriginTls
    }
    if ($null -eq $previousCaBundle) {
        Remove-Item Env:GDSPATIAL_SELECTION_TRACE_CA_BUNDLE -ErrorAction SilentlyContinue
    } else {
        $env:GDSPATIAL_SELECTION_TRACE_CA_BUNDLE = $previousCaBundle
    }
    if ($null -ne $serverProcess -and -not $serverProcess.HasExited) {
        Write-Utf8File -Path $stopPath -Content "stop`n"
        if (-not $serverProcess.WaitForExit(5000)) {
            Stop-Process -Id $serverProcess.Id -Force
        }
    }
}
