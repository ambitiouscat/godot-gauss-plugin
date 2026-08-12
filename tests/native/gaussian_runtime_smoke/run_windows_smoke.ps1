param(
    [Parameter(Mandatory = $true)]
    [string]$GodotExecutable,

    [Parameter(Mandatory = $true)]
    [string]$ExtensionBinary
)

$ErrorActionPreference = "Stop"

$testRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$repositoryRoot = Resolve-Path (Join-Path $testRoot "..\..\..")
$templateProject = Join-Path $testRoot "project"
$artifactRoot = Join-Path $repositoryRoot "tests\.artifacts\gaussian-runtime-smoke"
$runProject = Join-Path $artifactRoot "project"

if (Test-Path -LiteralPath $artifactRoot) {
    Remove-Item -LiteralPath $artifactRoot -Recurse -Force
}
New-Item -ItemType Directory -Path $runProject -Force | Out-Null
Copy-Item -Path (Join-Path $templateProject "*") -Destination $runProject -Recurse -Force
New-Item -ItemType Directory -Path (Join-Path $runProject "addons") -Force | Out-Null
Copy-Item `
    -LiteralPath (Join-Path $repositoryRoot "addons\gdgs") `
    -Destination (Join-Path $runProject "addons") `
    -Recurse `
    -Force
Copy-Item `
    -LiteralPath (Resolve-Path $ExtensionBinary) `
    -Destination (Join-Path $runProject "gdspatial_complete.dll") `
    -Force

$outputPath = Join-Path $artifactRoot "godot-output.log"
$importOutputPath = Join-Path $artifactRoot "godot-import-output.log"
$importErrorPath = Join-Path $artifactRoot "godot-import-error.log"
$importProcess = Start-Process `
    -FilePath (Resolve-Path $GodotExecutable) `
    -ArgumentList @("--headless", "--path", $runProject, "--import") `
    -NoNewWindow `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $importOutputPath `
    -RedirectStandardError $importErrorPath
if ($importProcess.ExitCode -ne 0) {
    $importLog = @(
        Get-Content -LiteralPath $importOutputPath -Raw -ErrorAction SilentlyContinue
        Get-Content -LiteralPath $importErrorPath -Raw -ErrorAction SilentlyContinue
    ) -join [Environment]::NewLine
    throw "Godot import failed with $($importProcess.ExitCode): $importLog"
}

$arguments = @(
    "--path", $runProject,
    "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "--quit-after", "700"
)

$process = Start-Process `
    -FilePath (Resolve-Path $GodotExecutable) `
    -ArgumentList $arguments `
    -WindowStyle Hidden `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $outputPath `
    -RedirectStandardError (Join-Path $artifactRoot "godot-error.log")

$combined = @(
    Get-Content -LiteralPath $outputPath -Raw -ErrorAction SilentlyContinue
    Get-Content -LiteralPath (Join-Path $artifactRoot "godot-error.log") -Raw -ErrorAction SilentlyContinue
) -join [Environment]::NewLine
$combined | Write-Host

if ($process.ExitCode -ne 0) {
    throw "Godot runtime smoke exited with $($process.ExitCode)."
}
if (-not $combined.Contains("[gdspatial-gaussian-runtime] PASS")) {
    throw "Godot runtime smoke did not emit its PASS marker."
}
if ($combined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
    throw "Native Gaussian runtime was still live during extension teardown."
}
if (
    $combined.Contains("ERROR:") -or
    $combined.Contains("Vulkan Debug")
) {
    throw "Godot runtime smoke emitted an error or Vulkan validation diagnostic."
}

$churnOutputPath = Join-Path $artifactRoot "godot-churn-output.log"
$churnErrorPath = Join-Path $artifactRoot "godot-churn-error.log"
$churnArguments = @(
    "--path", $runProject,
    "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "res://churn_probe.tscn",
    "--quit-after", "700"
)

$churnProcess = Start-Process `
    -FilePath (Resolve-Path $GodotExecutable) `
    -ArgumentList $churnArguments `
    -WindowStyle Hidden `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $churnOutputPath `
    -RedirectStandardError $churnErrorPath

$churnCombined = @(
    Get-Content -LiteralPath $churnOutputPath -Raw -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $churnErrorPath -Raw -ErrorAction SilentlyContinue
) -join [Environment]::NewLine
$churnCombined | Write-Host

if ($churnProcess.ExitCode -ne 0) {
    throw "Godot page churn smoke exited with $($churnProcess.ExitCode)."
}
if (-not $churnCombined.Contains("[gdspatial-gaussian-churn] PASS")) {
    throw "Godot page churn smoke did not emit its PASS marker."
}
if ($churnCombined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
    throw "Native Gaussian runtime was still live after page churn."
}
if (
    $churnCombined.Contains("ERROR:") -or
    $churnCombined.Contains("Vulkan Debug")
) {
    throw "Godot page churn smoke emitted an error or Vulkan validation diagnostic."
}

$quarantineOutputPath = Join-Path $artifactRoot "godot-quarantine-output.log"
$quarantineErrorPath = Join-Path $artifactRoot "godot-quarantine-error.log"
$quarantineArguments = @(
    "--path", $runProject,
    "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "res://quarantine_probe.tscn",
    "--quit-after", "700"
)

$quarantineProcess = Start-Process `
    -FilePath (Resolve-Path $GodotExecutable) `
    -ArgumentList $quarantineArguments `
    -WindowStyle Hidden `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $quarantineOutputPath `
    -RedirectStandardError $quarantineErrorPath

$quarantineCombined = @(
    Get-Content -LiteralPath $quarantineOutputPath -Raw -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $quarantineErrorPath -Raw -ErrorAction SilentlyContinue
) -join [Environment]::NewLine
$quarantineCombined | Write-Host

if ($quarantineProcess.ExitCode -ne 0) {
    throw "Godot quarantine smoke exited with $($quarantineProcess.ExitCode)."
}
if (-not $quarantineCombined.Contains("[gdspatial-gaussian-quarantine] PASS")) {
    throw "Godot quarantine smoke did not emit its PASS marker."
}
if ($quarantineCombined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
    throw "Native Gaussian runtime was still live after quarantine."
}
if (
    $quarantineCombined.Contains("ERROR:") -or
    $quarantineCombined.Contains("Vulkan Debug")
) {
    throw "Godot quarantine smoke emitted an error or Vulkan validation diagnostic."
}

$cancellationOutputPath = Join-Path $artifactRoot "godot-cancellation-output.log"
$cancellationErrorPath = Join-Path $artifactRoot "godot-cancellation-error.log"
$cancellationArguments = @(
    "--path", $runProject,
    "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "res://cancellation_probe.tscn",
    "--quit-after", "5000"
)

$cancellationProcess = Start-Process `
    -FilePath (Resolve-Path $GodotExecutable) `
    -ArgumentList $cancellationArguments `
    -WindowStyle Hidden `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $cancellationOutputPath `
    -RedirectStandardError $cancellationErrorPath

$cancellationCombined = @(
    Get-Content -LiteralPath $cancellationOutputPath -Raw -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $cancellationErrorPath -Raw -ErrorAction SilentlyContinue
) -join [Environment]::NewLine
$cancellationCombined | Write-Host

if ($cancellationProcess.ExitCode -ne 0) {
    throw "Godot cancellation smoke exited with $($cancellationProcess.ExitCode)."
}
if (-not $cancellationCombined.Contains("[gdspatial-gaussian-cancellation] PASS")) {
    throw "Godot cancellation smoke did not emit its PASS marker."
}
if ($cancellationCombined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
    throw "Native Gaussian runtime was still live after cancellation stress."
}
if (
    $cancellationCombined.Contains("ERROR:") -or
    $cancellationCombined.Contains("Vulkan Debug")
) {
    throw "Godot cancellation smoke emitted an error or Vulkan validation diagnostic."
}

$lifecycleOutputPath = Join-Path $artifactRoot "godot-lifecycle-output.log"
$lifecycleErrorPath = Join-Path $artifactRoot "godot-lifecycle-error.log"
$lifecycleArguments = @(
    "--path", $runProject,
    "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "res://lifecycle_probe.tscn",
    "--quit-after", "2000"
)

