[CmdletBinding()]
param(
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$OutputDirectory = "",
    [ValidateSet("glb", "b3dm")]
    [string]$Container = "glb",
    [string]$Fixture = ""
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
    $OutputDirectory = Join-Path $repositoryRoot "tests\.artifacts\mesh-runtime-probe"
}

$templateProject = Join-Path $PSScriptRoot "project"
$projectDirectory = Join-Path $OutputDirectory "project-$PID"
$binDirectory = Join-Path $projectDirectory "bin"
$fixtureDirectory = Join-Path $projectDirectory "fixtures"
New-Item -ItemType Directory -Path $binDirectory, $fixtureDirectory -Force | Out-Null
Copy-Item -Path (Join-Path $templateProject "*") -Destination $projectDirectory -Recurse -Force
Copy-Item `
    -LiteralPath (Join-Path $BuildDirectory "gdspatial_complete.dll") `
    -Destination (Join-Path $binDirectory "gdspatial_complete.windows.editor.x86_64.dll") `
    -Force
$godotCacheDirectory = Join-Path $projectDirectory ".godot"
New-Item -ItemType Directory -Path $godotCacheDirectory -Force | Out-Null
[IO.File]::WriteAllText(
    (Join-Path $godotCacheDirectory ".gdignore"),
    "",
    [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText(
    (Join-Path $godotCacheDirectory "extension_list.cfg"),
    "res://gdspatial.gdextension`n",
    [Text.UTF8Encoding]::new($false))

$contentName = if (-not [string]::IsNullOrWhiteSpace($Fixture)) {
    $Fixture
} elseif ($Container -eq "b3dm") {
    "minimal.b3dm"
} else {
    "minimal_triangle.glb"
}
$contentSource = Join-Path $repositoryRoot "tests\fixtures\mesh-profile-v1\positive\$contentName"
Copy-Item -LiteralPath $contentSource -Destination (Join-Path $fixtureDirectory $contentName) -Force
$tilesetPath = Join-Path $fixtureDirectory "tileset-$Container.json"
$tileset = [ordered]@{
    asset = [ordered]@{ version = "1.1" }
    geometricError = 0
    root = [ordered]@{
        boundingVolume = [ordered]@{
            box = if ($contentName -eq "minimal.b3dm") {
                @(100, 200, 300, 10, 0, 0, 0, 10, 0, 0, 0, 10)
            } else {
                @(0, 0, 0, 10, 0, 0, 0, 10, 0, 0, 0, 10)
            }
        }
        geometricError = 0
        transform = @(
            1, 0, 0, 0,
            0, 1, 0, 0,
            0, 0, 1, 0,
            6378137, 0, 0, 1
        )
        content = [ordered]@{ uri = $contentName }
    }
}
[IO.File]::WriteAllText(
    $tilesetPath,
    (($tileset | ConvertTo-Json -Depth 8 -Compress) + "`n"),
    [Text.UTF8Encoding]::new($false))

$stdoutPath = Join-Path $OutputDirectory "$Container.stdout.log"
$stderrPath = Join-Path $OutputDirectory "$Container.stderr.log"
$screenshotPath = Join-Path $OutputDirectory "$Container.png"
$previousSource = $env:GDSPATIAL_MESH_RUNTIME_SOURCE
$previousScreenshot = $env:GDSPATIAL_MESH_RUNTIME_SCREENSHOT
$previousTarget = $env:GDSPATIAL_MESH_RUNTIME_TARGET
try {
    $env:GDSPATIAL_MESH_RUNTIME_SOURCE = "res://fixtures/tileset-$Container.json"
    $env:GDSPATIAL_MESH_RUNTIME_SCREENSHOT = $screenshotPath
    $env:GDSPATIAL_MESH_RUNTIME_TARGET = if ($contentName -eq "minimal.b3dm") {
        "200,100,-300"
    } elseif ($contentName -eq "textured_quad.glb") {
        "3,2,-0.5"
    } else {
        "0,0.33,-0.33"
    }
    $process = Start-Process `
        -FilePath $GodotExecutable `
        -ArgumentList @(
            "--path", $projectDirectory,
            "--audio-driver", "Dummy",
            "--rendering-driver", "vulkan",
            "--rendering-method", "forward_plus",
            "--gpu-validation",
            "--quit-after", "1500"
        ) `
        -NoNewWindow `
        -Wait `
        -PassThru `
        -RedirectStandardOutput $stdoutPath `
        -RedirectStandardError $stderrPath
}
finally {
    $env:GDSPATIAL_MESH_RUNTIME_SOURCE = $previousSource
    $env:GDSPATIAL_MESH_RUNTIME_SCREENSHOT = $previousScreenshot
    $env:GDSPATIAL_MESH_RUNTIME_TARGET = $previousTarget
}

$stdout = Get-Content -LiteralPath $stdoutPath -Raw -Encoding utf8
$stderr = Get-Content -LiteralPath $stderrPath -Raw -Encoding utf8
$fatalDiagnostics = [regex]::Matches(
    $stdout + "`n" + $stderr,
    "(?m)(SCRIPT ERROR|ERROR:|VUID-)"
).Count
$passed = $process.ExitCode -eq 0 -and
    $stdout.Contains("[gdspatial-mesh-runtime] PASS") -and
    $fatalDiagnostics -eq 0 -and
    (Test-Path -LiteralPath $screenshotPath -PathType Leaf)
if (-not $passed) {
    Get-Content -LiteralPath $stdoutPath -Tail 160 -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $stderrPath -Tail 160 -ErrorAction SilentlyContinue
    throw "Mesh runtime $Container probe failed. See $OutputDirectory"
}
Write-Host "[gdspatial-mesh-runtime] PASS container=$Container"
