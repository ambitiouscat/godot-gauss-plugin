param(
    [string]$GodotExecutable = "",
    [string]$SourcePath = "",
    [string[]]$Scenarios = @(
        "normal",
        "exhaustion",
        "extreme_covariance",
        "near_plane",
        "8k",
        "ultrawide",
        "resize_recreate",
        "multiple_viewports"
    )
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$artifactRoot = Join-Path $repoRoot "tests\.artifacts\gpu-safety"
$fixtureRoot = Join-Path $repoRoot "tests\.artifacts\gpu-fixtures"
New-Item -ItemType Directory -Force -Path $artifactRoot, $fixtureRoot | Out-Null

if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    if (-not [string]::IsNullOrWhiteSpace($env:GDGS_GODOT)) {
        $GodotExecutable = $env:GDGS_GODOT
    } else {
        $workspaceRoot = Split-Path $repoRoot -Parent
        $GodotExecutable = @(
            (Join-Path $workspaceRoot "godot_work\bin\godot.windows.editor.x86_64.mono.console.exe"),
            (Join-Path $workspaceRoot "godot_work\bin\godot.windows.editor.x86_64.console.exe")
        ) | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
    }
}
if ([string]::IsNullOrWhiteSpace($GodotExecutable) -or -not (Test-Path -LiteralPath $GodotExecutable -PathType Leaf)) {
    throw "Godot executable not found: $GodotExecutable"
}
if ([string]::IsNullOrWhiteSpace($SourcePath) -and -not [string]::IsNullOrWhiteSpace($env:GDGS_GPU_SOURCE)) {
    $SourcePath = $env:GDGS_GPU_SOURCE
}
if ([string]::IsNullOrWhiteSpace($SourcePath)) {
    throw "GPU fixture source is required. Pass -SourcePath or set GDGS_GPU_SOURCE."
}
if (-not (Test-Path -LiteralPath $SourcePath -PathType Leaf)) {
    throw "GPU fixture source not found: $SourcePath"
}

$vulkanInfo = Get-Command vulkaninfo.exe -ErrorAction SilentlyContinue
if ($null -eq $vulkanInfo) {
    throw "vulkaninfo.exe is required to prove that VK_LAYER_KHRONOS_validation is installed. Install the Vulkan SDK before running the GPU-SAFETY gate."
}
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
$vulkanSummaryLines = @(& $vulkanInfo.Source --summary 2>&1 | ForEach-Object { "$_" })
$vulkanInfoExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
if ($vulkanInfoExit -ne 0) {
    throw "vulkaninfo.exe --summary failed with exit code $vulkanInfoExit."
}
$validationLayer = "VK_LAYER_KHRONOS_validation"
if (($vulkanSummaryLines -join [Environment]::NewLine) -notmatch [regex]::Escape($validationLayer)) {
    throw "$validationLayer is not available. A Vulkan render without the validation layer is diagnostic evidence, not a passing GPU-SAFETY validation run."
}