$lifecycleProcess = Start-Process `
    -FilePath (Resolve-Path $GodotExecutable) `
    -ArgumentList $lifecycleArguments `
    -WindowStyle Hidden `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $lifecycleOutputPath `
    -RedirectStandardError $lifecycleErrorPath

$lifecycleCombined = @(
    Get-Content -LiteralPath $lifecycleOutputPath -Raw -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $lifecycleErrorPath -Raw -ErrorAction SilentlyContinue
) -join [Environment]::NewLine
$lifecycleCombined | Write-Host

if ($lifecycleProcess.ExitCode -ne 0) {
    throw "Godot lifecycle smoke exited with $($lifecycleProcess.ExitCode)."
}
if (-not $lifecycleCombined.Contains("[gdspatial-gaussian-lifecycle] PASS")) {
    throw "Godot lifecycle smoke did not emit its PASS marker."
}
if ($lifecycleCombined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
    throw "Native Gaussian runtime was still live after lifecycle stress."
}
if (
    $lifecycleCombined.Contains("ERROR:") -or
    $lifecycleCombined.Contains("Vulkan Debug")
) {
    throw "Godot lifecycle smoke emitted an error or Vulkan validation diagnostic."
}

$pagedArguments = @(
    "--path", $runProject,
    "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "res://paged_overlap_probe.tscn",
    "--quit-after", "1000"
)

$pagedOracleSignatures = @()
for ($pagedRun = 1; $pagedRun -le 3; $pagedRun++) {
    $pagedSuffix = if ($pagedRun -eq 1) { "" } else { "-run-$pagedRun" }
    $pagedOutputPath = Join-Path $artifactRoot "godot-paged-overlap${pagedSuffix}-output.log"
    $pagedErrorPath = Join-Path $artifactRoot "godot-paged-overlap${pagedSuffix}-error.log"
    $pagedProcess = Start-Process `
        -FilePath (Resolve-Path $GodotExecutable) `
        -ArgumentList $pagedArguments `
        -WindowStyle Hidden `
        -Wait `
        -PassThru `
        -RedirectStandardOutput $pagedOutputPath `
        -RedirectStandardError $pagedErrorPath

    $pagedCombined = @(
        Get-Content -LiteralPath $pagedOutputPath -Raw -ErrorAction SilentlyContinue
        Get-Content -LiteralPath $pagedErrorPath -Raw -ErrorAction SilentlyContinue
    ) -join [Environment]::NewLine
    $pagedCombined | Write-Host

    if ($pagedProcess.ExitCode -ne 0) {
        throw "Godot paged-overlap run $pagedRun exited with $($pagedProcess.ExitCode)."
    }
    $pagedMatch = [regex]::Match(
        $pagedCombined,
        "(?m)^\[gdspatial-gaussian-paged-overlap\] PASS (\{.*\})\r?$"
    )
    if (-not $pagedMatch.Success) {
        throw "Godot paged-overlap run $pagedRun did not emit its JSON PASS marker."
    }
    $pagedEvidence = $pagedMatch.Groups[1].Value | ConvertFrom-Json
    $pagedSignature = [string]$pagedEvidence.baseline.oracle_signature
    if (
        [string]::IsNullOrWhiteSpace($pagedSignature) -or
        @($pagedEvidence.baseline.oracle_captures).Count -ne 3
    ) {
        throw "Godot paged-overlap run $pagedRun emitted incomplete oracle evidence."
    }
    $pagedOracleSignatures += $pagedSignature
    if ($pagedCombined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
        throw "Native Gaussian runtime was still live after paged-overlap run $pagedRun."
    }
    if (
        $pagedCombined.Contains("ERROR:") -or
        $pagedCombined.Contains("Vulkan Debug")
    ) {
        throw "Godot paged-overlap run $pagedRun emitted an error or Vulkan validation diagnostic."
    }
}
if (@($pagedOracleSignatures | Select-Object -Unique).Count -ne 1) {
    throw "Paged-overlap CPU oracle signature changed across independent Vulkan runs."
}

$selectionOutputPath = Join-Path $artifactRoot "godot-paged-selection-authority-output.log"
$selectionErrorPath = Join-Path $artifactRoot "godot-paged-selection-authority-error.log"
$selectionArguments = @(
    "--path", $runProject,
    "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "res://paged_selection_authority_probe.tscn",
    "--quit-after", "1000"
)

$selectionProcess = Start-Process `
    -FilePath (Resolve-Path $GodotExecutable) `
    -ArgumentList $selectionArguments `
    -WindowStyle Hidden `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $selectionOutputPath `
    -RedirectStandardError $selectionErrorPath

$selectionCombined = @(
    Get-Content -LiteralPath $selectionOutputPath -Raw -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $selectionErrorPath -Raw -ErrorAction SilentlyContinue
) -join [Environment]::NewLine
$selectionCombined | Write-Host

if ($selectionProcess.ExitCode -ne 0) {
    throw "Godot paged selection-authority smoke exited with $($selectionProcess.ExitCode)."
}
$selectionMatch = [regex]::Match(
    $selectionCombined,
    "(?m)^\[gdspatial-gaussian-selection-authority\] PASS (\{.*\})\r?$"
)
if (-not $selectionMatch.Success) {
    throw "Godot paged selection-authority smoke did not emit its JSON PASS marker."
}
$selectionEvidence = $selectionMatch.Groups[1].Value | ConvertFrom-Json
if (
    @($selectionEvidence.overflow_attempts).Count -ne 3 -or
    @($selectionEvidence.selection_history).Count -ne 3 -or
    [int]$selectionEvidence.renderer_lod_choice_count -ne 0
) {
    throw "Godot paged selection-authority smoke emitted incomplete authority evidence."
}
$cameraCandidate = $selectionEvidence.camera_stale_candidate
if (
    -not [bool]$cameraCandidate.camera_shift_during_pending -or
    [int]$cameraCandidate.stale_candidate_serial -le 0 -or
    -not [bool]$cameraCandidate.fallback_refresh_observed -or
    -not [bool]$cameraCandidate.candidate_restart_observed -or
    -not [bool]$cameraCandidate.shifted_camera_completion_observed -or
    [int]$cameraCandidate.maximum_phase_units_per_call -gt 1 -or
    @($cameraCandidate.progress_observations).Count -lt 4
) {
    throw "Godot paged selection-authority smoke did not prove bounded stale-camera candidate recovery."
}
if ($selectionCombined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
    throw "Native Gaussian runtime was still live after paged selection-authority smoke."
}
if (
    $selectionCombined.Contains("ERROR:") -or
    $selectionCombined.Contains("Vulkan Debug")
) {
    throw "Godot paged selection-authority smoke emitted an error or Vulkan validation diagnostic."
}

$deferredCleanupOutputPath = Join-Path $artifactRoot "godot-paged-deferred-cleanup-output.log"
$deferredCleanupErrorPath = Join-Path $artifactRoot "godot-paged-deferred-cleanup-error.log"
$deferredCleanupArguments = @(
    "--path", $runProject,
    "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "res://paged_deferred_cleanup_probe.tscn",
    "--quit-after", "1000"
)

$deferredCleanupProcess = Start-Process `
    -FilePath (Resolve-Path $GodotExecutable) `
    -ArgumentList $deferredCleanupArguments `
    -WindowStyle Hidden `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $deferredCleanupOutputPath `
    -RedirectStandardError $deferredCleanupErrorPath

$deferredCleanupCombined = @(
    Get-Content -LiteralPath $deferredCleanupOutputPath -Raw -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $deferredCleanupErrorPath -Raw -ErrorAction SilentlyContinue
) -join [Environment]::NewLine
$deferredCleanupCombined | Write-Host

if ($deferredCleanupProcess.ExitCode -ne 0) {
    throw "Godot paged deferred-cleanup smoke exited with $($deferredCleanupProcess.ExitCode)."
}
$deferredCleanupMatch = [regex]::Match(
    $deferredCleanupCombined,
    "(?m)^\[gdspatial-gaussian-deferred-cleanup\] PASS (\{.*\})\r?$"
)
if (-not $deferredCleanupMatch.Success) {
    throw "Godot paged deferred-cleanup smoke did not emit its JSON PASS marker."
}
$deferredCleanupEvidence = (
    $deferredCleanupMatch.Groups[1].Value | ConvertFrom-Json
)
if (
    [int]$deferredCleanupEvidence.immediate_reload.before.deferred_view_cleanup_count -ne 1 -or
    [int]$deferredCleanupEvidence.immediate_reload.after.candidate_view_count -ne 0 -or
    [string]$deferredCleanupEvidence.immediate_reload.error_id -ne "GDGS_DEFERRED_VIEW_CLEANUP_PENDING" -or
    [int]$deferredCleanupEvidence.recovered.cleanup.deferred_view_cleanup_count -ne 0 -or
    -not [bool]$deferredCleanupEvidence.terminal.terminal_zero
) {
    throw "Godot paged deferred-cleanup smoke emitted incomplete workspace-overlap evidence."
}
if (
    $deferredCleanupCombined.Contains("ERROR:") -or
    $deferredCleanupCombined.Contains("Vulkan Debug") -or
    $deferredCleanupCombined.Contains("VUID-")
) {
    throw "Godot paged deferred-cleanup smoke emitted an error or Vulkan validation diagnostic."
}

