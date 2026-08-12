[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$GodotExecutable,

    [Parameter(Mandatory = $true)]
    [string]$EditionArtifactRoot,

    [string]$OutputDirectory = ""
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path -LiteralPath $GodotExecutable -PathType Leaf)) {
    throw "Godot executable not found: $GodotExecutable"
}
if (-not (Test-Path -LiteralPath $EditionArtifactRoot -PathType Container)) {
    throw "Edition artifact root not found: $EditionArtifactRoot"
}

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $repositoryRoot "tests\.artifacts\windows-edition-load"
}
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null

function Write-Utf8File {
    param(
        [string]$Path,
        [string]$Content
    )
    [IO.File]::WriteAllText($Path, $Content, [Text.UTF8Encoding]::new($false))
}

$results = @()
foreach ($edition in @("complete", "gaussian", "3d_tiles")) {
    $libraryName = "gdspatial_$edition.dll"
    $sourceLibrary = Join-Path (Join-Path $EditionArtifactRoot $edition) $libraryName
    if (-not (Test-Path -LiteralPath $sourceLibrary -PathType Leaf)) {
        throw "Edition DLL not found: $sourceLibrary"
    }

    $projectDirectory = Join-Path $OutputDirectory $edition
    New-Item -ItemType Directory -Path $projectDirectory -Force | Out-Null
    New-Item `
        -ItemType Directory `
        -Path (Join-Path $projectDirectory ".godot") `
        -Force | Out-Null
    $projectLibrary = Join-Path $projectDirectory $libraryName
    Copy-Item -LiteralPath $sourceLibrary -Destination $projectLibrary -Force

    Write-Utf8File -Path (Join-Path $projectDirectory "project.godot") -Content @"
[application]
config/name="GDSpatial $edition load smoke"

[rendering]
renderer/rendering_method="gl_compatibility"
renderer/rendering_method.mobile="gl_compatibility"
"@
    Write-Utf8File -Path (Join-Path $projectDirectory "gdspatial.gdextension") -Content @"
[configuration]
entry_symbol = "gdspatial_library_init"
compatibility_minimum = "4.4"
reloadable = false

[libraries]
windows.debug.x86_64 = "res://$libraryName"
windows.release.x86_64 = "res://$libraryName"
"@
    Write-Utf8File `
        -Path (Join-Path $projectDirectory ".godot\extension_list.cfg") `
        -Content "res://gdspatial.gdextension`n"

    $stdoutPath = Join-Path $projectDirectory "godot.stdout.log"
    $stderrPath = Join-Path $projectDirectory "godot.stderr.log"
    $process = Start-Process `
        -FilePath $GodotExecutable `
        -ArgumentList @("--headless", "--editor", "--path", $projectDirectory, "--quit-after", "2", "--audio-driver", "Dummy") `
        -NoNewWindow `
        -Wait `
        -PassThru `
        -RedirectStandardOutput $stdoutPath `
        -RedirectStandardError $stderrPath
    $stdout = Get-Content -LiteralPath $stdoutPath -Raw -Encoding UTF8
    $stderr = Get-Content -LiteralPath $stderrPath -Raw -Encoding UTF8
    $combined = $stdout + "`n" + $stderr
    $initialized = $combined.Contains("[gdspatial] initialized restart-only Edition skeleton: $edition")
    $fatalDiagnostics = [regex]::Matches(
        $combined,
        "(?m)(SCRIPT ERROR|ERROR:|VUID-)"
    ).Count
    $passed = $process.ExitCode -eq 0 -and $initialized -and $fatalDiagnostics -eq 0

    $results += [ordered]@{
        edition = $edition
        dll_path = $sourceLibrary
        dll_bytes = (Get-Item -LiteralPath $sourceLibrary).Length
        dll_sha256 = (Get-FileHash -LiteralPath $sourceLibrary -Algorithm SHA256).Hash.ToLowerInvariant()
        exit_code = $process.ExitCode
        initialized = $initialized
        fatal_diagnostics = $fatalDiagnostics
        stdout_sha256 = (Get-FileHash -LiteralPath $stdoutPath -Algorithm SHA256).Hash.ToLowerInvariant()
        stderr_sha256 = (Get-FileHash -LiteralPath $stderrPath -Algorithm SHA256).Hash.ToLowerInvariant()
        result = if ($passed) { "PASS" } else { "FAIL" }
    }
    if (-not $passed) {
        throw "Godot load smoke failed for '$edition'. See $projectDirectory"
    }
}

$summaryPath = Join-Path $OutputDirectory "summary.json"
Write-Utf8File `
    -Path $summaryPath `
    -Content (($results | ConvertTo-Json -Depth 5) + "`n")
Write-Host "[gdspatial-windows-load] PASS (3 Editions; exact adapter entry linked)"
Write-Host "[gdspatial-windows-load] Summary: $summaryPath"
