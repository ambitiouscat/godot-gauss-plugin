[CmdletBinding()]
param([string]$CMakeExecutable = "cmake")

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$manifestPath = Join-Path $repositoryRoot "native\contracts\spatial-core-accessor-router-contract.json"
$headerPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_asset_accessor_router.h"
$sourcePath = Join-Path $repositoryRoot "native\src\core\spatial_asset_accessor_router.cpp"
$testPath = Join-Path $repositoryRoot "native\tests\spatial_asset_accessor_router_test.cpp"
$instanceTestPath = Join-Path $repositoryRoot "native\tests\spatial_tileset_instance_test.cpp"
$pckSmokePath = Join-Path $repositoryRoot "native\tests\godot_pck_accessor_smoke.cpp"
$httpSmokePath = Join-Path $repositoryRoot "native\tests\godot_http_accessor_smoke.cpp"
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\spatial-accessor-router"
$runRoot = Join-Path $artifactParent ([Guid]::NewGuid().ToString("N"))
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
Assert-Condition ($manifest.schema_version -eq "gdspatial-spatial-accessor-router-contract-v1") "Unexpected accessor router schema."
Assert-Condition ($manifest.contract_id -eq "gdspatial.core.asset_accessor_router.internal.v1") "Unexpected accessor router identity."
Assert-Condition ($manifest.status -eq "technical_preview_internal_contract") "Accessor router must remain internal technical preview."
Assert-Condition ($manifest.public_classdb_api -eq $false) "Accessor router entered public ClassDB."
Assert-Condition ((@($manifest.production_schemes) -join ",") -eq "res,https") "Production schemes changed."
Assert-Condition ($manifest.loopback_http_policy -eq "delegated_to_reviewed_remote_backend") "Loopback HTTP policy moved into the router."
Assert-Condition ($manifest.request_forwarding -eq "method_url_headers_payload_unchanged") "Router request forwarding changed."
Assert-Condition ($manifest.ownership.raw_cache -eq $false) "Router acquired raw-cache ownership."
Assert-Condition ($manifest.ownership.credentials -eq $false) "Router acquired credential ownership."
Assert-Condition ($manifest.ownership.transport_security_policy -eq $false) "Router acquired transport policy."
Assert-Condition ($manifest.ownership.process_services -eq $false) "Router acquired process services."
Assert-Condition ((@($manifest.stable_rejections) -join ",") -eq "GDSPATIAL_ROUTER_SCHEME_NOT_ALLOWED,GDSPATIAL_ROUTER_BACKEND_UNAVAILABLE") "Router stable errors changed."
Assert-Condition ($manifest.test_target -eq "gdspatial_asset_accessor_router_test") "Router test target changed."

foreach ($path in @($headerPath, $sourcePath, $testPath, $instanceTestPath, $pckSmokePath, $httpSmokePath)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Accessor router artifact is missing: $path"
}

$headerText = Get-Content -LiteralPath $headerPath -Raw -Encoding utf8
$sourceText = Get-Content -LiteralPath $sourcePath -Raw -Encoding utf8
$testText = Get-Content -LiteralPath $testPath -Raw -Encoding utf8
$instanceTestText = Get-Content -LiteralPath $instanceTestPath -Raw -Encoding utf8
$pckSmokeText = Get-Content -LiteralPath $pckSmokePath -Raw -Encoding utf8
$httpSmokeText = Get-Content -LiteralPath $httpSmokePath -Raw -Encoding utf8
foreach ($required in @(
    "project_res_accessor",
    "remote_http_accessor",
    "delegates_loopback_http_policy",
    "owns_raw_cache",
    "owns_credentials",
    "owns_transport_security_policy",
    "rewrites_requests"
)) {
    Assert-Condition ($headerText.Contains($required)) "Accessor router header marker is missing: $required"
}
foreach ($required in @(
    "res://",
    "https://",
    "http://",
    "backend->get(async_system, url, headers)",
    "backend->request(async_system, verb, url, headers, content_payload)",
    "GDSPATIAL_ROUTER_SCHEME_NOT_ALLOWED",
    "GDSPATIAL_ROUTER_BACKEND_UNAVAILABLE",
    "redacted_url"
)) {
    Assert-Condition ($sourceText.Contains($required)) "Accessor router implementation marker is missing: $required"
}
foreach ($forbidden in @("FileAccess", "curl_easy", "Authorization", "raw_cache_entries", "maximumCachedBytes")) {
    Assert-Condition (-not $sourceText.Contains($forbidden)) "Router acquired backend responsibility: $forbidden"
}
foreach ($required in @(
    "res request routes only to project backend",
    "HTTPS request routes only to remote backend",
    "method and payload forwarded unchanged",
    "HTTP is delegated to remote backend policy",
    "router rejection redacts query secrets",
    "shared backend is ticked once"
)) {
    Assert-Condition ($testText.Contains($required)) "Accessor router fixture is missing: $required"
}
Assert-Condition ($instanceTestText.Contains("one router alternates real Cesium res and HTTPS roots exactly")) "Real Cesium owner does not consume both router branches."
Assert-Condition ($pckSmokeText.Contains("router=res")) "Godot PCK smoke does not report router use."
Assert-Condition ($httpSmokeText.Contains("router=http-policy-delegated")) "Godot HTTP smoke does not report router use."

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null
try {
    & $CMakeExecutable -S $nativeSource -B $buildRoot -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
    if ($LASTEXITCODE -ne 0) {
        throw "Accessor router contract configure failed."
    }

    $graph = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $buildRoot "gdspatial-target-graph.txt") -Encoding utf8) {
        $pair = $line.Split("=", 2)
        if ($pair.Count -eq 2) {
            $graph[$pair[0]] = $pair[1]
        }
    }
    Assert-Condition ($graph["accessor_router_id"] -eq $manifest.contract_id) "Target graph router identity changed."
    Assert-Condition ($graph["accessor_router_production_schemes"] -eq "res,https") "Target graph router schemes changed."
    Assert-Condition ($graph["accessor_router_loopback_http_policy"] -eq $manifest.loopback_http_policy) "Target graph loopback policy changed."
    Assert-Condition ($graph["accessor_router_request_forwarding"] -eq $manifest.request_forwarding) "Target graph forwarding changed."
    Assert-Condition ($graph["accessor_router_owns_raw_cache"] -eq "OFF") "Target graph assigned raw cache to router."
    Assert-Condition ($graph["accessor_router_owns_credentials"] -eq "OFF") "Target graph assigned credentials to router."
    Assert-Condition ($graph["accessor_router_owns_transport_policy"] -eq "OFF") "Target graph assigned transport policy to router."
    Assert-Condition ($graph["accessor_router_test_target"] -eq "") "Contract-only graph built the real router test."
}
finally {
    if (Test-Path -LiteralPath $runRoot) {
        $resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
        $resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
        if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove unexpected accessor router validation directory: $resolvedRunRoot"
        }
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force
    }
}

Write-Host "[gdspatial-accessor-router-contract] PASS ($checks checks; res/PCK + HTTPS; backend policy preserved)"
