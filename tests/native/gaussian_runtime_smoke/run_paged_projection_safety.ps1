param(
    [Parameter(Mandatory = $true)]
    [string]$GodotExecutable,

    [Parameter(Mandatory = $true)]
    [string]$ExtensionBinary,

    [string[]]$Scenarios = @(
        "bin_counts",
        "extreme_covariance",
        "near_plane",
        "8k",
        "ultrawide"
    )
)

$ErrorActionPreference = "Stop"

$testRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$repositoryRoot = Resolve-Path (Join-Path $testRoot "..\..\..")
$templateProject = Join-Path $testRoot "project"
$artifactRoot = Join-Path (
    $repositoryRoot
) "tests\.artifacts\paged-projection-safety"
$runProject = Join-Path $artifactRoot "project"

if (Test-Path -LiteralPath $artifactRoot) {
    Remove-Item -LiteralPath $artifactRoot -Recurse -Force
}
New-Item -ItemType Directory -Path $runProject -Force | Out-Null
Copy-Item `
    -Path (Join-Path $templateProject "*") `
    -Destination $runProject `
    -Recurse `
    -Force
New-Item `
    -ItemType Directory `
    -Path (Join-Path $runProject "addons") `
    -Force | Out-Null
Copy-Item `
    -LiteralPath (Join-Path $repositoryRoot "addons\gdgs") `
    -Destination (Join-Path $runProject "addons") `
    -Recurse `
    -Force
Copy-Item `
    -LiteralPath (Resolve-Path $ExtensionBinary) `
    -Destination (Join-Path $runProject "gdspatial_complete.dll") `
    -Force

$vulkanInfo = Get-Command vulkaninfo.exe -ErrorAction SilentlyContinue
if ($null -eq $vulkanInfo) {
    throw "vulkaninfo.exe is required for the paged projection safety gate."
}
$vulkanSummary = @(
    & $vulkanInfo.Source --summary 2>&1 |
        ForEach-Object { "$_" }
) -join [Environment]::NewLine
if (
    $LASTEXITCODE -ne 0 -or
    $vulkanSummary -notmatch "VK_LAYER_KHRONOS_validation"
) {
    throw "VK_LAYER_KHRONOS_validation is unavailable."
}

