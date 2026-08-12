[CmdletBinding()]
param([string]$CMakeExecutable = "cmake")

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$manifestPath = Join-Path $repositoryRoot "native\contracts\spatial-core-telemetry-contract.json"
$headerPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_telemetry.h"
$sourcePath = Join-Path $repositoryRoot "native\src\core\spatial_telemetry.cpp"
$testPath = Join-Path $repositoryRoot "native\tests\spatial_telemetry_test.cpp"
$processHeaderPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_process_services.h"
$processSourcePath = Join-Path $repositoryRoot "native\src\core\spatial_process_services.cpp"
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\spatial-telemetry-contract"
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
Assert-Condition ($manifest.schema_version -eq "gdspatial-spatial-telemetry-contract-v1") "Unexpected telemetry schema."
Assert-Condition ($manifest.contract_id -eq "gdspatial.core.telemetry.internal.v1") "Unexpected telemetry identity."
Assert-Condition ($manifest.status -eq "technical_preview_internal_contract") "Telemetry must remain internal technical preview."
Assert-Condition ($manifest.public_classdb_api -eq $false) "Telemetry entered public ClassDB."
Assert-Condition ($manifest.scope -eq "process") "Telemetry left process scope."
Assert-Condition ($manifest.producer_threading -eq "concurrent_numeric_enum_only") "Telemetry producer contract changed."
Assert-Condition ($manifest.snapshot_threading -eq "concurrent_copy") "Telemetry snapshot contract changed."
Assert-Condition ($manifest.payload_policy.arbitrary_text_fields_allowed -eq $false) "Telemetry accepts arbitrary text."
Assert-Condition ($manifest.payload_policy.uri_fields_allowed -eq $false) "Telemetry accepts URI fields."
Assert-Condition ($manifest.payload_policy.header_fields_allowed -eq $false) "Telemetry accepts header fields."
Assert-Condition ($manifest.payload_policy.query_fields_allowed -eq $false) "Telemetry accepts query fields."
Assert-Condition ($manifest.payload_policy.authorization_values_allowed -eq $false) "Telemetry accepts authorization values."
Assert-Condition ($manifest.payload_policy.configured_secret_values_allowed -eq $false) "Telemetry accepts configured secrets."
Assert-Condition ((@($manifest.structured_domains) -join ",") -eq "ownership,request,cache,tile_state,budget,cancellation,retry,timing,error") "Telemetry domain registry changed."
Assert-Condition ((@($manifest.stable_error_categories) -join ",") -eq "INVALID_INPUT,UNSUPPORTED_CONTENT,BUDGET_FAILURE,NETWORK_FAILURE,MISSING_FEATURE,DEVICE_FAILURE,SECURITY_POLICY,RESOURCE_LIMIT,CANCELLED,INTERNAL_FAILURE") "Stable error registry changed."
Assert-Condition ($manifest.composition_authority.ownership -eq "process_ownership_registry") "Ownership telemetry authority changed."
Assert-Condition ($manifest.composition_authority.request_cache_retry -eq "process_accessor_snapshots") "Accessor telemetry authority changed."
Assert-Condition ($manifest.composition_authority.budget -eq "device_world_view_budget_coordinators") "Budget telemetry authority changed."
Assert-Condition ($manifest.composition_authority.tile_state_cancellation_timing_error -eq "registered_core_and_feature_producers") "Feature telemetry authority changed."
Assert-Condition ($manifest.composition_authority.duplicate_accounting_allowed -eq $false) "Duplicate telemetry accounting was enabled."
Assert-Condition ($manifest.timing_unit -eq "nanoseconds") "Telemetry timing unit changed."
Assert-Condition ([long]$manifest.limits.max_recent_error_events -eq 4096) "Recent-error bound changed."
Assert-Condition ([long]$manifest.limits.max_single_timing_nanoseconds -eq 604800000000000) "Timing bound changed."
Assert-Condition ($manifest.overflow_policy -eq "reject_without_partial_mutation") "Telemetry overflow policy changed."
Assert-Condition ($manifest.error_retention_policy -eq "bounded_drop_oldest_with_counter") "Telemetry retention policy changed."
Assert-Condition ($manifest.test_target -eq "gdspatial_telemetry_test") "Telemetry test target changed."

foreach ($path in @($headerPath, $sourcePath, $testPath, $processHeaderPath, $processSourcePath)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Telemetry artifact is missing: $path"
}
$header = Get-Content -LiteralPath $headerPath -Raw -Encoding utf8
$source = Get-Content -LiteralPath $sourcePath -Raw -Encoding utf8
$test = Get-Content -LiteralPath $testPath -Raw -Encoding utf8
$processHeader = Get-Content -LiteralPath $processHeaderPath -Raw -Encoding utf8
$processSource = Get-Content -LiteralPath $processSourcePath -Raw -Encoding utf8