$transitionOutputPath = Join-Path $artifactRoot "godot-paged-transition-accounting-output.log"
$transitionErrorPath = Join-Path $artifactRoot "godot-paged-transition-accounting-error.log"
$transitionArguments = @(
    "--path", $runProject,
    "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "res://paged_transition_accounting_probe.tscn",
    "--quit-after", "1000"
)

$transitionProcess = Start-Process `
    -FilePath (Resolve-Path $GodotExecutable) `
    -ArgumentList $transitionArguments `
    -WindowStyle Hidden `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $transitionOutputPath `
    -RedirectStandardError $transitionErrorPath

$transitionCombined = @(
    Get-Content -LiteralPath $transitionOutputPath -Raw -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $transitionErrorPath -Raw -ErrorAction SilentlyContinue
) -join [Environment]::NewLine
$transitionCombined | Write-Host

if ($transitionProcess.ExitCode -ne 0) {
    throw "Godot paged transition-accounting smoke exited with $($transitionProcess.ExitCode)."
}
$transitionMatch = [regex]::Match(
    $transitionCombined,
    "(?m)^\[gdspatial-gaussian-transition-accounting\] PASS (\{.*\})\r?$"
)
if (-not $transitionMatch.Success) {
    throw "Godot paged transition-accounting smoke did not emit its JSON PASS marker."
}
$transitionEvidence = $transitionMatch.Groups[1].Value | ConvertFrom-Json
if (
    [int]$transitionEvidence.retained_parent_frames -lt 1 -or
    @($transitionEvidence.replacement_page_ids).Count -ne 2 -or
    [string]$transitionEvidence.settled.stage -ne "settled" -or
    -not [bool]$transitionEvidence.terminal.terminal_zero
) {
    throw "Godot paged transition-accounting smoke emitted incomplete accounting evidence."
}
if ($transitionCombined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
    throw "Native Gaussian runtime was still live after paged transition-accounting smoke."
}
if (
    $transitionCombined.Contains("ERROR:") -or
    $transitionCombined.Contains("Vulkan Debug")
) {
    throw "Godot paged transition-accounting smoke emitted an error or Vulkan validation diagnostic."
}

$fallbackEvidence = @{}
foreach ($fallbackScenario in @("delayed", "failed")) {
    $fallbackScene = if ($fallbackScenario -eq "delayed") {
        "res://paged_replacement_delayed_probe.tscn"
    } else {
        "res://paged_replacement_failed_probe.tscn"
    }
    $fallbackOutputPath = Join-Path $artifactRoot "godot-paged-replacement-${fallbackScenario}-output.log"
    $fallbackErrorPath = Join-Path $artifactRoot "godot-paged-replacement-${fallbackScenario}-error.log"
    $fallbackArguments = @(
        "--path", $runProject,
        "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
        "--rendering-method", "forward_plus",
        $fallbackScene,
        "--quit-after", "1200"
    )

    $fallbackProcess = Start-Process `
        -FilePath (Resolve-Path $GodotExecutable) `
        -ArgumentList $fallbackArguments `
        -WindowStyle Hidden `
        -Wait `
        -PassThru `
        -RedirectStandardOutput $fallbackOutputPath `
        -RedirectStandardError $fallbackErrorPath

    $fallbackCombined = @(
        Get-Content -LiteralPath $fallbackOutputPath -Raw -ErrorAction SilentlyContinue
        Get-Content -LiteralPath $fallbackErrorPath -Raw -ErrorAction SilentlyContinue
    ) -join [Environment]::NewLine
    $fallbackCombined | Write-Host

    if ($fallbackProcess.ExitCode -ne 0) {
        throw "Godot paged replacement-$fallbackScenario smoke exited with $($fallbackProcess.ExitCode)."
    }
    $fallbackMatch = [regex]::Match(
        $fallbackCombined,
        "(?m)^\[gdspatial-gaussian-replacement-fallback\] PASS (\{.*\})\r?$"
    )
    if (-not $fallbackMatch.Success) {
        throw "Godot paged replacement-$fallbackScenario smoke did not emit its JSON PASS marker."
    }
    $fallbackResult = $fallbackMatch.Groups[1].Value | ConvertFrom-Json
    if (
        [string]$fallbackResult.scenario -ne $fallbackScenario -or
        [int]$fallbackResult.retained_parent_frames -lt 4 -or
        -not [bool]$fallbackResult.terminal.terminal_zero
    ) {
        throw "Godot paged replacement-$fallbackScenario smoke emitted incomplete fallback evidence."
    }
    if (
        $fallbackScenario -eq "delayed" -and (
            [int]$fallbackResult.configured_delay_frames -lt 30 -or
            [int]$fallbackResult.retained_parent_frames -lt 30 -or
            [int]$fallbackResult.held_completion_frames -lt 1 -or
            [int]$fallbackResult.replacement_generation -ne 2 -or
            [string]$fallbackResult.settled_transition.stage -ne "settled"
        )
    ) {
        throw "Godot paged replacement-delayed smoke did not prove atomic eventual replacement."
    }
    if (
        $fallbackScenario -eq "failed" -and (
            [int]$fallbackResult.stable_failure_frames -lt 4 -or
            [string]$fallbackResult.stable_failure.error_id -ne "GDGS_TRANSITION_MEMBER_FAILED" -or
            [int]$fallbackResult.residency.native_snapshot.test_upload_failure_injected -ne 1
        )
    ) {
        throw "Godot paged replacement-failed smoke did not prove stable atomic failure."
    }
    if ($fallbackCombined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
        throw "Native Gaussian runtime was still live after paged replacement-$fallbackScenario smoke."
    }
    if (
        $fallbackCombined.Contains("ERROR:") -or
        $fallbackCombined.Contains("Vulkan Debug")
    ) {
        throw "Godot paged replacement-$fallbackScenario smoke emitted an error or Vulkan validation diagnostic."
    }
    $fallbackEvidence[$fallbackScenario] = $fallbackResult
}

$visibilityOutputPath = Join-Path $artifactRoot "godot-paged-replacement-visibility-output.log"
$visibilityErrorPath = Join-Path $artifactRoot "godot-paged-replacement-visibility-error.log"
$visibilityArguments = @(
    "--path", $runProject,
    "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "res://paged_replacement_visibility_probe.tscn",
    "--quit-after", "1200"
)

$visibilityProcess = Start-Process `
    -FilePath (Resolve-Path $GodotExecutable) `
    -ArgumentList $visibilityArguments `
    -WindowStyle Hidden `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $visibilityOutputPath `
    -RedirectStandardError $visibilityErrorPath

$visibilityCombined = @(
    Get-Content -LiteralPath $visibilityOutputPath -Raw -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $visibilityErrorPath -Raw -ErrorAction SilentlyContinue
) -join [Environment]::NewLine
$visibilityCombined | Write-Host

if ($visibilityProcess.ExitCode -ne 0) {
    throw "Godot paged replacement-visibility smoke exited with $($visibilityProcess.ExitCode)."
}
$visibilityMatch = [regex]::Match(
    $visibilityCombined,
    "(?m)^\[gdspatial-gaussian-replacement-visibility\] PASS (\{.*\})\r?$"
)
if (-not $visibilityMatch.Success) {
    throw "Godot paged replacement-visibility smoke did not emit its JSON PASS marker."
}
$visibilityEvidence = $visibilityMatch.Groups[1].Value | ConvertFrom-Json
$visibilityOracle = $visibilityEvidence.visibility_oracle
$parentRetirement = $visibilityEvidence.parent_retirement
$heldAges = @($parentRetirement.held_completion_ages | ForEach-Object { [int]$_ })
$visibilityFrames = @($visibilityOracle.frames)
$invalidVisibilityFrames = @(
    $visibilityFrames |
        Where-Object {
            [int]$_.emitted_pairs -le 0 -or
            [int]$_.nonzero_alpha_pixels -le 0 -or
            [double]$_.witness_alpha -le 0.001 -or
            @($_.page_ids).Count -notin @(1, 2)
        }
)
if (
    [string]$visibilityEvidence.scenario -ne "successful" -or
    [int]$visibilityOracle.frame_count -lt 9 -or
    [int]$visibilityOracle.unobserved_drawn_frames -ne 0 -or
    -not [bool]$visibilityOracle.drawn_frames_contiguous -or
    [int]$visibilityOracle.switch_count -ne 1 -or
    [int]$visibilityOracle.empty_region_frames -ne 0 -or
    [int]$visibilityOracle.partial_or_mixed_frames -ne 0 -or
    [int]$visibilityOracle.first_replacement_frame -ne
        ([int]$visibilityOracle.last_parent_frame + 1) -or
    [int]$visibilityOracle.first_replacement_drawn_frame -ne
        ([int]$visibilityOracle.last_parent_drawn_frame + 1) -or
    [int]$visibilityOracle.first_replacement_process_frame -ne
        ([int]$visibilityOracle.last_parent_process_frame + 1) -or
    $invalidVisibilityFrames.Count -ne 0 -or
    [string]$parentRetirement.proof_purpose -ne "page_retirement" -or
    [int]$parentRetirement.submission_id -le 0 -or
    [int]$parentRetirement.configured_delay_frames -ne 4 -or
    [int]$parentRetirement.completion_release_after_frame -
        [int]$parentRetirement.completion_callback_frame -ne 4 -or
    ($heldAges -join ",") -ne "1,2,3,4" -or
    [string]$visibilityEvidence.settled_transition.stage -ne "settled" -or
    -not [bool]$visibilityEvidence.terminal.terminal_zero
) {
    throw "Godot paged replacement-visibility smoke emitted incomplete Task 5.3 evidence."
}
if ($visibilityCombined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
    throw "Native Gaussian runtime was still live after paged replacement-visibility smoke."
}
if (
    $visibilityCombined.Contains("ERROR:") -or
    $visibilityCombined.Contains("Vulkan Debug")
) {
    throw "Godot paged replacement-visibility smoke emitted an error or Vulkan validation diagnostic."
}

$multiviewOutputPath = Join-Path $artifactRoot "godot-paged-multiview-output.log"
$multiviewErrorPath = Join-Path $artifactRoot "godot-paged-multiview-error.log"
$multiviewArguments = @(
    "--path", $runProject,
    "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "res://paged_multiview_probe.tscn",
    "--quit-after", "1600"
)

$multiviewProcess = Start-Process `
    -FilePath (Resolve-Path $GodotExecutable) `
    -ArgumentList $multiviewArguments `
    -WindowStyle Hidden `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $multiviewOutputPath `
    -RedirectStandardError $multiviewErrorPath

