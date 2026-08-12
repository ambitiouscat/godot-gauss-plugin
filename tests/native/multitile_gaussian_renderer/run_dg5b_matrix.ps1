<#
.SYNOPSIS
    DG-5B acceptance matrix, Windows family.

.DESCRIPTION
    Runs the fixed camera/view stress trace on every Windows row of the
    DG-2B Required matrix - editor, template_debug and template_release -
    and writes one machine-readable per-target report per row.

    The template binaries are built with disable_path_overrides=yes and
    refuse --path outright, so they can only run an exported product. Every
    row therefore runs the same dispatcher scene selected with --probe, so
    the three rows execute identically and their reports are comparable.

    A row that fails leaves its report on disk with decision FAIL. The
    matrix does not stop at the first failure: a partial matrix is worse
    evidence than a complete one with failures marked.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$GodotBinRoot,

    [Parameter(Mandatory = $true)]
    [string]$EditionRoot,

    [Parameter(Mandatory = $true)]
    [string]$FixtureRoot,

    [Parameter(Mandatory = $false)]
    [int]$DurationSeconds = 1800,

    # The Required matrix contract lists both `gaussian` and `complete` under
    # required_editions. The rows are identical; only the artifact differs.
    [Parameter(Mandatory = $false)]
    [ValidateSet("complete", "gaussian")]
    [string]$Edition = "complete",

    [Parameter(Mandatory = $false)]
    [string]$OutputRoot = "",

    [Parameter(Mandatory = $false)]
    [string]$PythonExecutable = "",

    [Parameter(Mandatory = $false)]
    [string]$WslDistribution = "Ubuntu-24.04"
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
if ([string]::IsNullOrWhiteSpace($OutputRoot)) {
    # Editions must not overwrite each other's rows, or the packet would report
    # whichever ran last as if it covered both.
    $OutputRoot = Join-Path $repoRoot "tests\.artifacts\dg5b-matrix\windows-$Edition"
}
$libraryName = "gdspatial_$Edition.dll"
$templateProject = Join-Path $repoRoot "tests\native\gaussian_runtime_smoke\project"
$addonsSource = Join-Path $repoRoot "addons"

$binRoot = (Resolve-Path $GodotBinRoot).Path
$editionBinary = (Resolve-Path $EditionRoot).Path
$fixtureRootResolved = (Resolve-Path $FixtureRoot).Path
$pageASource = Join-Path $fixtureRootResolved "14_13479_4529.ply"
if (-not (Test-Path -LiteralPath $pageASource -PathType Leaf)) {
    throw "Controlled Page A is missing: $pageASource"
}

$editorBinary = Join-Path $binRoot "godot.windows.editor.x86_64.mono.console.exe"
$templateDebugBinary = Join-Path $binRoot "godot.windows.template_debug.x86_64.mono.exe"
$templateReleaseBinary = Join-Path $binRoot "godot.windows.template_release.x86_64.mono.exe"
foreach ($required in @($editorBinary, $templateDebugBinary, $templateReleaseBinary)) {
    if (-not (Test-Path $required)) {
        throw "Required Godot binary missing: $required"
    }
}

Write-Host "[dg5b-matrix] repo       = $repoRoot"
Write-Host "[dg5b-matrix] godot bin  = $binRoot"
Write-Host "[dg5b-matrix] edition    = $editionBinary"
Write-Host "[dg5b-matrix] duration   = $DurationSeconds s per row"
Write-Host "[dg5b-matrix] edition id = $Edition ($libraryName)"
Write-Host "[dg5b-matrix] output     = $OutputRoot"

# --- staged project -------------------------------------------------------

$runProject = Join-Path $OutputRoot "project"
$exportRoot = Join-Path $OutputRoot "export"
if (Test-Path $OutputRoot) { Remove-Item -Recurse -Force $OutputRoot }
New-Item -ItemType Directory -Path $runProject -Force | Out-Null
New-Item -ItemType Directory -Path $exportRoot -Force | Out-Null

# Validate every one of the 39 non-redistributed files before staging the one
# real page that this change is allowed to render.  The 39-tile private LDG
# normalizer/streamer remains a downstream change and is not smuggled into this
# acceptance runner.
$fixtureValidationPath = Join-Path $OutputRoot "local-fixture-validation.json"
$validatorPath = Join-Path $PSScriptRoot "validate_local_fixtures.py"
$fingerprintPath = Join-Path $PSScriptRoot "fingerprint_addon_tree.py"
$pythonPath = ""
if (-not [string]::IsNullOrWhiteSpace($PythonExecutable)) {
    $pythonPath = (Resolve-Path -LiteralPath $PythonExecutable).Path
}
else {
    $pythonLauncher = Get-Command "python.exe" -ErrorAction SilentlyContinue
    if ($null -ne $pythonLauncher) {
        $pythonPath = $pythonLauncher.Source
    }
}
if (-not [string]::IsNullOrWhiteSpace($pythonPath)) {
    & $pythonPath $validatorPath `
        --fixture-root $fixtureRootResolved --output $fixtureValidationPath
}
else {
    # Keep WSL as a compatibility fallback for intentionally minimal Windows
    # hosts, but do not make the Windows matrix depend on a running distro.
    $validatorWsl = (
        & wsl.exe -d $WslDistribution -- wslpath -a (
            $validatorPath.Replace("\", "/")
        )
    ).Trim()
    $fixtureRootWsl = (
        & wsl.exe -d $WslDistribution -- wslpath -a (
            $fixtureRootResolved.Replace("\", "/")
        )
    ).Trim()
    $fixtureValidationWsl = (
        & wsl.exe -d $WslDistribution -- wslpath -a (
            $fixtureValidationPath.Replace("\", "/")
        )
    ).Trim()
    & wsl.exe -d $WslDistribution -- python3 $validatorWsl `
        --fixture-root $fixtureRootWsl --output $fixtureValidationWsl
}
if ($LASTEXITCODE -ne 0) {
    throw "DG-5B local Page A/39-tile fixture validation failed."
}
$fixtureValidation = Get-Content -LiteralPath $fixtureValidationPath -Raw |
    ConvertFrom-Json
