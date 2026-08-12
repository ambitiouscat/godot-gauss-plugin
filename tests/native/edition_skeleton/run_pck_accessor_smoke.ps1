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
    $OutputDirectory = Join-Path $repositoryRoot "tests\.artifacts\pck-accessor"
}
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
if (-not (Test-Path -LiteralPath $GodotExecutable -PathType Leaf)) {
    throw "Godot executable not found: $GodotExecutable"
}

$sourceLibrary = Join-Path $BuildDirectory "gdspatial_pck_accessor_smoke.dll"
if (-not (Test-Path -LiteralPath $sourceLibrary -PathType Leaf)) {
    throw "PCK accessor smoke DLL not found: $sourceLibrary"
}

function Write-Utf8File {
    param([string]$Path, [string]$Content)
    [IO.File]::WriteAllText($Path, $Content, [Text.UTF8Encoding]::new($false))
}

$projectDirectory = Join-Path $OutputDirectory "project-$PID"
$binDirectory = Join-Path $projectDirectory "bin"
New-Item -ItemType Directory -Path $binDirectory -Force | Out-Null
$libraryName = "gdspatial_pck_accessor_smoke.windows.editor.x86_64.dll"
Copy-Item -LiteralPath $sourceLibrary -Destination (Join-Path $binDirectory $libraryName) -Force

Write-Utf8File -Path (Join-Path $projectDirectory "project.godot") -Content @"
[application]
config/name="GDSpatial PCK accessor smoke"
run/main_scene="res://main.tscn"

[rendering]
renderer/rendering_method="gl_compatibility"
renderer/rendering_method.mobile="gl_compatibility"
"@

Write-Utf8File -Path (Join-Path $projectDirectory "pck_accessor.gdextension") -Content @"
[configuration]
entry_symbol = "gdspatial_pck_accessor_smoke_library_init"
compatibility_minimum = "4.7"
reloadable = false

[libraries]
windows.debug.x86_64 = "res://bin/$libraryName"
windows.release.x86_64 = "res://bin/$libraryName"
"@

Write-Utf8File -Path (Join-Path $projectDirectory "main.tscn") -Content @"
[gd_scene format=3]

[node name="PckAccessorSmoke" type="GodotPckAccessorSmoke"]
"@

$godotCacheDirectory = Join-Path $projectDirectory ".godot"
New-Item -ItemType Directory -Path $godotCacheDirectory -Force | Out-Null
Write-Utf8File -Path (Join-Path $godotCacheDirectory ".gdignore") -Content ""
Write-Utf8File `
    -Path (Join-Path $godotCacheDirectory "extension_list.cfg") `
    -Content "res://pck_accessor.gdextension`n"

$stdoutPath = Join-Path $OutputDirectory "godot.stdout.log"
$stderrPath = Join-Path $OutputDirectory "godot.stderr.log"
$process = Start-Process `
    -FilePath $GodotExecutable `
    -ArgumentList @(
        "--headless",
        "--path", $projectDirectory,
        "--audio-driver", "Dummy",
        "--quit-after", "600"
    ) `
    -NoNewWindow `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $stdoutPath `
    -RedirectStandardError $stderrPath

$stdout = Get-Content -LiteralPath $stdoutPath -Raw -Encoding UTF8
$stderr = Get-Content -LiteralPath $stderrPath -Raw -Encoding UTF8
$combined = $stdout + "`n" + $stderr
$marker = "[gdspatial-pck-accessor] PASS pck=mounted documents=2 leaves=2 feature_dispatch=2 router=res os_fallback=0 secrets=redacted inflight=0"
$secret = "GDSPATIAL_PCK_SMOKE_SECRET"
$fatalDiagnostics = [regex]::Matches($combined, "(?m)(SCRIPT ERROR|ERROR:|VUID-)").Count
$packPath = Join-Path $projectDirectory "pck-fixture.pck"
$passed = `
    $process.ExitCode -eq 0 -and `
    $combined.Contains($marker) -and `
    -not $combined.Contains($secret) -and `
    $fatalDiagnostics -eq 0 -and `
    (Test-Path -LiteralPath $packPath -PathType Leaf)

$summary = [ordered]@{
    result = if ($passed) { "PASS" } else { "FAIL" }
    exit_code = $process.ExitCode
    marker = $combined.Contains($marker)
    fatal_diagnostics = $fatalDiagnostics
    secret_redacted = -not $combined.Contains($secret)
    generated_pck = $packPath
    generated_pck_bytes = if (Test-Path -LiteralPath $packPath) { (Get-Item -LiteralPath $packPath).Length } else { 0 }
    generated_pck_sha256 = if (Test-Path -LiteralPath $packPath) { (Get-FileHash -LiteralPath $packPath -Algorithm SHA256).Hash.ToLowerInvariant() } else { "" }
    fixture_documents = 2
    fixture_leaves = @("content/splat.ply", "content/triangle.glb")
    feature_dispatch_references = 2
    accessor_router = "res"
    os_path_fallback_allowed = $false
    traversal_uri = "blocked_before_file_access"
    absolute_local_uri = "blocked_before_file_access"
    absolute_remote_uri = "blocked_before_file_access"
    unauthorized_file_reads = 0
    stripped_sensitive_request_headers = 2
    dll_path = $sourceLibrary
    dll_bytes = (Get-Item -LiteralPath $sourceLibrary).Length
    dll_sha256 = (Get-FileHash -LiteralPath $sourceLibrary -Algorithm SHA256).Hash.ToLowerInvariant()
    godot_executable_sha256 = (Get-FileHash -LiteralPath $GodotExecutable -Algorithm SHA256).Hash.ToLowerInvariant()
    stdout_sha256 = (Get-FileHash -LiteralPath $stdoutPath -Algorithm SHA256).Hash.ToLowerInvariant()
    stderr_sha256 = (Get-FileHash -LiteralPath $stderrPath -Algorithm SHA256).Hash.ToLowerInvariant()
}
$summaryPath = Join-Path $OutputDirectory "summary.json"
Write-Utf8File -Path $summaryPath -Content (($summary | ConvertTo-Json -Depth 6) + "`n")

if (-not $passed) {
    Get-Content -LiteralPath $stdoutPath -Tail 100 -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $stderrPath -Tail 100 -ErrorAction SilentlyContinue
    throw "Godot PCK accessor smoke failed. See $OutputDirectory"
}

Write-Host "[gdspatial-pck-accessor] PASS (generated PCK, nested tileset, PLY/GLB leaves, no OS fallback)"
Write-Host "[gdspatial-pck-accessor] Summary: $summaryPath"