$importOutputPath = Join-Path $artifactRoot "godot-import-output.log"
$importErrorPath = Join-Path $artifactRoot "godot-import-error.log"
$importProcess = $null
foreach ($attempt in 1..2) {
    $importProcess = Start-Process `
        -FilePath (Resolve-Path $GodotExecutable) `
        -ArgumentList @(
            "--path", $runProject,
            "--editor",
            "--headless",
            "--quit"
        ) `
        -NoNewWindow `
        -Wait `
        -PassThru `
        -RedirectStandardOutput $importOutputPath `
        -RedirectStandardError $importErrorPath
    if ($importProcess.ExitCode -eq 0) {
        break
    }
    if ($attempt -eq 1) {
        Start-Sleep -Milliseconds 250
    }
}
if ($importProcess.ExitCode -ne 0) {
    throw "Paged projection project import failed."
}

$sizes = @{
    bin_counts = "1920x1080"
    extreme_covariance = "1920x1080"
    near_plane = "1920x1080"
    "8k" = "7680x4320"
    ultrawide = "11520x2160"
}
$summary = [ordered]@{
    schema = "gdspatial-dg5b-paged-projection-safety-matrix-v1"
    captured_at = (Get-Date).ToUniversalTime().ToString("o")
    validation_layer = "VK_LAYER_KHRONOS_validation"
    scenarios = [ordered]@{}
    ok = $true
}

foreach ($scenario in $Scenarios) {
    if (-not $sizes.ContainsKey($scenario)) {
        throw "Unknown paged projection scenario: $scenario"
    }
    $resultPath = Join-Path $artifactRoot "$scenario.json"
    $outputPath = Join-Path $artifactRoot "$scenario.stdout.log"
    $errorPath = Join-Path $artifactRoot "$scenario.stderr.log"
    $arguments = @(
        "--path", $runProject,
        "--audio-driver", "Dummy",
        "--rendering-driver", "vulkan",
        "--rendering-method", "forward_plus",
        "--gpu-validation",
        "--resolution", "640x360",
        "res://paged_projection_safety_probe.tscn",
        "--quit-after", "1000",
        "--",
        "--scenario=$scenario",
        "--size=$($sizes[$scenario])",
        "--output=$resultPath"
    )
    Write-Host (
        "[gdspatial-paged-projection] Running {0} ({1})" -f
        $scenario,
        $sizes[$scenario]
    )
    $env:VK_INSTANCE_LAYERS = "VK_LAYER_KHRONOS_validation"
    $env:VK_LOADER_DEBUG = "layer"
    try {
        $process = Start-Process `
            -FilePath (Resolve-Path $GodotExecutable) `
            -ArgumentList $arguments `
            -WindowStyle Hidden `
            -Wait `
            -PassThru `
            -RedirectStandardOutput $outputPath `
            -RedirectStandardError $errorPath
    }
    finally {
        Remove-Item Env:VK_INSTANCE_LAYERS -ErrorAction SilentlyContinue
        Remove-Item Env:VK_LOADER_DEBUG -ErrorAction SilentlyContinue
    }
    $combined = @(
        Get-Content `
            -LiteralPath $outputPath `
            -Raw `
            -ErrorAction SilentlyContinue
        Get-Content `
            -LiteralPath $errorPath `
            -Raw `
            -ErrorAction SilentlyContinue
    ) -join [Environment]::NewLine
    $validationDiagnostics = @(
        $combined -split "`r?`n" |
            Where-Object {
                $_ -match "VUID-" -or
                $_ -match (
                    "(?i)validation.*" +
                    "(error|out.of.bounds|uninitialized|use.after.free)"
                ) -or
                $_ -match (
                    "(?i)(out.of.bounds|uninitialized.access|" +
                    "use.after.free).*validation"
                )
            }
    )
    $scriptErrors = @(
        $combined -split "`r?`n" |
            Where-Object {
                $_ -match "^SCRIPT ERROR:" -or
                $_ -match "^ERROR:"
            }
    )
    $layerReferences = (
        [regex]::Matches(
            $combined,
            "VK_LAYER_KHRONOS_validation"
        )
    ).Count
    $report = $null
    if (Test-Path -LiteralPath $resultPath -PathType Leaf) {
        $report = (
            Get-Content -LiteralPath $resultPath -Raw |
                ConvertFrom-Json
        )
    }
    $passed = (
        $process.ExitCode -eq 0 -and
        $null -ne $report -and
        $report.ok -and
        $layerReferences -gt 0 -and
        $validationDiagnostics.Count -eq 0 -and
        $scriptErrors.Count -eq 0
    )
    $summary.scenarios[$scenario] = [ordered]@{
        ok = $passed
        process_exit = $process.ExitCode
        layer_references = $layerReferences
        validation_error_count = $validationDiagnostics.Count
        script_error_count = $scriptErrors.Count
        result_path = $resultPath
        stdout_path = $outputPath
        stderr_path = $errorPath
    }
    if (-not $passed) {
        $summary.ok = $false
        Write-Warning "Paged projection scenario failed: $scenario"
        $validationDiagnostics |
            Select-Object -First 20 |
            ForEach-Object { Write-Warning $_ }
        $scriptErrors |
            Select-Object -First 20 |
            ForEach-Object { Write-Warning $_ }
    }
}

$summaryPath = Join-Path $artifactRoot "matrix-summary.json"
$summary |
    ConvertTo-Json -Depth 12 |
    Set-Content -LiteralPath $summaryPath -Encoding UTF8
Write-Host (
    "[gdspatial-paged-projection] Summary: {0}" -f
    $summaryPath
)
if (-not $summary.ok) {
    exit 1
}
exit 0