$importStdout = Join-Path $artifactRoot "forward-plus-import.stdout.log"
$importStderr = Join-Path $artifactRoot "forward-plus-import.stderr.log"
$previousErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $GodotExecutable `
    --path $repoRoot `
    --editor `
    --import `
    --rendering-driver vulkan `
    --rendering-method forward_plus `
    --quit-after 3 `
    1> $importStdout 2> $importStderr
$importExit = $LASTEXITCODE
$ErrorActionPreference = $previousErrorAction
if ($importExit -ne 0) {
    throw "Forward+ shader import failed with exit code $importExit. See $importStdout and $importStderr"
}

$stagedSource = Join-Path $fixtureRoot "real_source.ply"
if (Test-Path -LiteralPath $stagedSource) {
    Remove-Item -LiteralPath $stagedSource -Force
}
try {
    New-Item -ItemType HardLink -Path $stagedSource -Target (Resolve-Path $SourcePath).Path | Out-Null
} catch {
    Copy-Item -LiteralPath $SourcePath -Destination $stagedSource -Force
}

$sizes = @{
    normal = "1920x1080"
    exhaustion = "1920x1080"
    extreme_covariance = "1920x1080"
    near_plane = "1920x1080"
    "8k" = "7680x4320"
    ultrawide = "11520x2160"
    resize_recreate = "3840x2160"
    multiple_viewports = "1920x1080"
}
$summary = [ordered]@{
    schema = "gdgs-gpu-safety-matrix-v1"
    captured_at = (Get-Date).ToUniversalTime().ToString("o")
    godot_executable = (Resolve-Path $GodotExecutable).Path
    validation_layer = $validationLayer
    source = [ordered]@{
        path = (Resolve-Path $SourcePath).Path
        bytes = (Get-Item -LiteralPath $SourcePath).Length
        sha256 = (Get-FileHash -LiteralPath $SourcePath -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    scenarios = [ordered]@{}
    ok = $true
}

foreach ($scenario in $Scenarios) {
    if (-not $sizes.ContainsKey($scenario)) {
        throw "Unknown GPU-SAFETY scenario: $scenario"
    }
    $jsonPath = Join-Path $artifactRoot "$scenario.json"
    $stdoutPath = Join-Path $artifactRoot "$scenario.stdout.log"
    $stderrPath = Join-Path $artifactRoot "$scenario.stderr.log"
    Remove-Item -LiteralPath $jsonPath, $stdoutPath, $stderrPath -Force -ErrorAction SilentlyContinue

    $arguments = @(
        "--path", $repoRoot,
        "--rendering-driver", "vulkan",
        "--rendering-method", "forward_plus",
        "--gpu-validation",
        "--resolution", "640x360",
        "--script", "res://tests/gpu/gpu_safety_probe.gd",
        "--",
        "--scenario=$scenario",
        "--size=$($sizes[$scenario])",
        "--source=res://tests/.artifacts/gpu-fixtures/real_source.ply",
        "--output=$jsonPath"
    )
    if ($scenario -eq "multiple_viewports") {
        $arguments += "--secondary_size=1280x720"
    }

    Write-Host "[gdgs-gpu] Running $scenario ($($sizes[$scenario]))"
    $previousErrorAction = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & $GodotExecutable @arguments 1> $stdoutPath 2> $stderrPath
    $processExit = $LASTEXITCODE
    $ErrorActionPreference = $previousErrorAction
    $combinedLog = @(
        (Get-Content -LiteralPath $stdoutPath -Raw -ErrorAction SilentlyContinue),
        (Get-Content -LiteralPath $stderrPath -Raw -ErrorAction SilentlyContinue)
    ) -join "`n"
    $validationMatches = @($combinedLog -split "`r?`n" | Where-Object {
        $_ -match "VUID-" -or
        $_ -match "(?i)validation.*(error|out.of.bounds|uninitialized|use.after.free)" -or
        $_ -match "(?i)(out.of.bounds|uninitialized.access|use.after.free).*validation"
    })
    $scriptErrors = @($combinedLog -split "`r?`n" | Where-Object {
        $_ -match "^SCRIPT ERROR:" -or $_ -match "^ERROR:"
    })
    $report = $null
    if (Test-Path -LiteralPath $jsonPath -PathType Leaf) {
        $report = Get-Content -LiteralPath $jsonPath -Raw | ConvertFrom-Json
    }
    $passed = $processExit -eq 0 -and $null -ne $report -and $report.ok -and $validationMatches.Count -eq 0 -and $scriptErrors.Count -eq 0
    $summary.scenarios[$scenario] = [ordered]@{
        ok = $passed
        process_exit = $processExit
        validation_error_count = $validationMatches.Count
        script_error_count = $scriptErrors.Count
        result_path = $jsonPath
        stdout_path = $stdoutPath
        stderr_path = $stderrPath
    }
    if (-not $passed) {
        $summary.ok = $false
        Write-Warning "Scenario failed: $scenario"
        $validationMatches | Select-Object -First 20 | ForEach-Object { Write-Warning $_ }
        $scriptErrors | Select-Object -First 20 | ForEach-Object { Write-Warning $_ }
    }
    Start-Sleep -Milliseconds 750
}

$summaryPath = Join-Path $artifactRoot "matrix-summary.json"
$summary | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $summaryPath -Encoding UTF8
Write-Host "[gdgs-gpu] Summary: $summaryPath"
if (-not $summary.ok) {
    exit 1
}
exit 0
