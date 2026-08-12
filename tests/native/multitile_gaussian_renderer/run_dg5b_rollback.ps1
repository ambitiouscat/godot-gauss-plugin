<#
.SYNOPSIS
    DG-5B production rollback verification (Task 6.6).

.DESCRIPTION
    Rollback is a stopped-process operation by contract: Godot exits, the
    complete Edition addon, manifest and native artifact are replaced, and a
    fresh process starts. The arena and Gaussian factory are never hot-removed
    from a loaded GDExtension.

    This runs three sequences against the same project directory:

      1. current  -> observe exactly one bootstrap/Core/Cesium/Gaussian set
      2. rollback -> stop, replace all four artifacts, restart on previous
      3. forward  -> stop, replace again, restart on current

    Each step asserts the artifact revision actually changed, so a rollback
    that silently kept the old binary cannot pass. Every Godot invocation is
    its own process; there is no in-process swap anywhere in the sequence,
    which is what "no hot removal" means operationally.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$GodotBinRoot,
    [Parameter(Mandatory = $true)][string]$PreviousEdition,
    [Parameter(Mandatory = $true)][string]$CurrentEdition,
    [Parameter(Mandatory = $false)][string]$OutputRoot = ""
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
if ([string]::IsNullOrWhiteSpace($OutputRoot)) {
    $OutputRoot = Join-Path $repoRoot "tests\.artifacts\dg5b-rollback\run"
}
$templateProject = Join-Path $repoRoot "tests\native\gaussian_runtime_smoke\project"
$addonsSource = Join-Path $repoRoot "addons"
$fingerprintScript = Join-Path $PSScriptRoot "fingerprint_addon_tree.py"
$editorBinary = Join-Path (Resolve-Path $GodotBinRoot).Path "godot.windows.editor.x86_64.mono.console.exe"

$previous = (Resolve-Path $PreviousEdition).Path
$current = (Resolve-Path $CurrentEdition).Path
$previousHash = (Get-FileHash -LiteralPath $previous -Algorithm SHA256).Hash.ToLowerInvariant()
$currentHash = (Get-FileHash -LiteralPath $current -Algorithm SHA256).Hash.ToLowerInvariant()
if ($previousHash -eq $currentHash) {
    throw "Rollback needs two distinct Edition artifacts; both hashes are $previousHash."
}

if (Test-Path $OutputRoot) { Remove-Item -Recurse -Force $OutputRoot }
$runProject = Join-Path $OutputRoot "project"
New-Item -ItemType Directory -Path $runProject -Force | Out-Null
Copy-Item -Path (Join-Path $templateProject "*") -Destination $runProject -Recurse -Force
New-Item -ItemType Directory -Path (Join-Path $runProject "addons") -Force | Out-Null

function Get-AddonFingerprint {
    param([string]$Root)
    $result = & python $fingerprintScript --root $Root
    if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($result)) {
        throw "Failed to fingerprint addon tree: $Root"
    }
    return ([string]$result).Trim()
}

function Get-FileEvidence {
    param([string]$Path)
    return [ordered]@{
        path = (Split-Path -Leaf $Path)
        bytes = (Get-Item -LiteralPath $Path).Length
        sha256 = (
            Get-FileHash -LiteralPath $Path -Algorithm SHA256
        ).Hash.ToLowerInvariant()
    }
}

