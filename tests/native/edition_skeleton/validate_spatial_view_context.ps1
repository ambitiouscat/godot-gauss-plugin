[CmdletBinding()]
param([string]$CMakeExecutable = "cmake")

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$manifestPath = Join-Path $repositoryRoot "native\contracts\spatial-core-view-context-contract.json"
$headerPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_view_context.h"
$sourcePath = Join-Path $repositoryRoot "native\src\core\spatial_view_context.cpp"
$processHeaderPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_process_services.h"
$processSourcePath = Join-Path $repositoryRoot "native\src\core\spatial_process_services.cpp"
$testPath = Join-Path $repositoryRoot "native\tests\spatial_view_context_test.cpp"
$godotSmokePath = Join-Path $repositoryRoot "native\tests\godot_process_services_smoke.cpp"
$runnerPath = Join-Path $repositoryRoot "tests\native\edition_skeleton\run_process_services_smoke.ps1"
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\spatial-view-context-contract"
$runRoot = Join-Path $artifactParent ([Guid]::NewGuid().ToString("N").Substring(0, 12))
$buildRoot = Join-Path $runRoot "build"
$checks = 0

function Assert-Condition {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) {
        throw $Message
    }
    $script:checks++
}

$manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding utf8 | ConvertFrom-Json
Assert-Condition ($manifest.schema_version -eq "gdspatial-spatial-view-context-contract-v1") "Unexpected view-context schema."
Assert-Condition ($manifest.contract_id -eq "gdspatial.core.view_context.internal.v1") "Unexpected view-context identity."
Assert-Condition ($manifest.status -eq "technical_preview_internal_contract") "View context must remain internal technical preview."
Assert-Condition ($manifest.public_classdb_api -eq $false) "View context entered public ClassDB early."
Assert-Condition ($manifest.mutation_thread -eq "godot_main_thread") "View-context mutation thread changed."
Assert-Condition ($manifest.registration -eq "explicit_camera_and_viewport") "View registration became implicit."
Assert-Condition ((@($manifest.source_kinds) -join ",") -eq "runtime_camera,editor_camera") "Runtime/editor view coverage changed."
Assert-Condition ($manifest.absence_policy.observable_state -eq "NO_VALID_VIEW") "No-view state changed."
Assert-Condition ($manifest.absence_policy.view_driven_requests -eq $false) "No-view state can submit view requests."
Assert-Condition ($manifest.absence_policy.default_camera_fallback -eq $false) "Default camera fallback was enabled."
Assert-Condition ($manifest.sharing.resident_immutable_content -eq $true) "Immutable resident content cannot be shared."
Assert-Condition ($manifest.sharing.selected_sets -eq $false) "Selected sets became shareable across views."
Assert-Condition ($manifest.sharing.workspace -eq $false) "Workspace became shareable across views."
Assert-Condition ($manifest.authority.cesium_selection_algorithm -eq $false) "View context acquired Cesium selection authority."
Assert-Condition ($manifest.authority.readiness_publication -eq $false) "View context acquired readiness publication authority."
Assert-Condition ($manifest.authority.resident_content -eq $false) "View context acquired resident content."
Assert-Condition ($manifest.authority.rendering_device_allocations -eq $false) "View context acquired RenderingDevice allocations."
Assert-Condition ($manifest.authority.scene_tree -eq $false) "View context acquired SceneTree ownership."
Assert-Condition ([long]$manifest.limits.max_selected_content_per_view -eq 1048576) "Selected-content bound changed."
Assert-Condition ($manifest.test_target -eq "gdspatial_view_context_test") "View-context test target changed."

foreach ($path in @(
    $headerPath, $sourcePath, $processHeaderPath, $processSourcePath,
    $testPath, $godotSmokePath, $runnerPath
)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "View-context artifact is missing: $path"
}

$header = Get-Content -LiteralPath $headerPath -Raw -Encoding utf8
$source = Get-Content -LiteralPath $sourcePath -Raw -Encoding utf8
$processHeader = Get-Content -LiteralPath $processHeaderPath -Raw -Encoding utf8
$processSource = Get-Content -LiteralPath $processSourcePath -Raw -Encoding utf8
$test = Get-Content -LiteralPath $testPath -Raw -Encoding utf8
$godotSmoke = Get-Content -LiteralPath $godotSmokePath -Raw -Encoding utf8
$runner = Get-Content -LiteralPath $runnerPath -Raw -Encoding utf8

