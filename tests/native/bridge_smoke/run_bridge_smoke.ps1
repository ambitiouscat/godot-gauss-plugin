param(
    [string]$GodotExecutable = "",
    [string]$GodotCppDirectory = "",
    [string]$Generator = "Visual Studio 17 2022"
)

$ErrorActionPreference = "Stop"
$sourceRoot = $PSScriptRoot
$repoRoot = (Resolve-Path (Join-Path $sourceRoot "..\..\..")).Path
$artifactRoot = Join-Path $repoRoot "tests\.artifacts\native-bridge-smoke"
$apiRoot = Join-Path $artifactRoot "api"
$apiDumpRoot = Join-Path $apiRoot "latest-dump"
$buildRoot = Join-Path $artifactRoot "build"
$runtimeProject = Join-Path $buildRoot "runtime_project"
$resultPath = Join-Path $runtimeProject "bridge-smoke-result.json"

function Get-Dg2aSearchRoots {
    $roots = [System.Collections.Generic.List[string]]::new()
    foreach ($seed in @((Get-Location).Path, $repoRoot)) {
        $cursor = [System.IO.Path]::GetFullPath($seed)
        for ($depth = 0; $depth -lt 6 -and -not [string]::IsNullOrWhiteSpace($cursor); $depth++) {
            if (-not $roots.Contains($cursor)) {
                $roots.Add($cursor)
            }
            $parent = Split-Path $cursor -Parent
            if ([string]::IsNullOrWhiteSpace($parent) -or $parent -eq $cursor) {
                break
            }
            $cursor = $parent
        }
    }
    return $roots
}

$searchRoots = Get-Dg2aSearchRoots
if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $GodotExecutable = $env:GDGS_GODOT
}
if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $GodotExecutable = $searchRoots | ForEach-Object {
        @(
            (Join-Path $_ "godot_work\bin\godot.windows.editor.x86_64.mono.console.exe"),
            (Join-Path $_ "godot_work\bin\godot.windows.editor.x86_64.console.exe")
        )
    } | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
}
if ([string]::IsNullOrWhiteSpace($GodotCppDirectory)) {
    $GodotCppDirectory = $env:GDGS_GODOT_CPP
}
if ([string]::IsNullOrWhiteSpace($GodotCppDirectory)) {
    $GodotCppDirectory = $searchRoots | ForEach-Object {
        Join-Path $_ "gaussian-reference\godot-cpp"
    } | Where-Object { Test-Path -LiteralPath $_ -PathType Container } | Select-Object -First 1
}
if ([string]::IsNullOrWhiteSpace($GodotExecutable) -or -not (Test-Path -LiteralPath $GodotExecutable -PathType Leaf)) {
    throw "Godot executable not found: $GodotExecutable"
}
if ([string]::IsNullOrWhiteSpace($GodotCppDirectory) -or -not (Test-Path -LiteralPath $GodotCppDirectory -PathType Container)) {
    throw "Pinned godot-cpp checkout not found: $GodotCppDirectory"
}

$GodotExecutable = (Resolve-Path -LiteralPath $GodotExecutable).Path
$GodotCppDirectory = (Resolve-Path -LiteralPath $GodotCppDirectory).Path
$actualGodotCppCommit = (git -C $GodotCppDirectory rev-parse HEAD).Trim()
$expectedGodotCppCommit = "ba0edfed90512ec64aba51d4295a3e7e30112f86"
if ($actualGodotCppCommit -ne $expectedGodotCppCommit) {
    throw "godot-cpp commit mismatch. Expected $expectedGodotCppCommit, got $actualGodotCppCommit"
}
$null = git -C $GodotCppDirectory diff --quiet --ignore-submodules HEAD --
if ($LASTEXITCODE -ne 0) {
    throw "Pinned godot-cpp tracked content differs from HEAD. Refusing DG-2A smoke."
}