foreach ($required in @(
    "SpatialTelemetryCounter", "SpatialTelemetryGauge", "SpatialTelemetryStage",
    "SpatialTelemetryErrorCategory", "SpatialTelemetryTiming",
    "SpatialTelemetryErrorEvent", "SpatialTelemetrySnapshot",
    "add_counter", "set_gauge", "record_timing", "record_error"
)) {
    Assert-Condition ($header.Contains($required)) "Telemetry header marker is missing: $required"
}
foreach ($required in @(
    "concurrent_numeric_enum_only", "no_text_uri_header_query_authorization_or_configured_secret_fields",
    "reject_without_partial_mutation", "bounded_drop_oldest_with_counter",
    "std::scoped_lock", "recent_errors.pop_front()", "dropped_error_events"
)) {
    Assert-Condition ($source.Contains($required)) "Telemetry implementation marker is missing: $required"
}
foreach ($forbidden in @("godot::", "Cesium", "Authorization", "credential_partition", "query_value")) {
    Assert-Condition (-not $source.Contains($forbidden)) "Neutral telemetry implementation acquired a secret-bearing or runtime authority: $forbidden"
}
foreach ($required in @(
    "concurrent producers reconcile counters and timings exactly",
    "numeric/enum-only diagnostic serialization excludes all secret values",
    "network, device and missing-feature categories cannot collapse",
    "counter overflow is rejected without mutation",
    "recent error retention is bounded and reports drops"
)) {
    Assert-Condition ($test.Contains($required)) "Telemetry fixture is missing: $required"
}
Assert-Condition ($processHeader.Contains("SpatialTelemetry& telemetry()")) "Process services do not expose the shared telemetry producer."
Assert-Condition ($processHeader.Contains("SpatialTelemetrySnapshot telemetry_snapshot()")) "Process services do not expose the composed snapshot."
foreach ($required in @(
    "godot_res_asset_accessor_snapshot", "godot_http_asset_accessor_snapshot",
    "SpatialTelemetryGauge::owner_tileset", "SpatialTelemetryCounter::retry",
    "SpatialTelemetryGauge::physical_gpu_committed_bytes",
    "SpatialTelemetryGauge::view_workspace_peak_bytes"
)) {
    Assert-Condition ($processSource.Contains($required)) "Process telemetry composition marker is missing: $required"
}

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
try {
    & $CMakeExecutable -S $nativeSource -B $buildRoot -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
    if ($LASTEXITCODE -ne 0) {
        throw "Telemetry contract configure failed."
    }

    $graph = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $buildRoot "gdspatial-target-graph.txt") -Encoding utf8) {
        $pair = $line.Split("=", 2)
        if ($pair.Count -eq 2) {
            $graph[$pair[0]] = $pair[1]
        }
    }
    Assert-Condition ($graph["telemetry_id"] -eq $manifest.contract_id) "Target graph telemetry identity changed."
    Assert-Condition ($graph["telemetry_scope"] -eq "process") "Target graph telemetry scope changed."
    Assert-Condition ($graph["telemetry_producers"] -eq "concurrent_numeric_enum_only") "Target graph producer contract changed."
    Assert-Condition ($graph["telemetry_payload_fields"] -eq "fixed_enums_and_uint64_only") "Target graph payload contract changed."
    Assert-Condition ($graph["telemetry_arbitrary_text"] -eq "OFF") "Target graph enabled arbitrary text."
    Assert-Condition ($graph["telemetry_uri_header_query_secret_fields"] -eq "OFF") "Target graph enabled secret-bearing fields."
    Assert-Condition ($graph["telemetry_domains"] -eq "ownership,request,cache,tile_state,budget,cancellation,retry,timing,error") "Target graph telemetry domains changed."
    Assert-Condition ($graph["telemetry_composition"] -eq "ownership_registry,accessor_snapshots,budget_coordinators,registered_producers") "Target graph composition authority changed."
    Assert-Condition ($graph["telemetry_duplicate_accounting"] -eq "OFF") "Target graph enabled duplicate accounting."
    Assert-Condition ($graph["telemetry_timing_unit"] -eq "nanoseconds") "Target graph timing unit changed."
    Assert-Condition ($graph["telemetry_max_recent_errors"] -eq "4096") "Target graph recent-error bound changed."
    Assert-Condition ($graph["telemetry_max_timing_ns"] -eq "604800000000000") "Target graph timing bound changed."
    Assert-Condition ($graph["telemetry_error_retention"] -eq "bounded_drop_oldest_with_counter") "Target graph retention policy changed."
    Assert-Condition ($graph["telemetry_test_target"] -eq "gdspatial_telemetry_test") "Contract-only graph omitted telemetry test."

    & $CMakeExecutable --build $buildRoot --target gdspatial_telemetry_test
    if ($LASTEXITCODE -ne 0) {
        throw "Telemetry contract test build failed."
    }
    & ctest --test-dir $buildRoot -R "^gdspatial_telemetry$" --output-on-failure
    if ($LASTEXITCODE -ne 0) {
        throw "Telemetry contract test failed."
    }
}
finally {
    if (Test-Path -LiteralPath $runRoot) {
        $resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
        $resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
        if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove unexpected telemetry validation directory: $resolvedRunRoot"
        }
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force
    }
}

Write-Host "[gdspatial-telemetry-contract] PASS ($checks checks; structured domains, stable categories, secret-free payload)"