foreach ($required in @(
    "runtime_camera", "editor_camera", "no_valid_input", "workspace_denied",
    "update_input", "clear_input", "begin_frame", "replace_selected_set",
    "finish_shutdown", "feature_workspace_drained", "no_view_frames"
)) {
    Assert-Condition ($header.Contains($required)) "View-context header marker is missing: $required"
}
foreach ($required in @(
    "make_spatial_view_workspace_identity", "SpatialBudgetCategory::view_workspace",
    "SpatialBudgetFailureMode::throttle", "finite_matrix", "selected_sets.clear()",
    "GDSPATIAL_VIEW_CONTEXT_MAX_SELECTED_CONTENT", "NO_VALID_VIEW"
)) {
    Assert-Condition ($source.Contains($required)) "View-context implementation marker is missing: $required"
}
foreach ($forbidden in @(
    "RenderingDevice", "RenderingServer", "Camera3D", "Viewport", "Cesium3DTilesSelection",
    "updateView", "loadTiles", "std::thread", "get_viewport", "get_camera_3d"
)) {
    Assert-Condition (-not $source.Contains($forbidden)) "Renderer-neutral view context acquired forbidden authority: $forbidden"
}
foreach ($required in @("register_view", "remove_view", "make_view_context", "view_snapshot")) {
    Assert-Condition ($processHeader.Contains($required)) "Process view API marker is missing: $required"
    Assert-Condition ($processSource.Contains($required)) "Process view implementation marker is missing: $required"
}
foreach ($required in @(
    "absence of a registered camera input is observable",
    "selected sets do not overwrite one another",
    "mutating one camera invalidates only that view selection",
    "one view budget denial does not poison another view",
    "view accounting reconciles to exact zero"
)) {
    Assert-Condition ($test.Contains($required)) "View-context fixture is missing: $required"
}
foreach ($required in @(
    "Camera3D", "SubViewport", "runtime_camera", "editor_camera",
    "views_independent_", "begin_frame", "no_valid_view", "registered_views == 2"
)) {
    Assert-Condition ($godotSmoke.Contains($required)) "Godot multi-view smoke marker is missing: $required"
}
Assert-Condition ($runner.Contains("views=2-independent no_view=observable")) "Godot runner omitted the two-view marker."
Assert-Condition ($runner.Contains("--gpu-validation")) "Godot multi-view smoke omitted Vulkan validation."

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
try {
    & $CMakeExecutable -S $nativeSource -B $buildRoot -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
    if ($LASTEXITCODE -ne 0) {
        throw "View-context contract configure failed."
    }

    $graph = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $buildRoot "gdspatial-target-graph.txt") -Encoding utf8) {
        $pair = $line.Split("=", 2)
        if ($pair.Count -eq 2) {
            $graph[$pair[0]] = $pair[1]
        }
    }
    Assert-Condition ($graph["view_context_id"] -eq $manifest.contract_id) "Target graph view identity changed."
    Assert-Condition ($graph["view_context_registration"] -eq "explicit_camera_and_viewport") "Target graph view registration changed."
    Assert-Condition ($graph["view_context_sources"] -eq "runtime_camera,editor_camera") "Target graph view sources changed."
    Assert-Condition ($graph["view_context_no_view_state"] -eq "NO_VALID_VIEW") "Target graph no-view state changed."
    Assert-Condition ($graph["view_context_default_camera_fallback"] -eq "OFF") "Target graph enabled camera fallback."
    Assert-Condition ($graph["view_context_workspace_sharing"] -eq "OFF") "Target graph enabled workspace sharing."
    Assert-Condition ($graph["view_context_selected_set_sharing"] -eq "OFF") "Target graph enabled selected-set sharing."
    Assert-Condition ([long]$graph["view_context_max_selected_content"] -eq 1048576) "Target graph selected-content bound changed."
    Assert-Condition ($graph["view_context_test_target"] -eq "gdspatial_view_context_test") "Contract-only graph omitted the view test target."
}
finally {
    if (Test-Path -LiteralPath $runRoot) {
        $resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
        $resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
        if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove unexpected view-context validation directory: $resolvedRunRoot"
        }
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force
    }
}

Write-Host "[gdspatial-view-context-contract] PASS ($checks checks; explicit runtime/editor views)"