function New-EditionPackage {
    param(
        [string]$Label,
        [string]$Artifact
    )
    $package = Join-Path (Join-Path $OutputRoot "packages") $Label
    $packageAddons = Join-Path $package "addons"
    New-Item -ItemType Directory -Path $packageAddons -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $addonsSource "gdgs") `
        -Destination $packageAddons -Recurse -Force
    Copy-Item -LiteralPath (Join-Path $templateProject "gdspatial.gdextension") `
        -Destination $package -Force
    Copy-Item -LiteralPath $Artifact `
        -Destination (Join-Path $package "gdspatial_complete.dll") -Force
    return [ordered]@{
        label = $Label
        root = $package
        addon_tree_sha256 = Get-AddonFingerprint -Root (Join-Path $packageAddons "gdgs")
        manifest_sha256 = (Get-FileHash -LiteralPath (Join-Path $package "gdspatial.gdextension") -Algorithm SHA256).Hash.ToLowerInvariant()
        native_sha256 = (Get-FileHash -LiteralPath (Join-Path $package "gdspatial_complete.dll") -Algorithm SHA256).Hash.ToLowerInvariant()
    }
}

$previousPackage = New-EditionPackage -Label "previous" -Artifact $previous
$currentPackage = New-EditionPackage -Label "current" -Artifact $current

function Install-Edition {
    param(
        [System.Collections.IDictionary]$Package,
        [bool]$ExpectStaleMarkerRemoval = $false
    )
    # The whole set is replaced together: native artifact, addon tree and the
    # manifest that binds them. Replacing only the binary would not be the
    # operation the contract describes.
    $targetAddon = Join-Path (Join-Path $runProject "addons") "gdgs"
    $resolvedProject = [System.IO.Path]::GetFullPath($runProject)
    $resolvedTargetAddon = [System.IO.Path]::GetFullPath($targetAddon)
    if (-not $resolvedTargetAddon.StartsWith(
            $resolvedProject + [System.IO.Path]::DirectorySeparatorChar,
            [System.StringComparison]::OrdinalIgnoreCase
        )) {
        throw "Refusing to replace addon outside the rollback project: $resolvedTargetAddon"
    }
    if (Test-Path -LiteralPath $targetAddon) {
        Remove-Item -LiteralPath $targetAddon -Recurse -Force
    }
    $targetManifest = Join-Path $runProject "gdspatial.gdextension"
    $targetNative = Join-Path $runProject "gdspatial_complete.dll"
    Remove-Item -LiteralPath $targetManifest -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $targetNative -Force -ErrorAction SilentlyContinue
    Copy-Item -LiteralPath (Join-Path (Join-Path $Package.root "addons") "gdgs") `
        -Destination (Join-Path $runProject "addons") -Recurse -Force
    Copy-Item -LiteralPath (Join-Path $Package.root "gdspatial.gdextension") `
        -Destination $runProject -Force
    Copy-Item -LiteralPath (Join-Path $Package.root "gdspatial_complete.dll") `
        -Destination $runProject -Force

    $nativeArtifacts = @(
        Get-ChildItem -LiteralPath $runProject -File -Filter "gdspatial_*.dll"
    )
    $staleMarker = Join-Path $targetAddon "stale-version-marker.txt"
    $installed = [ordered]@{
        package_label = $Package.label
        addon_tree_sha256 = Get-AddonFingerprint -Root $targetAddon
        manifest_sha256 = (Get-FileHash -LiteralPath $targetManifest -Algorithm SHA256).Hash.ToLowerInvariant()
        native_sha256 = (Get-FileHash -LiteralPath $targetNative -Algorithm SHA256).Hash.ToLowerInvariant()
        native_artifact_count = $nativeArtifacts.Count
        stale_marker_absent = -not (Test-Path -LiteralPath $staleMarker)
        stale_marker_removal_expected = $ExpectStaleMarkerRemoval
    }
    if (
        $installed.addon_tree_sha256 -ne $Package.addon_tree_sha256 -or
        $installed.manifest_sha256 -ne $Package.manifest_sha256 -or
        $installed.native_sha256 -ne $Package.native_sha256
    ) {
        throw "Installed Edition bytes differ from package $($Package.label)."
    }
    if ($installed.native_artifact_count -ne 1) {
        throw "Installed Edition contains $($installed.native_artifact_count) native artifacts."
    }
    if ($ExpectStaleMarkerRemoval -and -not $installed.stale_marker_absent) {
        throw "Whole-addon replacement left the stale version marker behind."
    }
    return $installed
}