$multiviewCombined = @(
    Get-Content -LiteralPath $multiviewOutputPath -Raw -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $multiviewErrorPath -Raw -ErrorAction SilentlyContinue
) -join [Environment]::NewLine
$multiviewCombined | Write-Host

if ($multiviewProcess.ExitCode -ne 0) {
    throw "Godot paged multiview smoke exited with $($multiviewProcess.ExitCode)."
}
$multiviewMatch = [regex]::Match(
    $multiviewCombined,
    "(?m)^\[gdspatial-gaussian-multiview\] PASS (\{.*\})\r?$"
)
if (-not $multiviewMatch.Success) {
    throw "Godot paged multiview smoke did not emit its JSON PASS marker."
}
$multiviewEvidence = $multiviewMatch.Groups[1].Value | ConvertFrom-Json
$multiviewSingle = $multiviewEvidence.single_view
$multiviewTwo = $multiviewEvidence.two_view
$multiviewComparison = $multiviewEvidence.comparison
$multiviewReplacement = $multiviewEvidence.replacement
$multiviewViewA = $multiviewTwo.view_a
$multiviewViewB = $multiviewTwo.view_b
$multiviewSharedReferences = @(
    @($multiviewViewA.reference_ids) |
        Where-Object { @($multiviewViewB.reference_ids) -contains $_ }
)
if (
    [int]$multiviewTwo.committed_view_count -ne 2 -or
    [int]$multiviewSingle.committed_view_count -ne 1 -or
    [int]$multiviewTwo.physical_resident_page_count -ne
        [int]$multiviewSingle.physical_resident_page_count -or
    [int]$multiviewTwo.physical_resident_bytes -ne
        [int]$multiviewSingle.physical_resident_bytes -or
    [int]$multiviewTwo.page_count -ne [int]$multiviewSingle.page_count -or
    [int]$multiviewComparison.shared_pages_counted_once -ne 2 -or
    $multiviewSharedReferences.Count -ne 0 -or
    @($multiviewViewA.reference_ids).Count -ne 2 -or
    @($multiviewViewB.reference_ids).Count -ne 2 -or
    ((@($multiviewViewA.page_ids) -join ",") -ne
        (@($multiviewViewB.page_ids) -join ",")) -or
    @($multiviewViewA.page_ids).Count -ne 2 -or
    [string]$multiviewViewA.stream_signature -eq
        [string]$multiviewViewB.stream_signature -or
    [int]$multiviewViewA.selection_generation -eq
        [int]$multiviewViewB.selection_generation -or
    [int]$multiviewViewA.accounted_workspace_bytes -le 0 -or
    [int]$multiviewViewB.accounted_workspace_bytes -le 0 -or
    [int]$multiviewReplacement.existing_per_view_workspace_entries -ne 1 -or
    [int]$multiviewReplacement.existing_per_view_workspace_bytes -ne
        [int]$multiviewViewB.accounted_workspace_bytes -or
    [int]$multiviewReplacement.view_a_selection_generation -ne 3 -or
    [int]$multiviewReplacement.view_b_selection_generation_unchanged -ne
        [int]$multiviewViewB.selection_generation -or
    [string]$multiviewReplacement.transition_settled_stage -ne "settled" -or
    -not [bool]$multiviewEvidence.terminal.terminal_zero
) {
    throw "Godot paged multiview smoke emitted incomplete Task 5.4 evidence."
}
foreach ($multiviewView in @($multiviewViewA, $multiviewViewB)) {
    if (
        [int]$multiviewView.stream.requested_pairs -le 0 -or
        [int]$multiviewView.stream.admitted_pairs -ne
            [int]$multiviewView.stream.requested_pairs -or
        [int]$multiviewView.stream.emitted_pairs -ne
            [int]$multiviewView.stream.admitted_pairs -or
        [int]$multiviewView.stream.dropped_pairs -ne 0 -or
        [int]$multiviewView.stream.flags -ne 0
    ) {
        throw "Godot paged multiview smoke reported a non-whole per-view overlap stream."
    }
}
if ($multiviewCombined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
    throw "Native Gaussian runtime was still live after paged multiview smoke."
}
if (
    $multiviewCombined.Contains("ERROR:") -or
    $multiviewCombined.Contains("Vulkan Debug")
) {
    throw "Godot paged multiview smoke emitted an error or Vulkan validation diagnostic."
}

$viewLimitOutputPath = Join-Path $artifactRoot "godot-paged-view-limit-output.log"
$viewLimitErrorPath = Join-Path $artifactRoot "godot-paged-view-limit-error.log"
$viewLimitArguments = @(
    "--path", $runProject,
    "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "res://paged_view_limit_probe.tscn",
    "--quit-after", "2000"
)

$viewLimitProcess = Start-Process `
    -FilePath (Resolve-Path $GodotExecutable) `
    -ArgumentList $viewLimitArguments `
    -WindowStyle Hidden `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $viewLimitOutputPath `
    -RedirectStandardError $viewLimitErrorPath

$viewLimitCombined = @(
    Get-Content -LiteralPath $viewLimitOutputPath -Raw -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $viewLimitErrorPath -Raw -ErrorAction SilentlyContinue
) -join [Environment]::NewLine
$viewLimitCombined | Write-Host

if ($viewLimitProcess.ExitCode -ne 0) {
    throw "Godot paged view-limit smoke exited with $($viewLimitProcess.ExitCode)."
}
$viewLimitMatch = [regex]::Match(
    $viewLimitCombined,
    "(?m)^\[gdspatial-gaussian-view-limit\] PASS (\{.*\})\r?$"
)
if (-not $viewLimitMatch.Success) {
    throw "Godot paged view-limit smoke did not emit its JSON PASS marker."
}
$viewLimitEvidence = $viewLimitMatch.Groups[1].Value | ConvertFrom-Json
$viewLimitLimits = $viewLimitEvidence.configured_limits
$viewLimitRejection = $viewLimitEvidence.third_view_rejection
if (
    -not [bool]$viewLimitLimits.derived_from_native_budget -or
    [int]$viewLimitLimits.maximum_active_views -ne 2 -or
    [long]$viewLimitLimits.sort_workspace_bytes_per_view -ne 536870912 -or
    [long]$viewLimitLimits.overlap_pairs_per_view -ne 8388608 -or
    -not [bool]$viewLimitLimits.matches_frozen_contract -or
    [int]$viewLimitEvidence.two_view.active_view_count -ne 2 -or
    [string]$viewLimitRejection.error_id -ne "GDGS_ACTIVE_VIEW_LIMIT" -or
    [int]$viewLimitRejection.rejection_frames -lt 3 -or
    [int]$viewLimitRejection.active_view_count_at_rejection -ne 2 -or
    [int]$viewLimitRejection.approved_maximum_active_views -ne 2 -or
    [bool]$viewLimitRejection.third_view_committed -or
    -not [bool]$viewLimitRejection.residency_byte_identical -or
    -not [bool]$viewLimitRejection.existing_views_untouched -or
    -not [bool]$viewLimitEvidence.recovery.third_view_still_absent -or
    -not [bool]$viewLimitEvidence.terminal.terminal_zero
) {
    throw "Godot paged view-limit smoke emitted incomplete Task 5.5 evidence."
}
if ($viewLimitCombined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
    throw "Native Gaussian runtime was still live after paged view-limit smoke."
}
if (
    $viewLimitCombined.Contains("Vulkan Debug") -or
    $viewLimitCombined.Contains("VUID-")
) {
    throw "Godot paged view-limit smoke emitted a Vulkan validation diagnostic."
}

$concurrentOutputPath = Join-Path $artifactRoot "godot-paged-concurrent-transition-output.log"
$concurrentErrorPath = Join-Path $artifactRoot "godot-paged-concurrent-transition-error.log"
$concurrentArguments = @(
    "--path", $runProject,
    "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "res://paged_concurrent_transition_probe.tscn",
    "--quit-after", "1800"
)
$concurrentProcess = Start-Process `
    -FilePath (Resolve-Path $GodotExecutable) `
    -ArgumentList $concurrentArguments `
    -WindowStyle Hidden `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $concurrentOutputPath `
    -RedirectStandardError $concurrentErrorPath