if ([string]$fixtureValidation.result -ne "PASS") {
    throw "DG-5B local fixture validator did not publish PASS."
}

$addonTreeSha = ""
if (-not [string]::IsNullOrWhiteSpace($pythonPath)) {
    $fingerprintOutput = @(
        & $pythonPath $fingerprintPath --root $addonsSource
    )
    $fingerprintExit = $LASTEXITCODE
    if ($fingerprintOutput.Count -gt 0) {
        $addonTreeSha = [string]$fingerprintOutput[-1]
    }
}
else {
    $fingerprintWsl = (
        & wsl.exe -d $WslDistribution -- wslpath -a (
            $fingerprintPath.Replace("\", "/")
        )
    ).Trim()
    $addonsSourceWsl = (
        & wsl.exe -d $WslDistribution -- wslpath -a (
            $addonsSource.Replace("\", "/")
        )
    ).Trim()
    $fingerprintOutput = @(
        & wsl.exe -d $WslDistribution -- python3 $fingerprintWsl `
            --root $addonsSourceWsl
    )
    $fingerprintExit = $LASTEXITCODE
    if ($fingerprintOutput.Count -gt 0) {
        $addonTreeSha = [string]$fingerprintOutput[-1]
    }
}
$addonTreeSha = $addonTreeSha.Trim().ToLowerInvariant()
if (
    $fingerprintExit -ne 0 -or
    $addonTreeSha -notmatch "^[0-9a-f]{64}$"
) {
    throw "DG-5B addon source fingerprint failed."
}

Copy-Item -Path (Join-Path $templateProject "*") -Destination $runProject -Recurse -Force
New-Item -ItemType Directory -Path (Join-Path $runProject "addons") -Force | Out-Null
Copy-Item -Path (Join-Path $addonsSource "*") `
    -Destination (Join-Path $runProject "addons") -Recurse -Force
Copy-Item -Path $editionBinary `
    -Destination (Join-Path $runProject $libraryName) -Force
New-Item -ItemType Directory -Path (Join-Path $runProject "dg5b-fixtures") `
    -Force | Out-Null
Copy-Item -LiteralPath $pageASource `
    -Destination (Join-Path $runProject "dg5b-fixtures\page_a.ply") -Force
Copy-Item -LiteralPath (Join-Path $fixtureRootResolved "tileSet.json") `
    -Destination (Join-Path $runProject "dg5b-fixtures\tileSet.json") -Force
Copy-Item -LiteralPath (
    Join-Path $PSScriptRoot "fixtures\local-ldg-39-manifest.json"
) -Destination (
    Join-Path $runProject "dg5b-fixtures\local-ldg-39-manifest.json"
) -Force

# The checked-in manifest names the Complete Edition library. Point it at the
# Edition actually under test rather than renaming the artifact to match, so a
# Gaussian-Edition row is not staged under a file called complete.
$manifestFile = Join-Path $runProject "gdspatial.gdextension"
$manifestText = [System.IO.File]::ReadAllText($manifestFile)
$manifestText = $manifestText -replace 'res://gdspatial_[a-z0-9_]+\.dll', "res://$libraryName"
[System.IO.File]::WriteAllText($manifestFile, $manifestText, [System.Text.UTF8Encoding]::new($false))

# The exported product runs its main scene, so the dispatcher must be it.
$projectFile = Join-Path $runProject "project.godot"
$projectText = [System.IO.File]::ReadAllText($projectFile)
$projectText = $projectText -replace 'run/main_scene="[^"]*"', 'run/main_scene="res://matrix_main.tscn"'
[System.IO.File]::WriteAllText($projectFile, $projectText, [System.Text.UTF8Encoding]::new($false))

# A preset needs the full Godot 4 key set: omitting include_filter or
# exclude_filter aborts the export *after* packing, which reads as success
# until the artifact turns out to be missing.
function New-WindowsPreset {
    param([int]$Index, [string]$Name, [string]$ExportPath)
    $binForward = $binRoot -replace '\\', '/'
    return @"
[preset.$Index]

name="$Name"
platform="Windows Desktop"
runnable=true
advanced_options=false
dedicated_server=false
custom_features=""
export_filter="all_resources"
include_filter="dg5b-fixtures/*.ply,dg5b-fixtures/*.json"
exclude_filter=""
export_path="$ExportPath"
encryption_include_filters=""
encryption_exclude_filters=""
seed=0
encrypt_pck=false
encrypt_directory=false
script_export_mode=2

[preset.$Index.options]

custom_template/debug="$binForward/godot.windows.template_debug.x86_64.mono.exe"
custom_template/release="$binForward/godot.windows.template_release.x86_64.mono.exe"
debug/export_console_wrapper=0
binary_format/embed_pck=true
texture_format/s3tc_bptc=true
texture_format/etc2_astc=false
binary_format/architecture="x86_64"
application/modify_resources=false
dotnet/include_scripts_content=false
dotnet/include_debug_symbols=true
dotnet/embed_build_outputs=false

"@
}

$presetText = (New-WindowsPreset -Index 0 -Name "MatrixDebug" `
        -ExportPath "../export/template_debug/dg5b_debug.exe") +
    (New-WindowsPreset -Index 1 -Name "MatrixRelease" `
        -ExportPath "../export/template_release/dg5b_release.exe")
[System.IO.File]::WriteAllText(
    (Join-Path $runProject "export_presets.cfg"),
    $presetText.Replace("`r`n", "`n"),
    [System.Text.UTF8Encoding]::new($false))

Write-Host "[dg5b-matrix] importing project"
$import = Start-Process -FilePath $editorBinary `
    -ArgumentList @("--headless", "--path", $runProject, "--import") `
    -WindowStyle Hidden -Wait -PassThru `
    -RedirectStandardOutput (Join-Path $OutputRoot "import-output.log") `
    -RedirectStandardError (Join-Path $OutputRoot "import-error.log")
if ($import.ExitCode -ne 0) {
    throw "Project import failed with $($import.ExitCode)."
}

foreach ($target in @(
        @{ Name = "template_debug"; Preset = "MatrixDebug"; Flag = "--export-debug"; Out = "../export/template_debug/dg5b_debug.exe" },
        @{ Name = "template_release"; Preset = "MatrixRelease"; Flag = "--export-release"; Out = "../export/template_release/dg5b_release.exe" })) {
    New-Item -ItemType Directory -Path (Join-Path $exportRoot $target.Name) -Force | Out-Null
    Write-Host "[dg5b-matrix] exporting $($target.Name)"
    $export = Start-Process -FilePath $editorBinary `
        -ArgumentList @("--headless", "--path", $runProject, $target.Flag, $target.Preset, $target.Out) `
        -WindowStyle Hidden -Wait -PassThru `
        -RedirectStandardOutput (Join-Path $OutputRoot "export-$($target.Name)-output.log") `
        -RedirectStandardError (Join-Path $OutputRoot "export-$($target.Name)-error.log")
    if ($export.ExitCode -ne 0) {
        throw "Export for $($target.Name) failed with $($export.ExitCode)."
    }
    # The exported product loads the extension from beside itself.
    Copy-Item -Path $editionBinary `
        -Destination (Join-Path (Join-Path $exportRoot $target.Name) $libraryName) -Force
}

# --- rows -----------------------------------------------------------------

$rows = @(
    @{ Target = "editor"; GodotTag = "windows.editor.x86_64" },
    @{ Target = "template_debug"; GodotTag = "windows.debug.x86_64" },
    @{ Target = "template_release"; GodotTag = "windows.release.x86_64" }
)

function Invoke-Dg5bScenario {
    param(
        [string]$RowName,
        [string]$Executable,
        [string[]]$BaseArguments,
        [string]$Scenario,
        [string[]]$FixtureClasses,
        [string]$Probe,
        [string]$Marker,
        [string[]]$UserArguments = @()
    )
    Write-Host "[dg5b-matrix] scenario $RowName/$Scenario"
    $stdoutPath = Join-Path $OutputRoot "scenario-$RowName-$Scenario-output.log"
    $stderrPath = Join-Path $OutputRoot "scenario-$RowName-$Scenario-error.log"
    $scenarioArguments = $BaseArguments + @(
        "--quit-after", "3000",
        "--",
        "--probe=$Probe"
    ) + $UserArguments
    $process = Start-Process -FilePath $Executable `
        -ArgumentList $scenarioArguments `
        -WindowStyle Hidden -Wait -PassThru `
        -RedirectStandardOutput $stdoutPath `
        -RedirectStandardError $stderrPath
    $combined = @(
        Get-Content -LiteralPath $stdoutPath -Raw -ErrorAction SilentlyContinue
        Get-Content -LiteralPath $stderrPath -Raw -ErrorAction SilentlyContinue
    ) -join [Environment]::NewLine
    $reasons = @()
    if ($process.ExitCode -ne 0) {
        $reasons += "exit code $($process.ExitCode)"
    }
    $match = [regex]::Match(
        $combined,
        "(?m)^$([regex]::Escape($Marker))(\{.*\})\r?$"
    )
    $payload = $null
    if (-not $match.Success) {
        $reasons += "JSON PASS marker missing"
    }
    else {
        try {
            $payload = $match.Groups[1].Value | ConvertFrom-Json
        }
        catch {
            $reasons += "JSON PASS marker payload is invalid"
        }
    }
    if (-not $combined.Contains("Khronos Validation Layer Active")) {
        $reasons += "Khronos validation layer did not load"
    }
    if ($combined -notmatch "Vulkan [0-9]") {
        $reasons += "no Vulkan device banner in output"
    }
    if ($combined -match "VUID-") {
        $reasons += "Vulkan validation VUID"
    }
    if ($combined -match "(?m)^ERROR:.*VALIDATION") {
        $reasons += "Vulkan validation error"
    }
    if (
        $combined -match
            "(?m)^(?:SCRIPT )?ERROR:(?! Vulkan Debug Report:)"
    ) {
        $reasons += "Godot script/engine error"
    }
    if ($combined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
        $reasons += "runtime still live at exit"
    }
    $record = [ordered]@{
        schema_version = "gdspatial-dg5b-target-scenario-v1"
        scenario = $Scenario
        fixture_classes = $FixtureClasses
        probe = $Probe
        marker = $Marker
        decision = $(if ($reasons.Count -eq 0) { "PASS" } else { "FAIL" })
        failure_reasons = $reasons
        exit_code = $process.ExitCode
        stdout = [ordered]@{
            path = (Split-Path -Leaf $stdoutPath)
            bytes = (Get-Item -LiteralPath $stdoutPath).Length
            sha256 = (Get-FileHash -LiteralPath $stdoutPath -Algorithm SHA256).Hash.ToLowerInvariant()
        }
        stderr = [ordered]@{
            path = (Split-Path -Leaf $stderrPath)
            bytes = (Get-Item -LiteralPath $stderrPath).Length
            sha256 = (Get-FileHash -LiteralPath $stderrPath -Algorithm SHA256).Hash.ToLowerInvariant()
        }
        payload = $payload
    }
    $recordPath = Join-Path $OutputRoot "scenario-$RowName-$Scenario.json"
    [System.IO.File]::WriteAllText(
        $recordPath,
        ($record | ConvertTo-Json -Depth 100),
        [System.Text.UTF8Encoding]::new($false)
    )
    return [pscustomobject]$record
}

function New-SkippedDg5bScenario {
    param(
        [string]$Scenario,
        [string[]]$FixtureClasses,
        [string]$Probe,
        [string]$Reason
    )
    return [pscustomobject][ordered]@{
        schema_version = "gdspatial-dg5b-target-scenario-v1"
        scenario = $Scenario
        fixture_classes = $FixtureClasses
        probe = $Probe
        marker = "[gdspatial-gaussian-budget-boundary] PASS "
        decision = "FAIL"
        failure_reasons = @($Reason)
        exit_code = -1
        stdout = [ordered]@{ path = ""; bytes = 0; sha256 = "" }
        stderr = [ordered]@{ path = ""; bytes = 0; sha256 = "" }
        payload = $null
    }
}

$results = @()
foreach ($row in $rows) {
    $rowName = $row.Target
    if ($rowName -eq "editor") {
        $exe = $editorBinary
        $baseArguments = @(
            "--path", $runProject,
            "--audio-driver", "Dummy",
            "--gpu-validation",
            "--rendering-driver", "vulkan",
            "--rendering-method", "forward_plus",
            "res://matrix_main.tscn"
        )
    }
    else {
        $exe = Join-Path (Join-Path $exportRoot $rowName) `
            $(if ($rowName -eq "template_debug") { "dg5b_debug.exe" } else { "dg5b_release.exe" })
        # Deliberately NOT --headless. That flag selects the headless display
        # server, which brings up no Vulkan device at all: the row still runs
        # and still reports PASS, but on a dummy driver, with an empty GPU
        # adapter and zero GPU timings. That is false evidence for a matrix
        # whose driver profile is vulkan_forward_plus, so the template rows
        # launch exactly like the editor row.
        $baseArguments = @(
            "--audio-driver", "Dummy",
            "--gpu-validation",
            "--rendering-driver", "vulkan",
            "--rendering-method", "forward_plus"
        )
    }

    $scenarioRecords = @()
    $scenarioRecords += Invoke-Dg5bScenario `
        -RowName $rowName -Executable $exe -BaseArguments $baseArguments `
        -Scenario "projection_8k" `
        -FixtureClasses @("8k_and_ultrawide") `
        -Probe "paged_projection_safety_probe" `
        -Marker "[gdspatial-gaussian-paged-projection] PASS " `
        -UserArguments @(
            "--scenario=8k",
            "--size=7680x4320",
            "--output=user://dg5b-projection-8k.json"
        )
    $scenarioRecords += Invoke-Dg5bScenario `
        -RowName $rowName -Executable $exe -BaseArguments $baseArguments `
        -Scenario "projection_ultrawide" `
        -FixtureClasses @("8k_and_ultrawide") `
        -Probe "paged_projection_safety_probe" `
        -Marker "[gdspatial-gaussian-paged-projection] PASS " `
        -UserArguments @(
            "--scenario=ultrawide",
            "--size=11520x2160",
            "--output=user://dg5b-projection-ultrawide.json"
        )
    $scenarioRecords += Invoke-Dg5bScenario `
        -RowName $rowName -Executable $exe -BaseArguments $baseArguments `
        -Scenario "concurrent_two_world_two_view" `
        -FixtureClasses @("two_world_two_view") `
        -Probe "paged_concurrent_transition_probe" `
        -Marker "[gdspatial-gaussian-concurrent-transition] PASS "
    $scenarioRecords += Invoke-Dg5bScenario `
        -RowName $rowName -Executable $exe -BaseArguments $baseArguments `
        -Scenario "multiview" `
        -FixtureClasses @("two_world_two_view") `
        -Probe "paged_multiview_probe" `
        -Marker "[gdspatial-gaussian-multiview] PASS "
    $scenarioRecords += Invoke-Dg5bScenario `
        -RowName $rowName -Executable $exe -BaseArguments $baseArguments `
        -Scenario "delayed_completion" `
        -FixtureClasses @("delayed_completion") `
        -Probe "paged_replacement_delayed_probe" `
        -Marker "[gdspatial-gaussian-replacement-fallback] PASS "
    $scenarioRecords += Invoke-Dg5bScenario `
        -RowName $rowName -Executable $exe -BaseArguments $baseArguments `
        -Scenario "fragmentation" `
        -FixtureClasses @("fragmentation") `
        -Probe "paged_fragmentation_probe" `
        -Marker "[gdspatial-gaussian-paged-fragmentation] PASS "

    $budgetMeasureRecord = Invoke-Dg5bScenario `
        -RowName $rowName -Executable $exe -BaseArguments $baseArguments `
        -Scenario "budget_measure" `
        -FixtureClasses @("one_byte_budget_boundaries") `
        -Probe "paged_budget_boundary_measure_probe" `
        -Marker "[gdspatial-gaussian-budget-boundary] PASS "
    $scenarioRecords += $budgetMeasureRecord
    if (
        [string]$budgetMeasureRecord.decision -eq "PASS" -and
        $null -ne $budgetMeasureRecord.payload -and
        [long]$budgetMeasureRecord.payload.measured.required_device_peak -gt 0
    ) {
        $measured = $budgetMeasureRecord.payload.measured
        $budgetArguments = @(
            "--peak=$([long]$measured.required_device_peak)",
            "--reserve=$([long]$measured.required_transition_reserve)",
            "--resident=$([long]$measured.pool_resident_bytes)",
            "--staging=$([long]$measured.pool_staging_bytes)",
            "--quarantine=$([long]$measured.pool_quarantined_bytes)",
            "--workspace=$([long]$measured.pool_workspace_bytes)"
        )
        $scenarioRecords += Invoke-Dg5bScenario `
            -RowName $rowName -Executable $exe -BaseArguments $baseArguments `
            -Scenario "budget_exact" `
            -FixtureClasses @("one_byte_budget_boundaries") `
            -Probe "paged_budget_boundary_exact_probe" `
            -Marker "[gdspatial-gaussian-budget-boundary] PASS " `
            -UserArguments $budgetArguments
        $scenarioRecords += Invoke-Dg5bScenario `
            -RowName $rowName -Executable $exe -BaseArguments $baseArguments `
            -Scenario "budget_total_minus_one" `
            -FixtureClasses @("one_byte_budget_boundaries") `
            -Probe "paged_budget_boundary_total_minus_probe" `
            -Marker "[gdspatial-gaussian-budget-boundary] PASS " `
            -UserArguments $budgetArguments
        $scenarioRecords += Invoke-Dg5bScenario `
            -RowName $rowName -Executable $exe -BaseArguments $baseArguments `
            -Scenario "budget_reserve_minus_one" `
            -FixtureClasses @("one_byte_budget_boundaries") `
            -Probe "paged_budget_boundary_reserve_minus_probe" `
            -Marker "[gdspatial-gaussian-budget-boundary] PASS " `
            -UserArguments $budgetArguments
    }
    else {
        foreach ($dependent in @(
                @{ Id = "budget_exact"; Probe = "paged_budget_boundary_exact_probe" },
                @{ Id = "budget_total_minus_one"; Probe = "paged_budget_boundary_total_minus_probe" },
                @{ Id = "budget_reserve_minus_one"; Probe = "paged_budget_boundary_reserve_minus_probe" })) {
            $scenarioRecords += New-SkippedDg5bScenario `
                -Scenario $dependent.Id `
                -FixtureClasses @("one_byte_budget_boundaries") `
                -Probe $dependent.Probe `
                -Reason "budget measure phase did not yield a usable boundary"
        }
    }
    $scenarioRecords += Invoke-Dg5bScenario `
        -RowName $rowName -Executable $exe -BaseArguments $baseArguments `
        -Scenario "device_rebuild" `
        -FixtureClasses @("device_loss_or_stable_unsupported") `
        -Probe "paged_device_failure_rebuild_probe" `
        -Marker "[gdspatial-gaussian-device-failure] PASS "
    $scenarioRecords += Invoke-Dg5bScenario `
        -RowName $rowName -Executable $exe -BaseArguments $baseArguments `
        -Scenario "device_stable_unsupported" `
        -FixtureClasses @("device_loss_or_stable_unsupported") `
        -Probe "paged_device_failure_fatal_probe" `
        -Marker "[gdspatial-gaussian-device-failure] PASS "

    $requiredScenarios = @(
        "projection_8k",
        "projection_ultrawide",
        "concurrent_two_world_two_view",
        "multiview",
        "delayed_completion",
        "fragmentation",
        "budget_measure",
        "budget_exact",
        "budget_total_minus_one",
        "budget_reserve_minus_one",
        "device_rebuild",
        "device_stable_unsupported"
    )
    $scenarioMap = [ordered]@{}
    $coveredFixtureClasses = @()
    $scenarioSuiteReasons = @()
    foreach ($record in $scenarioRecords) {
        if ($scenarioMap.Contains($record.scenario)) {
            $scenarioSuiteReasons += "duplicate scenario: $($record.scenario)"
            continue
        }
        $scenarioMap[$record.scenario] = $record
        $coveredFixtureClasses += @($record.fixture_classes)
        if ([string]$record.decision -ne "PASS") {
            $scenarioSuiteReasons += "scenario failed: $($record.scenario)"
        }
    }
    foreach ($requiredScenario in $requiredScenarios) {
        if (-not $scenarioMap.Contains($requiredScenario)) {
            $scenarioSuiteReasons += "required scenario missing: $requiredScenario"
        }
    }
    $coveredFixtureClasses = @($coveredFixtureClasses | Sort-Object -Unique)
    $scenarioSuite = [ordered]@{
        schema_version = "gdspatial-dg5b-target-scenario-suite-v1"
        family = "windows_x86_64"
        target = $rowName
        edition = $Edition
        decision = $(if ($scenarioSuiteReasons.Count -eq 0) { "PASS" } else { "FAIL" })
        failure_reasons = $scenarioSuiteReasons
        local_fixture_validation = [ordered]@{
            result = $fixtureValidation.result
            baseline_sha256 = $fixtureValidation.baseline_sha256
            fixture_identity_sha256 = $fixtureValidation.fixture_identity_sha256
            tileset_sha256 = $fixtureValidation.tileset.sha256
            content_files = $fixtureValidation.totals.content_files
            source_bytes = $fixtureValidation.totals.source_bytes
            point_count = $fixtureValidation.totals.point_count
            page_a = $fixtureValidation.page_a_binding
            streaming_or_normalization_claim = $fixtureValidation.streaming_or_normalization_claim
            report_path = (Split-Path -Leaf $fixtureValidationPath)
            report_bytes = (Get-Item -LiteralPath $fixtureValidationPath).Length
            report_sha256 = (Get-FileHash -LiteralPath $fixtureValidationPath -Algorithm SHA256).Hash.ToLowerInvariant()
        }
        covered_fixture_classes = $coveredFixtureClasses
        required_scenarios = $requiredScenarios
        scenarios = $scenarioMap
    }
    $scenarioSuitePath = Join-Path $OutputRoot "scenario-suite-windows-$rowName.json"
    [System.IO.File]::WriteAllText(
        $scenarioSuitePath,
        ($scenarioSuite | ConvertTo-Json -Depth 100),
        [System.Text.UTF8Encoding]::new($false)
    )

    Write-Host "[dg5b-matrix] running row $rowName for $DurationSeconds s"
    $stdout = Join-Path $OutputRoot "row-$rowName-output.log"
    $stderr = Join-Path $OutputRoot "row-$rowName-error.log"
    $arguments = $baseArguments + @(
        "--",
        "--probe=paged_stress_probe",
        "--duration=$DurationSeconds",
        "--row=windows-$rowName",
        "--page-a=res://dg5b-fixtures/page_a.ply"
    )
    $started = Get-Date
    $process = Start-Process -FilePath $exe -ArgumentList $arguments `
        -WindowStyle Hidden -Wait -PassThru `
        -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    $elapsed = ((Get-Date) - $started).TotalSeconds

    $combined = @(
        Get-Content -LiteralPath $stdout -Raw -ErrorAction SilentlyContinue
        Get-Content -LiteralPath $stderr -Raw -ErrorAction SilentlyContinue
    ) -join [Environment]::NewLine

    $decision = "FAIL"
    $reasons = @()
    $report = $null

    if ([string]$scenarioSuite.decision -ne "PASS") {
        $reasons += "per-target scenario suite did not pass"
    }
    if ($process.ExitCode -ne 0) { $reasons += "exit code $($process.ExitCode)" }
    $match = [regex]::Match($combined, "(?m)^\[gdspatial-gaussian-stress\] PASS (\{.*\})\r?$")
    if (-not $match.Success) {
        $reasons += "no PASS marker"
    }
    else {
        $report = $match.Groups[1].Value | ConvertFrom-Json
        if ([int]$report.stale_ready_events -ne 0) { $reasons += "stale ready events" }
        if ([int]$report.early_offset_reuse -ne 0) { $reasons += "early offset reuse" }
        if ([int]$report.fragmentation_threshold_breaches -ne 0) { $reasons += "fragmentation breaches" }
        if ([int]$report.budget_rejections -ne 0) { $reasons += "budget rejections" }
        if ([int]$report.fragmented_rejections -ne 0) { $reasons += "fragmentation rejections" }
        if ([int]$report.cap_exceedances -ne 0) { $reasons += "configured cap exceedances" }
        if ([bool]$report.live_page_count_monotonic_after_warmup) { $reasons += "live page count grew monotonically" }
        if ([bool]$report.live_rid_count_monotonic_after_warmup) { $reasons += "live RID count grew monotonically" }
        if ([int]$report.one_byte_reconciliation.failures -ne 0) { $reasons += "reconciliation failures" }
        if (-not [bool]$report.terminal.terminal_zero) { $reasons += "terminal not zero" }
        if (-not [bool]$report.delayed_completions_configured) {
            $reasons += "delayed completions were not configured"
        }
        if ([int]$report.retirement_delay_frames -le 0) {
            $reasons += "retirement completion delay was not positive"
        }
        if ([int]$report.teardown_transition_drain_steps -le 0) {
            $reasons += "post-switch teardown drain was not exercised"
        }
        $delayedProofObserved = $report.teardown_held_proof_observed
        if (
            $report.PSObject.Properties.Name -contains
                "delayed_retirement_proof_observed"
        ) {
            $delayedProofObserved =
                $report.delayed_retirement_proof_observed
        }
        if (-not [bool]$delayedProofObserved) {
            $reasons += "delayed retirement proof was not observed"
        }
        $generatedFixtures = @(
            $report.fixtures |
                Where-Object { [string]$_.kind -eq "generated_small" }
        )
        $pageAFixtures = @(
            $report.fixtures |
                Where-Object { [string]$_.kind -eq "local_page_a" }
        )
        if ($generatedFixtures.Count -eq 0) {
            $reasons += "generated-small stress fixture is missing"
        }
        if ($pageAFixtures.Count -ne 1) {
            $reasons += "digest-bound Page A stress fixture is missing"
        }
        elseif (
            [string]$pageAFixtures[0].sha256 -ne
                [string]$fixtureValidation.page_a_binding.sha256 -or
            [long]$pageAFixtures[0].bytes -ne
                [long]$fixtureValidation.page_a_binding.bytes -or
            [long]$pageAFixtures[0].point_count -ne
                [long]$fixtureValidation.page_a_binding.point_count
        ) {
            $reasons += "Page A stress fixture differs from local validation"
        }
        # A row that never obtained a real Vulkan device is not evidence for a
        # vulkan_forward_plus profile, however clean its counters look. This
        # check exists because the template rows once passed on the dummy
        # driver with an empty adapter and zero GPU timings.
        if ([string]::IsNullOrWhiteSpace([string]$report.target.gpu_adapter)) {
            $reasons += "no GPU adapter reported (dummy rendering driver?)"
        }
        if ([string]::IsNullOrWhiteSpace([string]$report.target.gpu_api_version)) {
            $reasons += "no GPU API version reported"
        }
        if ([string]$report.target.rendering_method -ne "forward_plus") {
            $reasons += "rendering method was '$($report.target.rendering_method)', not forward_plus"
        }
        if ([string]$report.edition_composition.edition -ne $Edition) {
            $reasons += "runtime Edition composition differs from requested Edition"
        }
        if (-not [bool]$report.edition_composition.has_gaussian) {
            $reasons += "runtime Edition has no Gaussian feature"
        }
        $expectedMesh = $Edition -eq "complete"
        if ([bool]$report.edition_composition.has_mesh_3d_tiles -ne $expectedMesh) {
            $reasons += "runtime Edition Mesh feature set is incorrect"
        }
        if (-not [bool]$report.edition_composition.bootstrap_running) {
            $reasons += "runtime Edition bootstrap is not running"
        }
        if ([int]$report.edition_composition.cesium_process_owner_count -ne 1) {
            $reasons += "runtime Edition does not have exactly one Cesium owner"
        }
        if (
            [string]$report.gaussian_runtime_singleton.name -ne
                "GDSpatialGaussianRuntimeInternal" -or
            -not [bool]$report.gaussian_runtime_singleton.present
        ) {
            $reasons += "runtime Edition has no Gaussian arena singleton"
        }
    }
    if (-not ($combined -match "Vulkan [0-9]")) {
        $reasons += "no Vulkan device banner in output"
    }
    # The Required matrix names VK_LAYER_KHRONOS_validation, and 6.1 requires the
    # trace to run under it. Asserting the layer actually loaded matters as much
    # as enabling it: Godot proceeds silently when the layer is absent
    # (rendering_context_driver_vulkan.cpp returns an empty layer list), so
    # --gpu-validation on a machine without the SDK is a no-op that still
    # reports zero diagnostics. The layer announces itself on startup.
    if (-not $combined.Contains("Khronos Validation Layer Active")) {
        $reasons += "Khronos validation layer did not load"
    }
    # Only real violations fail. "Vulkan Debug Report:" is the legacy
    # debug_report channel that carries ordinary loader chatter - hundreds of
    # benign lines about manifest discovery - and failing on it is why
    # validation could never be switched on here at all.
    if ($combined -match "VUID-") {
        $reasons += "vulkan validation violation (VUID)"
    }
    if ($combined -match "(?m)^ERROR:.*VALIDATION") {
        $reasons += "vulkan validation error"
    }
    if (
        $combined -match
            "(?m)^(?:SCRIPT )?ERROR:(?! Vulkan Debug Report:)"
    ) {
        $reasons += "Godot script/engine error"
    }
    if ($combined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
        $reasons += "runtime still live at exit"
    }
    if (
        $null -ne $report -and
        [double]$report.elapsed_seconds + 0.001 -lt
            [double]$DurationSeconds
    ) {
        $reasons += "actual trace was shorter than requested"
    }
    if ($reasons.Count -eq 0) { $decision = "PASS" }

    $validationActive = $combined.Contains(
        "Khronos Validation Layer Active"
    )
    $validationViolationCount = (
        [regex]::Matches($combined, "VUID-").Count +
        [regex]::Matches(
            $combined,
            "(?m)^ERROR:.*VALIDATION"
        ).Count
    )
    $rowReport = [ordered]@{
        schema           = "gdspatial-gaussian-dg5b-matrix-row-v1"
        family           = "windows_x86_64"
        target           = $rowName
        godot_tag        = $row.GodotTag
        edition          = $Edition
        driver_profile   = "vulkan_forward_plus"
        decision         = $decision
        failure_reasons  = $reasons
        exit_code        = $process.ExitCode
        wall_clock_secs  = [math]::Round($elapsed, 1)
        requested_secs   = $DurationSeconds
        actual_trace_secs = $(
            if ($null -eq $report) {
                $null
            }
            else {
                [double]$report.elapsed_seconds
            }
        )
        extension_sha256 = (Get-FileHash -LiteralPath $editionBinary -Algorithm SHA256).Hash.ToLowerInvariant()
        addon_tree_sha256 = $addonTreeSha
        validation_layer = [ordered]@{
            required = "VK_LAYER_KHRONOS_validation"
            active = $validationActive
            violation_count = $validationViolationCount
        }
        raw_trace = [ordered]@{
            stdout = [ordered]@{
                path = (Split-Path -Leaf $stdout)
                bytes = (Get-Item -LiteralPath $stdout).Length
                sha256 = (Get-FileHash -LiteralPath $stdout -Algorithm SHA256).Hash.ToLowerInvariant()
            }
            stderr = [ordered]@{
                path = (Split-Path -Leaf $stderr)
                bytes = (Get-Item -LiteralPath $stderr).Length
                sha256 = (Get-FileHash -LiteralPath $stderr -Algorithm SHA256).Hash.ToLowerInvariant()
            }
        }
        scenario_suite_sha256 = (Get-FileHash -LiteralPath $scenarioSuitePath -Algorithm SHA256).Hash.ToLowerInvariant()
        scenario_suite_artifact = [ordered]@{
            path = (Split-Path -Leaf $scenarioSuitePath)
            bytes = (Get-Item -LiteralPath $scenarioSuitePath).Length
            sha256 = (Get-FileHash -LiteralPath $scenarioSuitePath -Algorithm SHA256).Hash.ToLowerInvariant()
        }
        scenario_suite   = $scenarioSuite
        report           = $report
    }
    $rowPath = Join-Path $OutputRoot "dg5b-row-windows-$rowName.json"
    [System.IO.File]::WriteAllText($rowPath,
        ($rowReport | ConvertTo-Json -Depth 100),
        [System.Text.UTF8Encoding]::new($false))
    Write-Host "[dg5b-matrix] row $rowName -> $decision ($rowPath)"
    $results += $rowReport
}

$passed = @($results | Where-Object { $_.decision -eq "PASS" }).Count
$summary = [ordered]@{
    schema        = "gdspatial-gaussian-dg5b-matrix-family-v1"
    family        = "windows_x86_64"
    edition       = $Edition
    rows_total    = $results.Count
    rows_passed   = $passed
    family_passed = ($passed -eq $results.Count)
    rows          = $results
}
$summaryPath = Join-Path $OutputRoot "dg5b-matrix-windows.json"
[System.IO.File]::WriteAllText($summaryPath,
    ($summary | ConvertTo-Json -Depth 100),
    [System.Text.UTF8Encoding]::new($false))

Write-Host "[gdspatial-gaussian-dg5b-matrix] windows_x86_64 $passed/$($results.Count) summary=$summaryPath"
if ($passed -ne $results.Count) {
    throw "Windows DG-5B matrix incomplete: $passed of $($results.Count) rows passed."
}
