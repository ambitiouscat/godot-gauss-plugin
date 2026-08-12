[CmdletBinding()]
param(
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$OutputDirectory = "",
    [ValidateRange(1, 100)]
    [int]$ChurnIterations = 100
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
    $OutputDirectory = Join-Path $repositoryRoot "tests\.artifacts\mesh-runtime-matrix"
}
$GodotExecutable = (Resolve-Path -LiteralPath $GodotExecutable).Path
$BuildDirectory = (Resolve-Path -LiteralPath $BuildDirectory).Path
if (-not [IO.Path]::IsPathRooted($OutputDirectory)) {
    $OutputDirectory = Join-Path (Get-Location).Path $OutputDirectory
}
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)

$extension = Join-Path $BuildDirectory "gdspatial_complete.dll"
$generator = Join-Path $PSScriptRoot "generate_runtime_fixtures.py"
$renderedGoldenPath = Join-Path $PSScriptRoot "rendered-golden-signatures-v1.json"
$serverScript = Join-Path $repositoryRoot "tests\native\edition_skeleton\http_loopback_fixture_server.ps1"
foreach ($required in @(
    $GodotExecutable,
    $extension,
    $generator,
    $renderedGoldenPath,
    $serverScript
)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "Required Mesh runtime input not found: $required"
    }
}
$renderedGolden = Get-Content -LiteralPath $renderedGoldenPath -Raw -Encoding utf8 |
    ConvertFrom-Json
if (
    $renderedGolden.profile_sha256 -ne
        "7b1a6792404be735136fdeefb4f8e7ea20ebba82262847f0e5a3645859b7f405" -or
    $renderedGolden.approved_fixture_manifest_sha256 -ne
        "9df3c418c2747329f4a30a785edbfdde4c65a96d3845f01ab8da5280191e482b"
) {
    throw "Rendered golden is not bound to the approved Mesh profile."
}

$utf8 = [Text.UTF8Encoding]::new($false)
function Write-Utf8File {
    param([string]$Path, [string]$Content)
    [IO.File]::WriteAllText($Path, $Content, $utf8)
}

$runDirectory = Join-Path $OutputDirectory "run-$PID"
$projectDirectory = Join-Path $runDirectory "project"
$binDirectory = Join-Path $projectDirectory "bin"
$fixtureDirectory = Join-Path $projectDirectory "fixtures"
$generatedFixtures = Join-Path $runDirectory "generated-fixtures"
New-Item -ItemType Directory -Path $binDirectory, $fixtureDirectory, $generatedFixtures -Force | Out-Null
Copy-Item -Path (Join-Path $PSScriptRoot "project\*") -Destination $projectDirectory -Recurse -Force
Copy-Item -LiteralPath $extension -Destination (Join-Path $binDirectory "gdspatial_complete.windows.editor.x86_64.dll") -Force

& python $generator --repository-root $repositoryRoot --output $generatedFixtures
if ($LASTEXITCODE -ne 0) {
    throw "Mesh runtime fixture generation failed."
}
Copy-Item -Path (Join-Path $generatedFixtures "*") -Destination $fixtureDirectory -Recurse -Force

$godotCacheDirectory = Join-Path $projectDirectory ".godot"
New-Item -ItemType Directory -Path $godotCacheDirectory -Force | Out-Null
Write-Utf8File -Path (Join-Path $godotCacheDirectory ".gdignore") -Content ""
Write-Utf8File -Path (Join-Path $godotCacheDirectory "extension_list.cfg") -Content "res://gdspatial.gdextension`n"