$concurrentCombined = @(
    Get-Content -LiteralPath $concurrentOutputPath -Raw -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $concurrentErrorPath -Raw -ErrorAction SilentlyContinue
) -join [Environment]::NewLine
$concurrentCombined | Write-Host
if ($concurrentProcess.ExitCode -ne 0) {
    throw "Godot paged concurrent-transition smoke exited with $($concurrentProcess.ExitCode)."
}
$concurrentMatch = [regex]::Match(
    $concurrentCombined,
    "(?m)^\[gdspatial-gaussian-concurrent-transition\] PASS (\{.*\})\r?$"
)
if (-not $concurrentMatch.Success) {
    throw "Godot paged concurrent-transition smoke did not emit its JSON PASS marker."
}
$concurrentEvidence = $concurrentMatch.Groups[1].Value | ConvertFrom-Json
$concurrency = $concurrentEvidence.concurrency
$concurrentOvercommit = $concurrentEvidence.overcommit
if (
    [int]$concurrency.active_transition_count -ne 2 -or
    [int]$concurrency.shared_entries_counted_once -lt 1 -or
    [long]$concurrency.device_transition_aggregate.device_peak_bytes -ge
        [long]$concurrency.naive_double_count_sum -or
    [int]$concurrency.device_transition_aggregate.active_transitions -ne 2 -or
    [string]$concurrentOvercommit.status -ne "BUDGET_EXCEEDED" -or
    [bool]$concurrentOvercommit.aggregate.fits -or
    [int]$concurrentOvercommit.aggregate.active_transitions_before -ne 2 -or
    [int]$concurrentOvercommit.active_transition_count_unchanged -ne 2 -or
    [int]$concurrentEvidence.release.active_transition_count -ne 0 -or
    [long]$concurrentEvidence.release.device_peak_bytes -ne 0 -or
    -not [bool]$concurrentEvidence.terminal.terminal_zero
) {
    throw "Godot paged concurrent-transition smoke emitted incomplete Task 5.8 evidence."
}
if ($concurrentCombined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
    throw "Native Gaussian runtime was still live after paged concurrent-transition smoke."
}
if (
    $concurrentCombined.Contains("Vulkan Debug") -or
    $concurrentCombined.Contains("VUID-")
) {
    throw "Godot paged concurrent-transition smoke emitted a Vulkan validation diagnostic."
}