New-Item -ItemType Directory -Force -Path $artifactRoot, $apiRoot | Out-Null
Remove-Item -LiteralPath $resultPath -Force -ErrorAction SilentlyContinue
if (Test-Path -LiteralPath $apiDumpRoot) {
    Remove-Item -LiteralPath $apiDumpRoot -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $apiDumpRoot | Out-Null

$apiStdout = Join-Path $artifactRoot "api.stdout.log"
$apiStderr = Join-Path $artifactRoot "api.stderr.log"
Push-Location $apiDumpRoot
try {
    $previousErrorAction = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & $GodotExecutable --headless --dump-extension-api 1> $apiStdout 2> $apiStderr
    $apiExit = $LASTEXITCODE
    $ErrorActionPreference = $previousErrorAction
} finally {
    Pop-Location
}
if ($apiExit -ne 0) {
    throw "Godot extension API dump failed with exit code $apiExit."
}
$dumpedApiFile = Join-Path $apiDumpRoot "extension_api.json"
if (-not (Test-Path -LiteralPath $dumpedApiFile -PathType Leaf)) {
    throw "Godot did not produce extension_api.json in $apiDumpRoot"
}
$apiFile = Join-Path $apiRoot "extension_api.json"
$replaceApiFile = -not (Test-Path -LiteralPath $apiFile -PathType Leaf)
if (-not $replaceApiFile) {
    $existingApiHash = (Get-FileHash -LiteralPath $apiFile -Algorithm SHA256).Hash
    $dumpedApiHash = (Get-FileHash -LiteralPath $dumpedApiFile -Algorithm SHA256).Hash
    $replaceApiFile = $existingApiHash -ne $dumpedApiHash
}
if ($replaceApiFile) {
    Copy-Item -LiteralPath $dumpedApiFile -Destination $apiFile -Force
}
Remove-Item -LiteralPath $apiDumpRoot -Recurse -Force

$configureLog = Join-Path $artifactRoot "configure.log"
$configureArguments = @(
    "-S", $sourceRoot,
    "-B", $buildRoot,
    "-G", $Generator,
    "-A", "x64",
    "-DGDGS_GODOT_CPP_DIR=$GodotCppDirectory",
    "-DGDGS_CUSTOM_API_FILE=$apiFile",
    "-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded"
)
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& cmake @configureArguments *> $configureLog
$configureExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
if ($configureExit -ne 0) {
    Get-Content -LiteralPath $configureLog -Tail 120
    throw "CMake configure failed with exit code $configureExit."
}

$buildLog = Join-Path $artifactRoot "build.log"
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& cmake --build $buildRoot --config Release --target gdgs_bridge_smoke --parallel *> $buildLog
$buildExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
if ($buildExit -ne 0) {
    Get-Content -LiteralPath $buildLog -Tail 160
    throw "CMake build failed with exit code $buildExit."
}

$libraryPath = Join-Path $runtimeProject "bin\gdgs_bridge_smoke.windows.editor.x86_64.dll"
if (-not (Test-Path -LiteralPath $libraryPath -PathType Leaf)) {
    throw "Native smoke library was not produced: $libraryPath"
}

$importStdout = Join-Path $artifactRoot "import.stdout.log"
$importStderr = Join-Path $artifactRoot "import.stderr.log"
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $GodotExecutable --path $runtimeProject --editor --import --audio-driver Dummy --rendering-driver vulkan --rendering-method forward_plus --quit-after 3 1> $importStdout 2> $importStderr
$importExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
if ($importExit -ne 0) {
    throw "Godot import/load smoke failed with exit code $importExit."
}

$runStdout = Join-Path $artifactRoot "run.stdout.log"
$runStderr = Join-Path $artifactRoot "run.stderr.log"
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $GodotExecutable --path $runtimeProject --audio-driver Dummy --rendering-driver vulkan --rendering-method forward_plus --gpu-validation 1> $runStdout 2> $runStderr
$runExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction

$combinedLog = @(
    (Get-Content -LiteralPath $importStdout -Raw -ErrorAction SilentlyContinue),
    (Get-Content -LiteralPath $importStderr -Raw -ErrorAction SilentlyContinue),
    (Get-Content -LiteralPath $runStdout -Raw -ErrorAction SilentlyContinue),
    (Get-Content -LiteralPath $runStderr -Raw -ErrorAction SilentlyContinue)
) -join "`n"
$targetErrors = @($combinedLog -split "`r?`n" | Where-Object {
    $_ -match "^SCRIPT ERROR:" -or
    $_ -match "^ERROR:" -or
    $_ -match "VUID-" -or
    $_ -match "GDGS_BRIDGE_SMOKE_(WRITE_)?FAILED"
})
if ($runExit -ne 0 -or -not (Test-Path -LiteralPath $resultPath -PathType Leaf)) {
    $targetErrors | Select-Object -First 40 | ForEach-Object { Write-Warning $_ }
    throw "Godot RD/Compositor smoke failed with exit code $runExit."
}

$result = Get-Content -LiteralPath $resultPath -Raw | ConvertFrom-Json
$initialized = $combinedLog.Contains("[gdgs-bridge-smoke] initialize scene")
$terminated = $combinedLog.Contains("[gdgs-bridge-smoke] terminate scene")
$ok = [bool]$result.ok -and $initialized -and $terminated -and $targetErrors.Count -eq 0

$summary = [ordered]@{
    schema = "gdgs-dg2a-bridge-smoke-summary-v1"
    captured_at = (Get-Date).ToUniversalTime().ToString("o")
    ok = $ok
    candidate = [ordered]@{
        platform = "windows_x64"
        godot_version = $result.host.godot_version
        godot_executable_sha256 = (Get-FileHash -LiteralPath $GodotExecutable -Algorithm SHA256).Hash.ToLowerInvariant()
        extension_api_sha256 = (Get-FileHash -LiteralPath $apiFile -Algorithm SHA256).Hash.ToLowerInvariant()
        godot_cpp_commit = $actualGodotCppCommit
        godot_cpp_license_sha256 = (Get-FileHash -LiteralPath (Join-Path $GodotCppDirectory "LICENSE.md") -Algorithm SHA256).Hash.ToLowerInvariant()
        compiler = "MSVC 19.44.35223"
        crt = "MultiThreaded (/MT)"
        configuration = "Release"
        precision = "single"
    }
    native_library = [ordered]@{
        bytes = (Get-Item -LiteralPath $libraryPath).Length
        sha256 = (Get-FileHash -LiteralPath $libraryPath -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    observations = [ordered]@{
        extension_initialized = $initialized
        extension_terminated = $terminated
        rendering_server_available = [bool]$result.host.rendering_server_available
        rendering_device_available_on_main = [bool]$result.host.rendering_device_available
        main_probe_is_on_render_thread = [bool]$result.host.called_from_render_thread
        compositor_callback_count = [int64]$result.callback_count
        rendering_device_available_in_callback = [bool]$result.rendering_device_available
        storage_buffer_create_free_round_trip = [bool]$result.storage_buffer_round_trip
        validation_error_count = $targetErrors.Count
    }
}
$summaryPath = Join-Path $artifactRoot "summary.json"
$summary | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $summaryPath -Encoding UTF8

Write-Host "[gdgs-dg2a] Summary: $summaryPath"
if (-not $ok) {
    $targetErrors | Select-Object -First 40 | ForEach-Object { Write-Warning $_ }
    exit 1
}
Write-Host "[gdgs-dg2a] PASS: GDExtension load, RD/Compositor callback, buffer round-trip, and reverse teardown"
exit 0