function Invoke-Observation {
    param(
        [string]$Label,
        [System.Collections.IDictionary]$InstallEvidence
    )
    $stdout = Join-Path $OutputRoot "$Label-output.log"
    $stderr = Join-Path $OutputRoot "$Label-error.log"
    $process = Start-Process -FilePath $editorBinary -ArgumentList @(
        "--path", $runProject,
        "--audio-driver", "Dummy",
        "--rendering-driver", "vulkan",
        "--rendering-method", "forward_plus",
        "res://matrix_main.tscn",
        "--", "--probe=paged_stress_probe", "--duration=12", "--row=rollback-$Label"
    ) -WindowStyle Hidden -Wait -PassThru `
        -RedirectStandardOutput $stdout -RedirectStandardError $stderr

    $combined = @(
        Get-Content -LiteralPath $stdout -Raw -ErrorAction SilentlyContinue
        Get-Content -LiteralPath $stderr -Raw -ErrorAction SilentlyContinue
    ) -join [Environment]::NewLine

    $skeleton = [regex]::Matches($combined, "(?m)^\[gdspatial\] initialized restart-only Edition skeleton: (\S+) artifact=(\S+)\s*$")
    $owners = [regex]::Matches($combined, "(?m)^\[gdspatial\] process owners bootstrap=(\d+) core=(\d+) cesium=(\d+) artifact=(\S+)\s*$")
    $stress = [regex]::Match($combined, "(?m)^\[gdspatial-gaussian-stress\] PASS (\{.*\})\r?$")

    $reasons = @()
    if ($process.ExitCode -ne 0) { $reasons += "exit code $($process.ExitCode)" }
    if ($skeleton.Count -ne 1) { $reasons += "expected exactly one Edition skeleton line, saw $($skeleton.Count)" }
    if ($owners.Count -ne 1) { $reasons += "expected exactly one process-owner line, saw $($owners.Count)" }
    if (-not $stress.Success) { $reasons += "gaussian feature did not run" }
    # Rollback replaces the artifact after the process exits, so the exiting
    # process must have released everything. A live runtime at teardown means
    # the file being replaced was still owned.
    if ($combined -match "GDSPATIAL_GAUSSIAN_RUNTIME_LIVE") {
        $reasons += "gaussian runtime still live at teardown"
    }
    if ($combined -match "GDSPATIAL_BOOTSTRAP_FAILED") { $reasons += "bootstrap failed" }

    $revision = ""
    $edition = ""
    $stressReport = $null
    $composition = $null
    $gaussianSingleton = $null
    if ($stress.Success) {
        $stressReport = $stress.Groups[1].Value | ConvertFrom-Json
        $composition = $stressReport.edition_composition
        $gaussianSingleton = $stressReport.gaussian_runtime_singleton
        if ([string]$composition.edition -ne "complete") {
            $reasons += "runtime composition was not Complete"
        }
        if (
            -not [bool]$composition.has_gaussian -or
            -not [bool]$composition.has_mesh_3d_tiles
        ) {
            $reasons += "runtime composition did not expose the expected Complete feature set"
        }
        if (-not [bool]$composition.bootstrap_running) {
            $reasons += "runtime composition bootstrap was not running"
        }
        if ([int]$composition.cesium_process_owner_count -ne 1) {
            $reasons += "runtime composition did not expose exactly one Cesium owner"
        }
        if (
            [string]$gaussianSingleton.name -ne
                "GDSpatialGaussianRuntimeInternal" -or
            -not [bool]$gaussianSingleton.present
        ) {
            $reasons += "runtime composition did not expose the Gaussian arena singleton"
        }
    }
    if ($owners.Count -eq 1) {
        if ([int]$owners[0].Groups[1].Value -ne 1) { $reasons += "bootstrap owners = $($owners[0].Groups[1].Value)" }
        if ([int]$owners[0].Groups[2].Value -ne 1) { $reasons += "core owners = $($owners[0].Groups[2].Value)" }
        if ([int]$owners[0].Groups[3].Value -ne 1) { $reasons += "cesium owners = $($owners[0].Groups[3].Value)" }
        $revision = $owners[0].Groups[4].Value
    }
    if ($skeleton.Count -eq 1) { $edition = $skeleton[0].Groups[1].Value }

    return [ordered]@{
        label             = $Label
        exit_code         = $process.ExitCode
        edition           = $edition
        artifact_revision = $revision
        skeleton_lines    = $skeleton.Count
        owner_lines       = $owners.Count
        bootstrap_owners  = $(if ($owners.Count -eq 1) { [int]$owners[0].Groups[1].Value } else { -1 })
        core_owners       = $(if ($owners.Count -eq 1) { [int]$owners[0].Groups[2].Value } else { -1 })
        cesium_owners     = $(if ($owners.Count -eq 1) { [int]$owners[0].Groups[3].Value } else { -1 })
        gaussian_ran      = $stress.Success
        gaussian_runtime_singleton = $(if ($null -ne $gaussianSingleton) { [bool]$gaussianSingleton.present } else { $false })
        expected_feature_set = @("gaussian", "mesh_3d_tiles")
        observed_feature_set = @(
            $(if ($null -ne $composition -and [bool]$composition.has_gaussian) { "gaussian" })
            $(if ($null -ne $composition -and [bool]$composition.has_mesh_3d_tiles) { "mesh_3d_tiles" })
        )
        terminal_zero     = $(if ($null -ne $stressReport) { [bool]$stressReport.terminal.terminal_zero } else { $false })
        installed_package = $InstallEvidence
        stdout             = Get-FileEvidence -Path $stdout
        stderr             = Get-FileEvidence -Path $stderr
        failure_reasons   = $reasons
        decision          = $(if ($reasons.Count -eq 0) { "PASS" } else { "FAIL" })
    }
}

Write-Host "[dg5b-rollback] installing current Edition"
$currentInstall = Install-Edition -Package $currentPackage

# One import pass during staging, not once per step. `class_name` globals live
# in .godot/global_script_class_cache.cfg, which only an editor import writes;
# without it the addon's scripts fail to compile and the Gaussian feature never
# runs. Re-importing between steps would also be unfaithful - a real rollback
# replaces artifacts in a project whose cache already exists.
Write-Host "[dg5b-rollback] importing project"
for ($attempt = 1; $attempt -le 3; $attempt++) {
    $import = Start-Process -FilePath $editorBinary `
        -ArgumentList @("--headless", "--path", $runProject, "--import") `
        -WindowStyle Hidden -Wait -PassThru `
        -RedirectStandardOutput (Join-Path $OutputRoot "import-$attempt-output.log") `
        -RedirectStandardError (Join-Path $OutputRoot "import-$attempt-error.log")
    if ($import.ExitCode -eq 0) { break }
    # Keep a bounded retry for host/process faults, but use Godot's dedicated
    # import mode. Unlike `--quit`, `--import` waits for resource-import
    # workers to finish before the editor exits.
    Write-Host "[dg5b-rollback] import attempt $attempt exited $($import.ExitCode)"
    if ($attempt -eq 3) { throw "Project import failed with $($import.ExitCode)." }
}
if (-not (Test-Path (Join-Path $runProject ".godot\global_script_class_cache.cfg"))) {
    throw "Import produced no global script class cache; addon class_name globals would not resolve."
}

$observed = @()
$observed += Invoke-Observation -Label "current" -InstallEvidence $currentInstall

Write-Host "[dg5b-rollback] Godot has exited; rolling back to previous Edition"
$staleMarker = Join-Path (Join-Path (Join-Path $runProject "addons") "gdgs") "stale-version-marker.txt"
[System.IO.File]::WriteAllText($staleMarker, "must be removed by whole-addon replacement")
$previousInstall = Install-Edition -Package $previousPackage -ExpectStaleMarkerRemoval $true
$observed += Invoke-Observation -Label "rolled-back" -InstallEvidence $previousInstall

Write-Host "[dg5b-rollback] Godot has exited; rolling forward to current Edition"
[System.IO.File]::WriteAllText($staleMarker, "must be removed by whole-addon replacement")
$forwardInstall = Install-Edition -Package $currentPackage -ExpectStaleMarkerRemoval $true
$observed += Invoke-Observation -Label "rolled-forward" -InstallEvidence $forwardInstall

$reasons = @()
foreach ($step in $observed) {
    if ($step.decision -ne "PASS") { $reasons += "$($step.label): $($step.failure_reasons -join '; ')" }
}
# A rollback that silently kept the same binary would satisfy every per-step
# check, so the revisions must actually differ across the sequence.
if ($observed[0].artifact_revision -eq $observed[1].artifact_revision) {
    $reasons += "artifact revision did not change on rollback"
}
if ($observed[1].artifact_revision -eq $observed[2].artifact_revision) {
    $reasons += "artifact revision did not change on roll-forward"
}
if ($observed[0].artifact_revision -ne $observed[2].artifact_revision) {
    $reasons += "roll-forward did not restore the original revision"
}

$report = [ordered]@{
    schema                     = "gdspatial-gaussian-dg5b-rollback-v1"
    decision                   = $(if ($reasons.Count -eq 0) { "PASS" } else { "FAIL" })
    failure_reasons            = $reasons
    previous_artifact_sha256   = $previousHash
    current_artifact_sha256    = $currentHash
    replaced_together          = @("native artifact", "addon tree", "gdextension manifest")
    in_process_hot_removal     = $false
    hot_removal_rationale      = "every observation is a separate Godot process; artifacts are only replaced while no process holds them"
    packages                   = @($previousPackage, $currentPackage)
    steps                      = $observed
}
$reportPath = Join-Path $OutputRoot "dg5b-rollback-report.json"
[System.IO.File]::WriteAllText($reportPath,
    ($report | ConvertTo-Json -Depth 100),
    [System.Text.UTF8Encoding]::new($false))

Write-Host "[gdspatial-gaussian-dg5b-rollback] $($report.decision) report=$reportPath"
foreach ($step in $observed) {
    Write-Host ("  {0,-14} {1} revision={2} owners b/c/c={3}/{4}/{5} gaussian={6}" -f `
            $step.label, $step.decision, $step.artifact_revision, `
            $step.bootstrap_owners, $step.core_owners, $step.cesium_owners, $step.gaussian_ran)
}
if ($reasons.Count -ne 0) { throw "DG-5B rollback verification failed." }