function Invoke-BudgetBoundaryScene {
    param(
        [string]$Scenario,
        [string[]]$UserArguments = @()
    )
    $outputPath = Join-Path `
        $artifactRoot `
        "godot-paged-budget-boundary-$Scenario-output.log"
    $errorPath = Join-Path `
        $artifactRoot `
        "godot-paged-budget-boundary-$Scenario-error.log"
    $arguments = @(
        "--path", $runProject,
        "--audio-driver", "Dummy",
        "--rendering-driver", "vulkan",
        "--rendering-method", "forward_plus",
        "res://paged_budget_boundary_${Scenario}_probe.tscn",
        "--quit-after", "2400"
    )
    if ($UserArguments.Count -gt 0) {
        $arguments += "--"
        $arguments += $UserArguments
    }
    $process = Start-Process `
        -FilePath (Resolve-Path $GodotExecutable) `
        -ArgumentList $arguments `
        -WindowStyle Hidden `
        -Wait `
        -PassThru `
        -RedirectStandardOutput $outputPath `
        -RedirectStandardError $errorPath
    $combined = @(
        Get-Content -LiteralPath $outputPath -Raw -ErrorAction SilentlyContinue
        Get-Content -LiteralPath $errorPath -Raw -ErrorAction SilentlyContinue
    ) -join [Environment]::NewLine
    $combined | Write-Host
    if ($process.ExitCode -ne 0) {
        throw "Godot paged budget-boundary ($Scenario) smoke exited with $($process.ExitCode)."
    }
    $match = [regex]::Match(
        $combined,
        "(?m)^\[gdspatial-gaussian-budget-boundary\] PASS (\{.*\})\r?$"
    )
    if (-not $match.Success) {
        throw "Godot paged budget-boundary ($Scenario) smoke did not emit its JSON PASS marker."
    }
    if ($combined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
        throw "Native Gaussian runtime was still live after paged budget-boundary ($Scenario) smoke."
    }
    if (
        $combined.Contains("Vulkan Debug") -or
        $combined.Contains("VUID-")
    ) {
        throw "Godot paged budget-boundary ($Scenario) smoke emitted a Vulkan validation diagnostic."
    }
    return ($match.Groups[1].Value | ConvertFrom-Json)
}

# The boundary is measured from a real committed transition, then replayed with
# only the two limits moved. The pools are replayed verbatim so the transition
# is byte-identical and the boundary means what it says.
$budgetMeasure = Invoke-BudgetBoundaryScene -Scenario "measure"
$budgetMeasured = $budgetMeasure.measured
if (
    [long]$budgetMeasured.required_device_peak -le 0 -or
    [long]$budgetMeasured.required_transition_reserve -le 0 -or
    [long]$budgetMeasured.pool_sum -gt
        [long]$budgetMeasured.required_device_peak
) {
    throw "Godot paged budget-boundary measure phase produced an unusable boundary."
}
$budgetUserArguments = @(
    "--peak=$([long]$budgetMeasured.required_device_peak)",
    "--reserve=$([long]$budgetMeasured.required_transition_reserve)",
    "--resident=$([long]$budgetMeasured.pool_resident_bytes)",
    "--staging=$([long]$budgetMeasured.pool_staging_bytes)",
    "--quarantine=$([long]$budgetMeasured.pool_quarantined_bytes)",
    "--workspace=$([long]$budgetMeasured.pool_workspace_bytes)"
)
$budgetExact = Invoke-BudgetBoundaryScene `
    -Scenario "exact" -UserArguments $budgetUserArguments
$budgetTotalMinus = Invoke-BudgetBoundaryScene `
    -Scenario "total_minus" -UserArguments $budgetUserArguments
$budgetReserveMinus = Invoke-BudgetBoundaryScene `
    -Scenario "reserve_minus" -UserArguments $budgetUserArguments

if (
    [string]$budgetExact.outcome.decision -ne "admitted_at_exact_boundary" -or
    -not [bool]$budgetExact.outcome.admitted -or
    [long]$budgetExact.outcome.total_headroom_bytes -ne 0 -or
    [long]$budgetExact.outcome.reserve_headroom_bytes -ne 0 -or
    [long]$budgetExact.outcome.observed_device_peak -ne
        [long]$budgetMeasured.required_device_peak
) {
    throw "Godot paged budget-boundary exact phase did not admit at the exact boundary."
}
foreach ($budgetFailure in @($budgetTotalMinus, $budgetReserveMinus)) {
    if (
        [bool]$budgetFailure.outcome.admitted -or
        [string]$budgetFailure.outcome.error_id -ne "BUDGET_EXCEEDED" -or
        -not [bool]$budgetFailure.outcome.prior_usable_set_retained -or
        -not [bool]$budgetFailure.outcome.counters_reconciled_to_pre_request -or
        [int]$budgetFailure.outcome.stable_rejection_frames -lt 3 -or
        -not [bool]$budgetFailure.terminal.terminal_zero
    ) {
        throw "Godot paged budget-boundary failure phase did not reject pre-allocation with a reconciled state."
    }
}
if (
    [string]$budgetTotalMinus.outcome.reduced_limit -ne
        "total_device_budget_bytes" -or
    [string]$budgetReserveMinus.outcome.reduced_limit -ne
        "transition_reserve_limit_bytes"
) {
    throw "Godot paged budget-boundary failure phases did not reduce the two limits independently."
}

$deviceFailureEvidence = [ordered]@{}
foreach ($deviceScenario in @("rebuild", "fatal")) {
    $deviceOutputPath = Join-Path `
        $artifactRoot `
        "godot-paged-device-failure-$deviceScenario-output.log"
    $deviceErrorPath = Join-Path `
        $artifactRoot `
        "godot-paged-device-failure-$deviceScenario-error.log"
    $deviceArguments = @(
        "--path", $runProject,
        "--audio-driver", "Dummy",
        "--rendering-driver", "vulkan",
        "--rendering-method", "forward_plus",
        "res://paged_device_failure_${deviceScenario}_probe.tscn",
        "--quit-after", "1800"
    )
    $deviceProcess = Start-Process `
        -FilePath (Resolve-Path $GodotExecutable) `
        -ArgumentList $deviceArguments `
        -WindowStyle Hidden `
        -Wait `
        -PassThru `
        -RedirectStandardOutput $deviceOutputPath `
        -RedirectStandardError $deviceErrorPath

    $deviceCombined = @(
        Get-Content -LiteralPath $deviceOutputPath -Raw -ErrorAction SilentlyContinue
        Get-Content -LiteralPath $deviceErrorPath -Raw -ErrorAction SilentlyContinue
    ) -join [Environment]::NewLine
    $deviceCombined | Write-Host

    if ($deviceProcess.ExitCode -ne 0) {
        throw "Godot paged device-failure ($deviceScenario) smoke exited with $($deviceProcess.ExitCode)."
    }
    $deviceMatch = [regex]::Match(
        $deviceCombined,
        "(?m)^\[gdspatial-gaussian-device-failure\] PASS (\{.*\})\r?$"
    )
    if (-not $deviceMatch.Success) {
        throw "Godot paged device-failure ($deviceScenario) smoke did not emit its JSON PASS marker."
    }
    $deviceParsed = $deviceMatch.Groups[1].Value | ConvertFrom-Json
    if (
        [string]$deviceParsed.scenario -ne $deviceScenario -or
        -not [bool]$deviceParsed.terminal.terminal_zero -or
        [int]$deviceParsed.terminal.queued_publications -ne 0 -or
        [bool]$deviceParsed.terminal.view_committed
    ) {
        throw "Godot paged device-failure ($deviceScenario) smoke emitted incomplete Task 5.6 evidence."
    }
    if ($deviceScenario -eq "rebuild") {
        if (
            -not [bool]$deviceParsed.rebuild.pages_unchanged -or
            -not [bool]$deviceParsed.rebuild.selection_generation_unchanged -or
            -not [bool]$deviceParsed.rebuild.stream_whole_after_rebuild -or
            [bool]$deviceParsed.rebuild.device_fatal
        ) {
            throw "Godot paged device-failure rebuild smoke did not prove a clean render-target rebuild."
        }
    }
    else {
        if (
            [string]$deviceParsed.fatal.device_fatal_status -ne
                "RENDERING_DEVICE_UNAVAILABLE" -or
            -not [bool]$deviceParsed.fatal.invented_reason_refused -or
            [string]$deviceParsed.fatal.new_admission_actively_refused.status -ne
                "DEVICE_FATAL" -or
            [string]$deviceParsed.fatal.new_admission_actively_refused.device_fatal_status -ne
                "RENDERING_DEVICE_UNAVAILABLE" -or
            [int]$deviceParsed.fatal.new_admission_actively_refused.device_fatal_rejection_count -le 0 -or
            [int]$deviceParsed.fatal.stable_frames -lt 3 -or
            [int]$deviceParsed.fatal.queued_publications -ne 0 -or
            -not [bool]$deviceParsed.reload.latch_cleared_by_explicit_reload -or
            [bool]$deviceParsed.reload.device_fatal_after_reload -or
            -not [bool]$deviceParsed.reload.cleanup.device_fatal_before_reload -or
            -not [bool]$deviceParsed.reload.cleanup.terminal_zero
        ) {
            throw "Godot paged device-failure fatal smoke did not prove a stable unsupported-failure path."
        }
    }
    if ($deviceCombined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
        throw "Native Gaussian runtime was still live after paged device-failure ($deviceScenario) smoke."
    }
    if (
        $deviceCombined.Contains("Vulkan Debug") -or
        $deviceCombined.Contains("VUID-")
    ) {
        throw "Godot paged device-failure ($deviceScenario) smoke emitted a Vulkan validation diagnostic."
    }
    $deviceFailureEvidence[$deviceScenario] = $deviceParsed
}

$workspaceLimitEvidence = [ordered]@{}
foreach ($workspaceScenario in @("accept", "reject")) {
    $workspaceOutputPath = Join-Path `
        $artifactRoot `
        "godot-paged-workspace-limit-$workspaceScenario-output.log"
    $workspaceErrorPath = Join-Path `
        $artifactRoot `
        "godot-paged-workspace-limit-$workspaceScenario-error.log"
    $workspaceArguments = @(
        "--path", $runProject,
        "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
        "--rendering-method", "forward_plus",
        "res://paged_workspace_limit_${workspaceScenario}_probe.tscn",
        "--quit-after", "1400"
    )
    $workspaceProcess = Start-Process `
        -FilePath (Resolve-Path $GodotExecutable) `
        -ArgumentList $workspaceArguments `
        -WindowStyle Hidden `
        -Wait `
        -PassThru `
        -RedirectStandardOutput $workspaceOutputPath `
        -RedirectStandardError $workspaceErrorPath

    $workspaceCombined = @(
        Get-Content -LiteralPath $workspaceOutputPath -Raw -ErrorAction SilentlyContinue
        Get-Content -LiteralPath $workspaceErrorPath -Raw -ErrorAction SilentlyContinue
    ) -join [Environment]::NewLine
    $workspaceCombined | Write-Host

    if ($workspaceProcess.ExitCode -ne 0) {
        throw "Godot paged workspace-limit ($workspaceScenario) smoke exited with $($workspaceProcess.ExitCode)."
    }
    $workspaceMatch = [regex]::Match(
        $workspaceCombined,
        "(?m)^\[gdspatial-gaussian-workspace-limit\] PASS (\{.*\})\r?$"
    )
    if (-not $workspaceMatch.Success) {
        throw "Godot paged workspace-limit ($workspaceScenario) smoke did not emit its JSON PASS marker."
    }
    $parsed = $workspaceMatch.Groups[1].Value | ConvertFrom-Json
    if (
        [string]$parsed.configuration.scenario -ne $workspaceScenario -or
        [int]$parsed.configuration.expected_view_workspace_bytes -le 0 -or
        -not [bool]$parsed.terminal.terminal_zero -or
        [bool]$parsed.terminal.view_committed
    ) {
        throw "Godot paged workspace-limit ($workspaceScenario) smoke emitted incomplete evidence."
    }
    if ($workspaceScenario -eq "accept") {
        if (
            [string]$parsed.outcome.decision -ne "admitted_at_exact_ceiling" -or
            [int]$parsed.configuration.offset_from_expected -ne 0 -or
            [int]$parsed.outcome.accounted_workspace_bytes -ne
                [int]$parsed.outcome.configured_ceiling -or
            [int]$parsed.outcome.headroom_bytes -ne 0 -or
            [int]$parsed.outcome.stream.requested_pairs -ne 4 -or
            [int]$parsed.outcome.stream.admitted_pairs -ne 4 -or
            [int]$parsed.outcome.stream.emitted_pairs -ne 4 -or
            [int]$parsed.outcome.stream.dropped_pairs -ne 0 -or
            [int]$parsed.outcome.stream.flags -ne 0 -or
            [int]$parsed.outcome.workspace_accounting.effective_layout_budget_bytes -le 0 -or
            [int]$parsed.outcome.workspace_accounting.effective_layout_budget_bytes -ne
                [int]$parsed.outcome.workspace_accounting.requested_layout_budget_bytes -or
            [string]$parsed.outcome.workspace_accounting.render_target_format -ne
                "rgba16f+r32f"
        ) {
            throw "Godot paged workspace-limit accept smoke did not admit at the exact ceiling."
        }
    }
    else {
        $acceptedWorkspace = $workspaceLimitEvidence["accept"]
        if (
            [string]$parsed.outcome.decision -ne
                "atomically_rejected_one_byte_below_required_capacity" -or
            [int]$parsed.configuration.offset_from_expected -ne -1 -or
            [int]$parsed.configuration.configured_sort_workspace_bytes_per_view -ne
                ([int]$parsed.configuration.expected_view_workspace_bytes - 1) -or
            [string]$parsed.outcome.error_id -ne
                "GDGS_PAIR_CAPACITY_EXCEEDED" -or
            [int]$parsed.outcome.shortfall_bytes -ne 1 -or
            [int]$parsed.outcome.minimum_usable_workspace_bytes -ne
                [int]$parsed.configuration.expected_view_workspace_bytes -or
            [int]$parsed.outcome.effective_layout_budget_bytes -ne
                ([int]$acceptedWorkspace.outcome.workspace_accounting.effective_layout_budget_bytes - 1) -or
            [int]$parsed.outcome.pair_capacity -ne 3 -or
            [int]$parsed.outcome.requested_pairs -ne 4 -or
            [int]$parsed.outcome.admitted_pairs -ne 0 -or
            [int]$parsed.outcome.emitted_pairs -ne 0 -or
            [int]$parsed.outcome.rejected_pairs -ne 4 -or
            [int]$parsed.outcome.flags -eq 0 -or
            [int]$parsed.outcome.rejection_frames -lt 3 -or
            [bool]$parsed.outcome.view_committed
        ) {
            throw "Godot paged workspace-limit reject smoke did not atomically reject one byte below the required pair capacity."
        }
    }
    if ($workspaceCombined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
        throw "Native Gaussian runtime was still live after paged workspace-limit ($workspaceScenario) smoke."
    }
    if (
        $workspaceCombined.Contains("Vulkan Debug") -or
        $workspaceCombined.Contains("VUID-")
    ) {
        throw "Godot paged workspace-limit ($workspaceScenario) smoke emitted a Vulkan validation diagnostic."
    }
    $workspaceLimitEvidence[$workspaceScenario] = $parsed
}

$fragmentationOutputPath = Join-Path $artifactRoot "godot-paged-fragmentation-output.log"
$fragmentationErrorPath = Join-Path $artifactRoot "godot-paged-fragmentation-error.log"
$fragmentationArguments = @(
    "--path", $runProject,
    "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "res://paged_fragmentation_probe.tscn",
    "--quit-after", "1000"
)

$fragmentationProcess = Start-Process `
    -FilePath (Resolve-Path $GodotExecutable) `
    -ArgumentList $fragmentationArguments `
    -WindowStyle Hidden `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $fragmentationOutputPath `
    -RedirectStandardError $fragmentationErrorPath

$fragmentationCombined = @(
    Get-Content -LiteralPath $fragmentationOutputPath -Raw -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $fragmentationErrorPath -Raw -ErrorAction SilentlyContinue
) -join [Environment]::NewLine
$fragmentationCombined | Write-Host

if ($fragmentationProcess.ExitCode -ne 0) {
    throw "Godot paged-fragmentation smoke exited with $($fragmentationProcess.ExitCode)."
}
if (-not $fragmentationCombined.Contains("[gdspatial-gaussian-paged-fragmentation] PASS")) {
    throw "Godot paged-fragmentation smoke did not emit its PASS marker."
}
if ($fragmentationCombined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
    throw "Native Gaussian runtime was still live after paged-fragmentation smoke."
}
if (
    $fragmentationCombined.Contains("ERROR:") -or
    $fragmentationCombined.Contains("Vulkan Debug")
) {
    throw "Godot paged-fragmentation smoke emitted an error or Vulkan validation diagnostic."
}

$budgetLimitsOutputPath = Join-Path $artifactRoot "godot-paged-budget-limits-output.log"
$budgetLimitsErrorPath = Join-Path $artifactRoot "godot-paged-budget-limits-error.log"
$budgetLimitsArguments = @(
    "--path", $runProject,
    "--audio-driver", "Dummy",
    "--rendering-driver", "vulkan",
    "--rendering-method", "forward_plus",
    "res://paged_budget_limits_probe.tscn",
    "--quit-after", "1000"
)

$budgetLimitsProcess = Start-Process `
    -FilePath (Resolve-Path $GodotExecutable) `
    -ArgumentList $budgetLimitsArguments `
    -WindowStyle Hidden `
    -Wait `
    -PassThru `
    -RedirectStandardOutput $budgetLimitsOutputPath `
    -RedirectStandardError $budgetLimitsErrorPath

$budgetLimitsCombined = @(
    Get-Content -LiteralPath $budgetLimitsOutputPath -Raw -ErrorAction SilentlyContinue
    Get-Content -LiteralPath $budgetLimitsErrorPath -Raw -ErrorAction SilentlyContinue
) -join [Environment]::NewLine
$budgetLimitsCombined | Write-Host

if ($budgetLimitsProcess.ExitCode -ne 0) {
    throw "Godot paged-budget-limits smoke exited with $($budgetLimitsProcess.ExitCode)."
}
if (-not $budgetLimitsCombined.Contains("[gdspatial-gaussian-paged-budget-limits] PASS")) {
    throw "Godot paged-budget-limits smoke did not emit its PASS marker."
}
if ($budgetLimitsCombined.Contains("GDSPATIAL_GAUSSIAN_RUNTIME_LIVE")) {
    throw "Native Gaussian runtime was still live after paged-budget-limits smoke."
}
if (
    $budgetLimitsCombined.Contains("ERROR:") -or
    $budgetLimitsCombined.Contains("Vulkan Debug")
) {
    throw "Godot paged-budget-limits smoke emitted an error or Vulkan validation diagnostic."
}

$logEvidence = @(
    Get-ChildItem -LiteralPath $artifactRoot -File -Filter "*.log" |
        Sort-Object Name |
        ForEach-Object {
            [ordered]@{
                name = $_.Name
                bytes = $_.Length
                sha256 = (
                    Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256
                ).Hash.ToLowerInvariant()
            }
        }
)
$task52Evidence = [ordered]@{
    schema = "gdspatial-gaussian-task-5-2-evidence-v1"
    decision = "PASS"
    godot = [ordered]@{
        executable = (Resolve-Path $GodotExecutable).Path
        rendering_driver = "vulkan"
        rendering_method = "forward_plus"
    }
    extension = [ordered]@{
        source = (Resolve-Path $ExtensionBinary).Path
        sha256 = (
            Get-FileHash -LiteralPath $ExtensionBinary -Algorithm SHA256
        ).Hash.ToLowerInvariant()
    }
    requirements = [ordered]@{
        delayed_required_child_upload = "PASS"
        failed_required_child_upload = "PASS"
        parent_submitted_every_frame = "PASS"
        atomic_successful_replacement = "PASS"
        stable_failure_without_retry_churn = "PASS"
        terminal_zero_both_traces = "PASS"
        fatal_diagnostics = 0
    }
    scenarios = [ordered]@{
        delayed = $fallbackEvidence["delayed"]
        failed = $fallbackEvidence["failed"]
    }
    logs = $logEvidence
}
$task52EvidencePath = Join-Path `
    $artifactRoot `
    "task-5-2-replacement-fallback-evidence.json"
$task52Json = $task52Evidence | ConvertTo-Json -Depth 100
[System.IO.File]::WriteAllText(
    $task52EvidencePath,
    $task52Json,
    [System.Text.UTF8Encoding]::new($false)
)
$task53Evidence = [ordered]@{
    schema = "gdspatial-gaussian-task-5-3-evidence-v1"
    decision = "PASS"
    godot = [ordered]@{
        executable = (Resolve-Path $GodotExecutable).Path
        rendering_driver = "vulkan"
        rendering_method = "forward_plus"
    }
    extension = [ordered]@{
        source = (Resolve-Path $ExtensionBinary).Path
        sha256 = (
            Get-FileHash -LiteralPath $ExtensionBinary -Algorithm SHA256
        ).Hash.ToLowerInvariant()
    }
    requirements = [ordered]@{
        exactly_one_frame_boundary_switch = "PASS"
        every_drawn_frame_observed = "PASS"
        visibility_stream_nonempty_every_frame = "PASS"
        fixed_pixel_alpha_nonzero_every_frame = "PASS"
        zero_partial_or_mixed_page_sets = "PASS"
        parent_retirement_submission_correlated = "PASS"
        parent_physical_state_held_through_last_read = "PASS"
        completion_ages_1_through_4_observed = "PASS"
        retirement_telemetry_exactly_once = "PASS"
        terminal_zero = "PASS"
        fatal_diagnostics = 0
    }
    scenario = $visibilityEvidence
    logs = @(
        $logEvidence |
            Where-Object {
                $_.name -like "*replacement-visibility*"
            }
    )
}
$task53EvidencePath = Join-Path `
    $artifactRoot `
    "task-5-3-replacement-visibility-evidence.json"
$task53Json = $task53Evidence | ConvertTo-Json -Depth 100
[System.IO.File]::WriteAllText(
    $task53EvidencePath,
    $task53Json,
    [System.Text.UTF8Encoding]::new($false)
)
$task54Evidence = [ordered]@{
    schema = "gdspatial-gaussian-task-5-4-evidence-v1"
    decision = "PASS"
    godot = [ordered]@{
        executable = (Resolve-Path $GodotExecutable).Path
        rendering_driver = "vulkan"
        rendering_method = "forward_plus"
    }
    extension = [ordered]@{
        source = (Resolve-Path $ExtensionBinary).Path
        sha256 = (
            Get-FileHash -LiteralPath $ExtensionBinary -Algorithm SHA256
        ).Hash.ToLowerInvariant()
    }
    requirements = [ordered]@{
        two_simultaneous_committed_views = "PASS"
        resident_page_count_equals_one_view = "PASS"
        resident_bytes_equal_one_view = "PASS"
        shared_immutable_page_counted_once = "PASS"
        views_share_the_same_page_set = "PASS"
        views_have_disjoint_visible_references = "PASS"
        views_have_distinct_overlap_streams = "PASS"
        per_view_overlap_stream_whole = "PASS"
        views_have_separate_workspaces = "PASS"
        first_commit_creates_no_transition = "PASS"
        existing_per_view_workspace_branch_exercised_by_replacement = "PASS"
        replacement_leaves_other_view_generation_untouched = "PASS"
        views_have_separate_generations = "PASS"
        terminal_zero = "PASS"
        fatal_diagnostics = 0
    }
    scenario = $multiviewEvidence
    logs = @(
        $logEvidence |
            Where-Object {
                $_.name -like "*paged-multiview*"
            }
    )
}
$task54EvidencePath = Join-Path `
    $artifactRoot `
    "task-5-4-multiview-evidence.json"
$task54Json = $task54Evidence | ConvertTo-Json -Depth 100
[System.IO.File]::WriteAllText(
    $task54EvidencePath,
    $task54Json,
    [System.Text.UTF8Encoding]::new($false)
)
$task55Evidence = [ordered]@{
    schema = "gdspatial-gaussian-task-5-5-evidence-v1"
    decision = "PASS"
    godot = [ordered]@{
        executable = (Resolve-Path $GodotExecutable).Path
        rendering_driver = "vulkan"
        rendering_method = "forward_plus"
    }
    extension = [ordered]@{
        source = (Resolve-Path $ExtensionBinary).Path
        sha256 = (
            Get-FileHash -LiteralPath $ExtensionBinary -Algorithm SHA256
        ).Hash.ToLowerInvariant()
    }
    requirements = [ordered]@{
        gates_derived_from_approved_budget = "PASS"
        derived_gates_match_frozen_contract = "PASS"
        third_view_rejected_predictably = "PASS"
        rejection_adds_no_resident_bytes = "PASS"
        rejection_leaves_existing_views_untouched = "PASS"
        rejection_creates_no_partial_view = "PASS"
        surviving_views_still_render = "PASS"
        workspace_admitted_at_exact_ceiling = "PASS"
        workspace_rejected_one_byte_below = "PASS"
        workspace_boundary_distinct_from_view_limit = "PASS"
        deferred_cleanup_blocks_unaccounted_workspace_overlap = "PASS"
        immediate_reload_recovers_after_async_cleanup = "PASS"
        terminal_zero_all_scenarios = "PASS"
        fatal_diagnostics = 0
    }
    active_view_limit = $viewLimitEvidence
    workspace_limit = [ordered]@{
        accept = $workspaceLimitEvidence["accept"]
        reject = $workspaceLimitEvidence["reject"]
    }
    deferred_cleanup = $deferredCleanupEvidence
    logs = @(
        $logEvidence |
            Where-Object {
                $_.name -like "*paged-view-limit*" -or
                $_.name -like "*paged-workspace-limit*" -or
                $_.name -like "*paged-deferred-cleanup*"
            }
    )
}
$task55EvidencePath = Join-Path `
    $artifactRoot `
    "task-5-5-view-and-workspace-limit-evidence.json"
$task55Json = $task55Evidence | ConvertTo-Json -Depth 100
[System.IO.File]::WriteAllText(
    $task55EvidencePath,
    $task55Json,
    [System.Text.UTF8Encoding]::new($false)
)
$task57Evidence = [ordered]@{
    schema = "gdspatial-gaussian-task-5-7-evidence-v1"
    decision = "PASS"
    godot = [ordered]@{
        executable = (Resolve-Path $GodotExecutable).Path
        rendering_driver = "vulkan"
        rendering_method = "forward_plus"
    }
    extension = [ordered]@{
        source = (Resolve-Path $ExtensionBinary).Path
        sha256 = (
            Get-FileHash -LiteralPath $ExtensionBinary -Algorithm SHA256
        ).Hash.ToLowerInvariant()
    }
    requirements = [ordered]@{
        boundary_measured_from_a_real_transition = "PASS"
        pools_replayed_verbatim_across_phases = "PASS"
        exact_boundary_admits = "PASS"
        zero_total_headroom_at_exact_boundary = "PASS"
        zero_reserve_headroom_at_exact_boundary = "PASS"
        total_minus_one_byte_rejected = "PASS"
        reserve_minus_one_byte_rejected = "PASS"
        limits_reduced_independently = "PASS"
        rejection_is_pre_allocation = "PASS"
        prior_usable_set_retained = "PASS"
        counters_reconciled_to_pre_request = "PASS"
        terminal_zero_all_phases = "PASS"
        fatal_diagnostics = 0
    }
    measured = $budgetMeasured
    exact = $budgetExact
    total_minus = $budgetTotalMinus
    reserve_minus = $budgetReserveMinus
    logs = @(
        $logEvidence |
            Where-Object {
                $_.name -like "*paged-budget-boundary*"
            }
    )
}
$task57EvidencePath = Join-Path `
    $artifactRoot `
    "task-5-7-budget-boundary-evidence.json"
$task57Json = $task57Evidence | ConvertTo-Json -Depth 100
[System.IO.File]::WriteAllText(
    $task57EvidencePath,
    $task57Json,
    [System.Text.UTF8Encoding]::new($false)
)
$task58Evidence = [ordered]@{
    schema = "gdspatial-gaussian-task-5-8-evidence-v1"
    decision = "PASS"
    godot = [ordered]@{
        executable = (Resolve-Path $GodotExecutable).Path
        rendering_driver = "vulkan"
        rendering_method = "forward_plus"
    }
    extension = [ordered]@{
        source = (Resolve-Path $ExtensionBinary).Path
        sha256 = (
            Get-FileHash -LiteralPath $ExtensionBinary -Algorithm SHA256
        ).Hash.ToLowerInvariant()
    }
    requirements = [ordered]@{
        two_worlds_two_views_two_tilesets_overlap = "PASS"
        admitted_through_one_atomic_aggregate = "PASS"
        shared_physical_page_counted_once = "PASS"
        per_view_workspaces_counted_separately = "PASS"
        second_request_saw_the_first = "PASS"
        overcommit_refused_against_live_aggregate = "PASS"
        rejection_left_active_set_unchanged = "PASS"
        aggregate_drains_on_release = "PASS"
        terminal_zero = "PASS"
        fatal_diagnostics = 0
    }
    scenario = $concurrentEvidence
    logs = @(
        $logEvidence |
            Where-Object {
                $_.name -like "*paged-concurrent-transition*"
            }
    )
}
$task58EvidencePath = Join-Path `
    $artifactRoot `
    "task-5-8-concurrent-transition-evidence.json"
$task58Json = $task58Evidence | ConvertTo-Json -Depth 100
[System.IO.File]::WriteAllText(
    $task58EvidencePath,
    $task58Json,
    [System.Text.UTF8Encoding]::new($false)
)
Write-Host (
    "[gdspatial-gaussian-runtime-matrix] PASS task_5_2=$task52EvidencePath task_5_3=$task53EvidencePath task_5_4=$task54EvidencePath task_5_5=$task55EvidencePath task_5_7=$task57EvidencePath task_5_8=$task58EvidencePath"
)