$pckPath = Join-Path $runDirectory "nested-mesh-fixtures.pck"
$previousPckOutput = $env:GDSPATIAL_MESH_PCK_OUTPUT
$previousPckSource = $env:GDSPATIAL_MESH_PCK_SOURCE
try {
    $env:GDSPATIAL_MESH_PCK_OUTPUT = $pckPath
    $env:GDSPATIAL_MESH_PCK_SOURCE = $generatedFixtures
    $pckStdout = Join-Path $runDirectory "pck-builder.stdout.log"
    $pckStderr = Join-Path $runDirectory "pck-builder.stderr.log"
    $pckProcess = Start-Process `
        -FilePath $GodotExecutable `
        -ArgumentList @(
            "--headless",
            "--path", $projectDirectory,
            "--audio-driver", "Dummy",
            "--script", "res://pack_builder.gd"
        ) `
        -NoNewWindow `
        -Wait `
        -PassThru `
        -RedirectStandardOutput $pckStdout `
        -RedirectStandardError $pckStderr
}
finally {
    $env:GDSPATIAL_MESH_PCK_OUTPUT = $previousPckOutput
    $env:GDSPATIAL_MESH_PCK_SOURCE = $previousPckSource
}
if (
    $pckProcess.ExitCode -ne 0 -or
    -not (Test-Path -LiteralPath $pckPath -PathType Leaf) -or
    -not (Get-Content -LiteralPath $pckStdout -Raw -Encoding utf8).Contains(
        "[gdspatial-mesh-pck-builder] PASS"
    )
) {
    Get-Content -LiteralPath $pckStdout -Tail 100 -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $pckStderr -Tail 100 -ErrorAction SilentlyContinue
    throw "Nested Mesh PCK creation failed."
}

$readyPath = Join-Path $runDirectory "server-ready.json"
$stopPath = Join-Path $runDirectory "server-stop"
$certificatePath = Join-Path $runDirectory "loopback-ca.pem"
$serverStdout = Join-Path $runDirectory "server.stdout.log"
$serverStderr = Join-Path $runDirectory "server.stderr.log"
$shellExecutable = (Get-Process -Id $PID).Path
$serverProcess = Start-Process `
    -FilePath $shellExecutable `
    -ArgumentList @(
        "-NoProfile",
        "-ExecutionPolicy", "Bypass",
        "-File", $serverScript,
        "-ReadyPath", $readyPath,
        "-StopPath", $stopPath,
        "-CertificatePath", $certificatePath,
        "-SelectionFixtureDirectory", $generatedFixtures
    ) `
    -WindowStyle Hidden `
    -PassThru `
    -RedirectStandardOutput $serverStdout `
    -RedirectStandardError $serverStderr

$deadline = [DateTime]::UtcNow.AddSeconds(15)
while (-not (Test-Path -LiteralPath $readyPath -PathType Leaf)) {
    if ($serverProcess.HasExited) {
        throw "Mesh HTTPS fixture server exited before readiness."
    }
    if ([DateTime]::UtcNow -ge $deadline) {
        throw "Mesh HTTPS fixture server readiness timed out."
    }
    Start-Sleep -Milliseconds 100
}
$server = Get-Content -LiteralPath $readyPath -Raw -Encoding utf8 | ConvertFrom-Json
$originTls = [string]$server.origin_tls
$caBundle = [string]$server.ca_bundle

function Set-ProcessEnvironment {
    param([hashtable]$Values)
    $previous = @{}
    foreach ($key in $Values.Keys) {
        $previous[$key] = [Environment]::GetEnvironmentVariable($key, "Process")
        [Environment]::SetEnvironmentVariable($key, [string]$Values[$key], "Process")
    }
    return $previous
}

function Restore-ProcessEnvironment {
    param([hashtable]$Values)
    foreach ($key in $Values.Keys) {
        [Environment]::SetEnvironmentVariable($key, $Values[$key], "Process")
    }
}

$results = [Collections.Generic.List[object]]::new()
$observedRenderingDevice = $null
function Invoke-MeshProbe {
    param(
        [string]$Id,
        [string]$Mode,
        [string]$Source,
        [string]$Target,
        [string]$Screenshot = "",
        [string]$Pack = "",
        [int]$Iterations = 0
    )

    $probeDirectory = Join-Path $runDirectory $Id
    New-Item -ItemType Directory -Path $probeDirectory -Force | Out-Null
    $stdoutPath = Join-Path $probeDirectory "godot.stdout.log"
    $stderrPath = Join-Path $probeDirectory "godot.stderr.log"
    $environment = @{
        GDSPATIAL_MESH_RUNTIME_MODE = $Mode
        GDSPATIAL_MESH_RUNTIME_SOURCE = $Source
        GDSPATIAL_MESH_RUNTIME_TARGET = $Target
        GDSPATIAL_MESH_RUNTIME_SCREENSHOT = $Screenshot
        GDSPATIAL_MESH_RUNTIME_PCK = $Pack
        GDSPATIAL_MESH_RUNTIME_ITERATIONS = if ($Iterations -gt 0) { [string]$Iterations } else { "" }
        GDSPATIAL_MESH_RUNTIME_CA_BUNDLE = $caBundle
    }
    $previous = Set-ProcessEnvironment -Values $environment
    try {
        $started = [Diagnostics.Stopwatch]::StartNew()
        $process = Start-Process `
            -FilePath $GodotExecutable `
            -ArgumentList @(
                "--path", $projectDirectory,
                "--audio-driver", "Dummy",
                "--rendering-driver", "vulkan",
                "--rendering-method", "forward_plus",
                "--gpu-validation",
                "--quit-after", "60000"
            ) `
            -NoNewWindow `
            -Wait `
            -PassThru `
            -RedirectStandardOutput $stdoutPath `
            -RedirectStandardError $stderrPath
        $started.Stop()
    }
    finally {
        Restore-ProcessEnvironment -Values $previous
    }
    $stdout = Get-Content -LiteralPath $stdoutPath -Raw -Encoding utf8
    $stderr = Get-Content -LiteralPath $stderrPath -Raw -Encoding utf8
    $deviceMatch = [regex]::Match(
        $stdout,
        '(?m)^Vulkan (?<api>[0-9.]+) - (?<method>.+?) - Using Device #(?<index>[0-9]+): (?<vendor>.+?) - (?<name>.+?)\s*$'
    )
    if ($deviceMatch.Success) {
        $observed = [pscustomobject][ordered]@{
            api = "Vulkan"
            api_version = $deviceMatch.Groups["api"].Value
            rendering_method = $deviceMatch.Groups["method"].Value
            device_index = [int]$deviceMatch.Groups["index"].Value
            vendor = $deviceMatch.Groups["vendor"].Value.Trim()
            name = $deviceMatch.Groups["name"].Value.Trim()
        }
        if ($null -eq $script:observedRenderingDevice) {
            $script:observedRenderingDevice = $observed
        } elseif (
            $script:observedRenderingDevice.name -ne $observed.name -or
            $script:observedRenderingDevice.device_index -ne $observed.device_index
        ) {
            throw "Mesh runtime probes changed Vulkan devices within one matrix."
        }
    }
    $jsonMatch = [regex]::Match(
        $stdout,
        '(?m)^\[gdspatial-mesh-runtime\] JSON (\{.*\})\s*$'
    )
    $payload = if ($jsonMatch.Success) {
        $jsonMatch.Groups[1].Value | ConvertFrom-Json
    } else {
        $null
    }
    $fatalDiagnostics = [regex]::Matches(
        $stdout + "`n" + $stderr,
        "(?m)(SCRIPT ERROR|ERROR:|VUID-)"
    ).Count
    $passed = $process.ExitCode -eq 0 -and
        $stdout.Contains("[gdspatial-mesh-runtime] PASS") -and
        $null -ne $payload -and
        [bool]$payload.passed -and
        $fatalDiagnostics -eq 0
    $record = [ordered]@{
        id = $Id
        result = if ($passed) { "PASS" } else { "FAIL" }
        mode = $Mode
        source = $Source
        exit_code = $process.ExitCode
        elapsed_ms = $started.ElapsedMilliseconds
        fatal_diagnostics = $fatalDiagnostics
        payload = $payload
        stdout_sha256 = (Get-FileHash -LiteralPath $stdoutPath -Algorithm SHA256).Hash.ToLowerInvariant()
        stderr_sha256 = (Get-FileHash -LiteralPath $stderrPath -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    $results.Add([pscustomobject]$record)
    if (-not $passed) {
        Get-Content -LiteralPath $stdoutPath -Tail 180 -ErrorAction SilentlyContinue
        Get-Content -LiteralPath $stderrPath -Tail 180 -ErrorAction SilentlyContinue
        throw "Mesh runtime probe failed: $Id"
    }
    Write-Host "[gdspatial-mesh-matrix] PASS $Id ($($started.ElapsedMilliseconds) ms)"
}

Add-Type -AssemblyName System.Drawing
function Compare-Png {
    param([string]$Reference, [string]$Actual)
    $left = [Drawing.Bitmap]::new($Reference)
    $right = [Drawing.Bitmap]::new($Actual)
    try {
        if ($left.Width -ne $right.Width -or $left.Height -ne $right.Height) {
            return [ordered]@{ result = "FAIL"; reason = "dimensions" }
        }
        $failed = 0L
        $maxDelta = 0.0
        $pixels = [long]$left.Width * [long]$left.Height
        for ($y = 0; $y -lt $left.Height; $y++) {
            for ($x = 0; $x -lt $left.Width; $x++) {
                $a = $left.GetPixel($x, $y)
                $b = $right.GetPixel($x, $y)
                $pixelFailed = $false
                foreach ($channel in @(
                    @($a.R, $b.R),
                    @($a.G, $b.G),
                    @($a.B, $b.B),
                    @($a.A, $b.A)
                )) {
                    $la = [Math]::Pow([double]$channel[0] / 255.0, 2.2)
                    $lb = [Math]::Pow([double]$channel[1] / 255.0, 2.2)
                    $delta = [Math]::Abs($la - $lb)
                    $maxDelta = [Math]::Max($maxDelta, $delta)
                    if ($delta -gt (2.0 / 255.0)) {
                        $pixelFailed = $true
                    }
                }
                if ($pixelFailed) {
                    $failed++
                }
            }
        }
        $ratio = if ($pixels -gt 0) { [double]$failed / [double]$pixels } else { 1.0 }
        return [ordered]@{
            result = if ($ratio -le 0.002) { "PASS" } else { "FAIL" }
            width = $left.Width
            height = $left.Height
            failed_pixels = $failed
            failed_pixel_ratio = $ratio
            max_linear_channel_delta = $maxDelta
            tolerance_max_channel_delta = 2.0 / 255.0
            tolerance_max_failing_pixel_ratio = 0.002
        }
    }
    finally {
        $left.Dispose()
        $right.Dispose()
    }
}

function Measure-Foreground {
    param([string]$Path)
    $image = [Drawing.Bitmap]::new($Path)
    try {
        $background = $image.GetPixel(0, 0)
        $count = 0L
        $minX = $image.Width
        $minY = $image.Height
        $maxX = -1
        $maxY = -1
        $foregroundRgbSum = @(0L, 0L, 0L)
        for ($y = 0; $y -lt $image.Height; $y++) {
            for ($x = 0; $x -lt $image.Width; $x++) {
                $pixel = $image.GetPixel($x, $y)
                $delta = [Math]::Max(
                    [Math]::Abs([int]$pixel.R - [int]$background.R),
                    [Math]::Max(
                        [Math]::Abs([int]$pixel.G - [int]$background.G),
                        [Math]::Abs([int]$pixel.B - [int]$background.B)
                    )
                )
                if ($delta -gt 2) {
                    $count++
                    $minX = [Math]::Min($minX, $x)
                    $minY = [Math]::Min($minY, $y)
                    $maxX = [Math]::Max($maxX, $x)
                    $maxY = [Math]::Max($maxY, $y)
                    $foregroundRgbSum[0] += $pixel.R
                    $foregroundRgbSum[1] += $pixel.G
                    $foregroundRgbSum[2] += $pixel.B
                }
            }
        }
        return [ordered]@{
            foreground_pixels = $count
            min_x = $minX
            min_y = $minY
            max_x = $maxX
            max_y = $maxY
            background_rgba = @($background.R, $background.G, $background.B, $background.A)
            foreground_rgb_sum = $foregroundRgbSum
        }
    }
    finally {
        $image.Dispose()
    }
}

function Compare-ForegroundGolden {
    param(
        [string]$Path,
        [object]$Expected
    )
    $actual = Measure-Foreground $Path
    $pixelDelta = [Math]::Abs(
        [long]$actual.foreground_pixels -
        [long]$Expected.foreground_pixels
    )
    $boundDelta = @(
        [Math]::Abs([int]$actual.min_x - [int]$Expected.min_x),
        [Math]::Abs([int]$actual.min_y - [int]$Expected.min_y),
        [Math]::Abs([int]$actual.max_x - [int]$Expected.max_x),
        [Math]::Abs([int]$actual.max_y - [int]$Expected.max_y)
    ) | Measure-Object -Maximum
    $backgroundDelta = 0
    for ($index = 0; $index -lt 4; $index++) {
        $backgroundDelta = [Math]::Max(
            $backgroundDelta,
            [Math]::Abs(
                [int]$actual.background_rgba[$index] -
                [int]$Expected.background_rgba[$index]
            )
        )
    }
    $foregroundRgbSumDelta = 0L
    for ($index = 0; $index -lt 3; $index++) {
        $foregroundRgbSumDelta = [Math]::Max(
            $foregroundRgbSumDelta,
            [Math]::Abs(
                [long]$actual.foreground_rgb_sum[$index] -
                [long]$Expected.foreground_rgb_sum[$index]
            )
        )
    }
    return [ordered]@{
        result = if (
            $pixelDelta -le [long]$Expected.max_foreground_pixel_delta -and
            [int]$boundDelta.Maximum -le [int]$Expected.max_bound_delta -and
            $backgroundDelta -le [int]$Expected.max_background_channel_delta -and
            $foregroundRgbSumDelta -le
                [long]$Expected.max_foreground_rgb_sum_delta
        ) { "PASS" } else { "FAIL" }
        foreground_pixels = $actual.foreground_pixels
        min_x = $actual.min_x
        min_y = $actual.min_y
        max_x = $actual.max_x
        max_y = $actual.max_y
        background_rgba = $actual.background_rgba
        expected_foreground_pixels = [long]$Expected.foreground_pixels
        foreground_pixel_delta = $pixelDelta
        max_foreground_pixel_delta = [long]$Expected.max_foreground_pixel_delta
        maximum_bound_delta = [int]$boundDelta.Maximum
        max_bound_delta = [int]$Expected.max_bound_delta
        maximum_background_channel_delta = $backgroundDelta
        max_background_channel_delta = [int]$Expected.max_background_channel_delta
        foreground_rgb_sum = $actual.foreground_rgb_sum
        expected_foreground_rgb_sum = $Expected.foreground_rgb_sum
        maximum_foreground_rgb_sum_delta = $foregroundRgbSumDelta
        max_foreground_rgb_sum_delta = [long]$Expected.max_foreground_rgb_sum_delta
    }
}

$comparisons = [ordered]@{}
try {
    $imageRoot = Join-Path $runDirectory "images"
    New-Item -ItemType Directory -Path $imageRoot -Force | Out-Null
    $localGlb = Join-Path $imageRoot "local-glb.png"
    $localB3dm = Join-Path $imageRoot "local-b3dm.png"
    $localRelative = Join-Path $imageRoot "local-relative.png"
    $pckGlb = Join-Path $imageRoot "pck-glb.png"
    $pckB3dm = Join-Path $imageRoot "pck-b3dm.png"
    $pckRelative = Join-Path $imageRoot "pck-relative.png"
    $httpsGlb = Join-Path $imageRoot "https-glb.png"
    $httpsB3dm = Join-Path $imageRoot "https-b3dm.png"
    $httpsRelative = Join-Path $imageRoot "https-relative.png"
    $rebasePrefix = Join-Path $imageRoot "rebase"

    Invoke-MeshProbe "local-glb" "basic" "res://fixtures/glb/tileset.json" "0,0.33,-0.33" $localGlb
    Invoke-MeshProbe "local-b3dm" "basic" "res://fixtures/b3dm/tileset.json" "200,100,-300" $localB3dm
    Invoke-MeshProbe "local-relative" "basic" "res://fixtures/relative/tileset.json" "3,2,-0.5" $localRelative
    Invoke-MeshProbe "pck-glb" "basic" "res://mounted-mesh/glb/tileset.json" "0,0.33,-0.33" $pckGlb $pckPath
    Invoke-MeshProbe "pck-b3dm" "basic" "res://mounted-mesh/b3dm/tileset.json" "200,100,-300" $pckB3dm $pckPath
    Invoke-MeshProbe "pck-relative" "basic" "res://mounted-mesh/relative/tileset.json" "3,2,-0.5" $pckRelative $pckPath
    Invoke-MeshProbe "https-glb" "basic" "$originTls/selection/glb/tileset.json" "0,0.33,-0.33" $httpsGlb
    Invoke-MeshProbe "https-b3dm" "basic" "$originTls/selection/b3dm/tileset.json" "200,100,-300" $httpsB3dm
    Invoke-MeshProbe "https-relative" "basic" "$originTls/selection/relative/tileset.json" "3,2,-0.5" $httpsRelative
    Invoke-MeshProbe "rebase" "rebase" "res://fixtures/relative/tileset.json" "3,2,-0.5" $rebasePrefix
    Invoke-MeshProbe "fallback-add" "fallback" "res://fixtures/fallback-add/tileset.json" "0,0.33,-0.33"
    Invoke-MeshProbe "fallback-replace" "fallback" "res://fixtures/fallback-replace/tileset.json" "0,0.33,-0.33"
    Invoke-MeshProbe "cancellation" "cancellation" "res://fixtures/glb/tileset.json" "0,0.33,-0.33"
    Invoke-MeshProbe "failed-dependency" "failure" "res://fixtures/failed-dependency/tileset.json" "3,2,-0.5"
    Invoke-MeshProbe "cache-sharing" "cache" "res://fixtures/glb/tileset.json" "0,0.33,-0.33"
    Invoke-MeshProbe "churn-glb" "churn" "res://fixtures/glb/tileset.json" "0,0.33,-0.33" "" "" $ChurnIterations
    Invoke-MeshProbe "churn-b3dm" "churn" "res://fixtures/b3dm/tileset.json" "200,100,-300" "" "" $ChurnIterations

    $comparisons["pck_glb"] = Compare-Png $localGlb $pckGlb
    $comparisons["https_glb"] = Compare-Png $localGlb $httpsGlb
    $comparisons["pck_b3dm"] = Compare-Png $localB3dm $pckB3dm
    $comparisons["https_b3dm"] = Compare-Png $localB3dm $httpsB3dm
    $comparisons["pck_relative"] = Compare-Png $localRelative $pckRelative
    $comparisons["https_relative"] = Compare-Png $localRelative $httpsRelative
    $comparisons["rebase"] = Compare-Png "$rebasePrefix.before.png" "$rebasePrefix.after.png"
    $comparisons["foreground_glb"] = Compare-ForegroundGolden `
        $localGlb $renderedGolden.signatures.glb
    $comparisons["foreground_b3dm"] = Compare-ForegroundGolden `
        $localB3dm $renderedGolden.signatures.b3dm
    $comparisons["foreground_relative"] = Compare-ForegroundGolden `
        $localRelative $renderedGolden.signatures.relative
    foreach ($key in @(
        "pck_glb",
        "https_glb",
        "pck_b3dm",
        "https_b3dm",
        "pck_relative",
        "https_relative",
        "rebase",
        "foreground_glb",
        "foreground_b3dm",
        "foreground_relative"
    )) {
        if ($comparisons[$key].result -ne "PASS") {
            throw "Rendered golden comparison failed: $key"
        }
    }
}
finally {
    Write-Utf8File -Path $stopPath -Content "stop`n"
    if ($null -ne $serverProcess -and -not $serverProcess.HasExited) {
        if (-not $serverProcess.WaitForExit(10000)) {
            Stop-Process -Id $serverProcess.Id -Force
        }
    }
}

$fixtureHashes = [ordered]@{}
Get-ChildItem -LiteralPath $generatedFixtures -File -Recurse |
    Sort-Object FullName |
    ForEach-Object {
        $relative = $_.FullName.Substring($generatedFixtures.Length + 1).Replace('\', '/')
        $fixtureHashes[$relative] = (
            Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256
        ).Hash.ToLowerInvariant()
    }
if ($null -eq $observedRenderingDevice) {
    throw "No Vulkan rendering-device identity was observed in Mesh probe logs."
}
$videoControllers = @(
    Get-CimInstance Win32_VideoController |
        Select-Object Name, DriverVersion, AdapterRAM
)
$gpu = $videoControllers |
    Where-Object { $_.Name -eq $observedRenderingDevice.name } |
    Select-Object -First 1
if ($null -eq $gpu) {
    $gpu = [pscustomobject][ordered]@{
        Name = $observedRenderingDevice.name
        DriverVersion = "not_reported_by_matching_Win32_VideoController"
        AdapterRAM = $null
    }
}
$cpu = Get-CimInstance Win32_Processor |
    Select-Object -First 1 Name, NumberOfCores, NumberOfLogicalProcessors
$machine = Get-CimInstance Win32_ComputerSystem
$summary = [ordered]@{
    schema = "gdspatial-mesh-runtime-matrix-v1"
    result = "PASS"
    change = "add-mesh-glb-b3dm-adapter"
    profile = "gdspatial.mesh.profile.v1"
    profile_sha256 = "7b1a6792404be735136fdeefb4f8e7ea20ebba82262847f0e5a3645859b7f405"
    approved_fixture_manifest_sha256 = "9df3c418c2747329f4a30a785edbfdde4c65a96d3845f01ab8da5280191e482b"
    khr_spz_dg6 = "NOT_APPROVED_NOT_IN_SCOPE"
    dg9_status = "ENGINEERING_HOST_MEASUREMENT_ONLY_NO_APPROVED_THRESHOLDS"
    hardware = [ordered]@{
        os = [Environment]::OSVersion.VersionString
        cpu = $cpu
        gpu = $gpu
        rendering_device = $observedRenderingDevice
        video_controllers = $videoControllers
        total_physical_memory_bytes = [long]$machine.TotalPhysicalMemory
    }
    godot_executable_sha256 = (Get-FileHash -LiteralPath $GodotExecutable -Algorithm SHA256).Hash.ToLowerInvariant()
    extension_sha256 = (Get-FileHash -LiteralPath $extension -Algorithm SHA256).Hash.ToLowerInvariant()
    nested_pck = [ordered]@{
        bytes = (Get-Item -LiteralPath $pckPath).Length
        sha256 = (Get-FileHash -LiteralPath $pckPath -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    churn_iterations_per_container = $ChurnIterations
    probes = $results
    rendered_golden_comparisons = $comparisons
    runtime_fixture_sha256 = $fixtureHashes
}
$summaryPath = Join-Path $OutputDirectory "matrix-summary.json"
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
Write-Utf8File -Path $summaryPath -Content (($summary | ConvertTo-Json -Depth 20) + "`n")
Write-Host "[gdspatial-mesh-matrix] PASS probes=$($results.Count) churn=$ChurnIterations/container"
Write-Host "[gdspatial-mesh-matrix] Summary: $summaryPath"
