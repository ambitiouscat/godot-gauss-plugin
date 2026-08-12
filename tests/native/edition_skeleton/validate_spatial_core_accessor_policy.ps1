[CmdletBinding()]
param()

$ErrorActionPreference = "Stop"
$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$policyPath = Join-Path $repositoryRoot "native\contracts\spatial-core-accessor-policy-v1.json"
$policy = Get-Content -LiteralPath $policyPath -Raw -Encoding utf8 | ConvertFrom-Json
$checks = 0

function Assert-Condition {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) {
        throw $Message
    }
    $script:checks++
}

Assert-Condition ($policy.schema_version -eq "gdspatial-spatial-core-accessor-policy-v1") "Unexpected accessor-policy schema."
Assert-Condition ($policy.policy_id -eq "spatial-core-accessor-threat-model-v1") "Unexpected accessor-policy identity."
Assert-Condition ($policy.status -eq "frozen_technical_policy") "Accessor policy is not frozen."
Assert-Condition ($policy.implementation_scope.pck_accessor_implementation_allowed -eq $true -and $policy.implementation_scope.http_implementation_allowed -eq $true) "Accessor implementation scope changed."
Assert-Condition ((@($policy.schemes.production_allowed) -join ",") -eq "res,https") "Production scheme allowlist changed."
Assert-Condition ($policy.schemes.https_to_http_downgrade_allowed -eq $false) "HTTPS downgrade must be rejected."
Assert-Condition ($policy.credentials.serialized_to_scene_or_cache -eq $false) "Credentials must not be serialized."
Assert-Condition ($policy.credentials.authorization_forwarding -eq "same_origin_only") "Authorization forwarding policy changed."
Assert-Condition ($policy.credentials.anonymous_and_authenticated_cache_shared -eq $false) "Authenticated and anonymous cache entries must remain separated."
Assert-Condition ($policy.origin_policy.production_allowlist_required -eq $true) "Production origins must be allowlisted."
Assert-Condition ($policy.origin_policy.revalidate_every_redirect_hop -eq $true) "Every redirect hop must be revalidated."
Assert-Condition ($policy.origin_policy.max_redirects -eq 5) "Redirect ceiling changed."
Assert-Condition ($policy.uri_and_pck_policy.res_to_os_path_fallback_allowed -eq $false) "res:// must not fall back to OS paths."
Assert-Condition ($policy.uri_and_pck_policy.relative_dependency_must_remain_under_declared_root -eq $true) "Relative dependencies must remain confined."
Assert-Condition ($policy.timeouts_and_retries.range_resume_supported -eq $false) "Range resume is Deferred."
Assert-Condition ($policy.timeouts_and_retries.logical_cancel_must_block_publication -eq $true) "Logical cancellation must suppress publication."

$expectedLimits = [ordered]@{
    max_response_header_bytes = 65536
    max_root_tileset_json_bytes = 16777216
    max_single_content_response_bytes = 536870912
    max_process_inflight_raw_bytes = 1073741824
    max_decompressed_bytes_per_content = 2147483648
    max_decoded_bytes_per_content = 2147483648
    max_compression_ratio = 200
    max_external_tileset_depth = 8
    max_external_tileset_count = 256
    max_json_depth = 64
    max_json_nodes = 1000000
    max_texture_dimension = 16384
    max_texture_pixels = 268435456
}
foreach ($entry in $expectedLimits.GetEnumerator()) {
    Assert-Condition ([long]$policy.resource_limits.($entry.Key) -eq [long]$entry.Value) "Accessor-policy limit changed: $($entry.Key)."
}

$requiredCacheFields = @(
    "canonical_final_uri",
    "method_and_representation",
    "credential_partition",
    "content_encoding",
    "relevant_vary_values",
    "etag_or_content_identity"
)
Assert-Condition ((@($policy.cache_identity.required_fields) -join ",") -eq ($requiredCacheFields -join ",")) "Cache identity fields changed."
Assert-Condition ($policy.cache_identity.persistent_disk_cache -eq "deferred") "Persistent disk cache must remain Deferred."
Assert-Condition (@($policy.abuse_fixtures).Count -eq 17) "The abuse-fixture inventory must remain complete."

$sourceRoots = @(
    (Join-Path $repositoryRoot "native\src"),
    (Join-Path $repositoryRoot "native\include")
)
$networkImplementationPatterns = @(
    "HTTPRequest",
    "HTTPClient",
    "WinHttpOpen",
    "asio::ip::tcp"
)
foreach ($sourceFile in Get-ChildItem -LiteralPath $sourceRoots -Recurse -File -Include *.h,*.hpp,*.cpp,*.cc) {
    $text = Get-Content -LiteralPath $sourceFile.FullName -Raw -Encoding utf8
    foreach ($pattern in $networkImplementationPatterns) {
        Assert-Condition (-not $text.Contains($pattern)) "HTTP transport appeared outside its reviewed implementation batch: $($sourceFile.FullName) contains '$pattern'."
    }
}

$httpAccessorSourcePath = Join-Path $repositoryRoot "native\src\core\godot_http_asset_accessor.cpp"
$httpAccessorHeaderPath = Join-Path $repositoryRoot "native\include\gdspatial\core\godot_http_asset_accessor.h"
$httpSmokePath = Join-Path $repositoryRoot "native\tests\godot_http_accessor_smoke.cpp"
$httpRunnerPath = Join-Path $repositoryRoot "tests\native\edition_skeleton\run_http_accessor_smoke.ps1"
$httpServerPath = Join-Path $repositoryRoot "tests\native\edition_skeleton\http_loopback_fixture_server.ps1"
$decompressionHeaderPath = Join-Path $repositoryRoot "native\include\gdspatial\core\spatial_decompression_guard.h"
$decompressionSourcePath = Join-Path $repositoryRoot "native\src\core\spatial_decompression_guard.cpp"
$decompressionTestPath = Join-Path $repositoryRoot "native\tests\spatial_decompression_guard_test.cpp"
$resourceLimitValidatorPath = Join-Path $repositoryRoot "tests\native\edition_skeleton\validate_spatial_resource_limits.ps1"
foreach ($path in @($httpAccessorSourcePath, $httpAccessorHeaderPath, $httpSmokePath, $httpRunnerPath, $httpServerPath, $decompressionHeaderPath, $decompressionSourcePath, $decompressionTestPath, $resourceLimitValidatorPath)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Approved HTTP accessor artifact is missing: $path"
}
foreach ($sourceFile in Get-ChildItem -LiteralPath $sourceRoots -Recurse -File -Include *.h,*.hpp,*.cpp,*.cc) {
    $text = Get-Content -LiteralPath $sourceFile.FullName -Raw -Encoding utf8
    if ($text.Contains("curl_easy_")) {
        Assert-Condition ($sourceFile.FullName -eq $httpAccessorSourcePath) "libcurl transport escaped the approved HTTP accessor source: $($sourceFile.FullName)"
    }
}
$httpAccessorText = Get-Content -LiteralPath $httpAccessorSourcePath -Raw -Encoding utf8
foreach ($required in @(
    "CURLOPT_FOLLOWLOCATION, 0L",
    "CURLOPT_PROTOCOLS_STR",
    'CURLOPT_REDIR_PROTOCOLS_STR, "https"',
    'CURLOPT_PROXY, ""',
    "CURLOPT_CONNECTTIMEOUT_MS",
    "CURLOPT_TIMEOUT_MS",
    "CURLOPT_LOW_SPEED_TIME",
    "CURLOPT_MAXFILESIZE_LARGE",
    "CURLOPT_SSL_VERIFYPEER, 1L",
    "CURLOPT_SSL_VERIFYHOST, 2L",
    "CURLOPT_CAINFO",
    "CURLOPT_RESOLVE",
    "resolve_hostname_addresses",
    "parse_ipv6",
    "ipv6_embedded_ipv4",
    "checked_callback_size",
    "max_response_header_bytes",
    "spatial_raw_byte_budget_try_reserve",
    "cross_origin_sensitive_headers_stripped",
    "GDSPATIAL_HTTP_RESPONSE_HEADER_LIMIT",
    "GDSPATIAL_HTTP_REDIRECT_LIMIT",
    "GDSPATIAL_HTTP_HTTPS_DOWNGRADE",
    "schedule_retry",
    "GDSPATIAL_HTTP_TRUNCATED_RESPONSE",
    "REDACTED",
    "CacheRequestDescriptor",
    "HttpRawCacheCoordinator",
    "cache_vary_names",
    "@credential-partition",
    "canonical_final_uri_redacted,method,representation,credential_partition,",
    "max_in_memory_raw_cache_bytes",
    "max_in_memory_raw_cache_entries",
    "max_in_memory_freshness_seconds"
)) {
    Assert-Condition ($httpAccessorText.Contains($required)) "HTTP accessor is missing required threat-model marker: $required"
}
foreach ($forbidden in @(
    "CURLOPT_FOLLOWLOCATION, 1L",
    "CURLOPT_SSL_VERIFYPEER, 0L",
    "CURLOPT_SSL_VERIFYHOST, 0L",
    "CURLOPT_UNRESTRICTED_AUTH"
)) {
    Assert-Condition (-not $httpAccessorText.Contains($forbidden)) "HTTP accessor weakened a frozen transport policy: $forbidden"
}
Assert-Condition (-not $httpAccessorText.Contains("CesiumAsync::CachingAssetAccessor")) "The stock URL-only Cesium cache must not bypass credential/variant partitioning."
$httpHeaderText = Get-Content -LiteralPath $httpAccessorHeaderPath -Raw -Encoding utf8
$httpSmokeText = Get-Content -LiteralPath $httpSmokePath -Raw -Encoding utf8
$httpRunnerText = Get-Content -LiteralPath $httpRunnerPath -Raw -Encoding utf8
$httpServerText = Get-Content -LiteralPath $httpServerPath -Raw -Encoding utf8
$cmakeText = Get-Content -LiteralPath (Join-Path $repositoryRoot "native\CMakeLists.txt") -Raw -Encoding utf8
foreach ($required in @(
    "GDSPATIAL_HTTP_TEST_HOOKS",
    "allow_loopback_https_for_tests",
    "test_ca_bundle_path",
    "test_total_timeout_ms"
)) {
    Assert-Condition ($httpHeaderText.Contains($required)) "HTTP test hook contract is missing: $required"
}
foreach ($required in @(
    "max_in_memory_raw_cache_bytes",
    "max_in_memory_raw_cache_entries",
    "max_in_memory_freshness_seconds",
    "cache_identity_fields",
    "in_memory_request_coalescing",
    "credential_partitioned_raw_cache",
    "persistent_cache_supported"
)) {
    Assert-Condition ($httpHeaderText.Contains($required)) "HTTP cache contract is missing: $required"
}
foreach ($required in @(
    "GDSPATIAL_HTTP_TLS_FAILURE",
    "GDSPATIAL_HTTP_HTTPS_DOWNGRADE",
    "GDSPATIAL_HTTP_TIMEOUT",
    "origin_tls",
    "ca_bundle",
    "ipv6_loopback=blocked"
)) {
    Assert-Condition ($httpSmokeText.Contains($required)) "HTTP smoke is missing TLS/timeout evidence: $required"
}
foreach ($required in @(
    "cache-tenant-a-secret",
    "cache-tenant-b-secret",
    "cache=partitioned",
    "coalesced=1",
    "vary=isolated",
    "raw_cache_tenant_partitions"
)) {
    Assert-Condition ($httpSmokeText.Contains($required)) "HTTP smoke is missing cache-partition evidence: $required"
}
foreach ($required in @(
    "CertificateRequest",
    "SubjectAlternativeNameBuilder",
    "X509EnhancedKeyUsageExtension",
    "X509ContentType]::Pfx",
    "X509KeyStorageFlags]::UserKeySet",
    "SslStream",
    "Tls12",
    "/redirect-downgrade",
    "/stall"
)) {
    Assert-Condition ($httpServerText.Contains($required)) "HTTP fixture server is missing deterministic TLS behavior: $required"
}
foreach ($required in @(
    "/cache-coalesce",
    'textHeaders["Cache-Control"] = "private, max-age=60"',
    'textHeaders["Vary"] = "Authorization, Accept-Language"',
    "X-Fixture-Request-Count"
)) {
    Assert-Condition ($httpServerText.Contains($required)) "HTTP fixture server is missing cache behavior: $required"
}
foreach ($required in @(
    "GDSPATIAL_HTTP_SMOKE_ORIGIN_TLS",
    "GDSPATIAL_HTTP_SMOKE_CA_BUNDLE",
    "fixture_ca_sha256",
    "self_signed_tls_rejected",
    "trusted_test_ca_verification",
    "https_to_http_downgrade",
    "deterministic_total_timeout_ms"
)) {
    Assert-Condition ($httpRunnerText.Contains($required)) "HTTP runner is missing TLS evidence capture: $required"
}
foreach ($required in @(
    "credential_partitioned_in_memory",
    "cache_tenant_partitions",
    "same_partition_network_requests",
    "coalesced_followers",
    "vary_representations",
    "persistent_cache_supported",
    "cache-tenant-a-secret",
    "cache-tenant-b-secret"
)) {
    Assert-Condition ($httpRunnerText.Contains($required)) "HTTP runner is missing cache evidence capture: $required"
}
Assert-Condition ($cmakeText.Contains('if(GDSPATIAL_BUILD_SKELETON_TESTS)')) "HTTP test hooks are not build-gated."
Assert-Condition ($cmakeText.Contains('GDSPATIAL_HTTP_TEST_HOOKS=1')) "HTTP test hooks are not compile-gated."

$decompressionHeaderText = Get-Content -LiteralPath $decompressionHeaderPath -Raw -Encoding utf8
$decompressionSourceText = Get-Content -LiteralPath $decompressionSourcePath -Raw -Encoding utf8
$decompressionTestText = Get-Content -LiteralPath $decompressionTestPath -Raw -Encoding utf8
$resourceLimitValidatorText = Get-Content -LiteralPath $resourceLimitValidatorPath -Raw -Encoding utf8
foreach ($required in @(
    "max_compressed_bytes",
    "max_decompressed_bytes",
    "max_compression_ratio",
    "streaming_output_admission_required",
    "partial_output_publish_allowed"
)) {
    Assert-Condition ($decompressionHeaderText.Contains($required)) "Decompression contract is missing: $required"
}
foreach ($required in @(
    "max_decompressed_bytes - admitted_output_bytes_",
    "candidate > maximum_output_for_input_",
    "DECOMPRESSED_BYTE_LIMIT",
    "COMPRESSION_RATIO_LIMIT"
)) {
    Assert-Condition ($decompressionSourceText.Contains($required)) "Decompression implementation is missing: $required"
}
foreach ($required in @(
    "one byte over ratio rejected",
    "one byte over decompressed ceiling rejected",
    "integer-overflow-sized chunk rejected before addition"
)) {
    Assert-Condition ($decompressionTestText.Contains($required)) "Decompression fixture is missing: $required"
}
foreach ($required in @(
    "max_external_tileset_depth",
    "max_external_tileset_count",
    "max_json_depth",
    "max_json_nodes",
    "max_process_inflight_raw_bytes",
    "max_single_content_response_bytes",
    "max_decompressed_bytes_per_content"
)) {
    Assert-Condition ($resourceLimitValidatorText.Contains($required)) "Resource-limit matrix is missing: $required"
}

$accessorHeaderPath = Join-Path $repositoryRoot "native\include\gdspatial\core\godot_res_asset_accessor.h"
$accessorSourcePath = Join-Path $repositoryRoot "native\src\core\godot_res_asset_accessor.cpp"
$accessorSmokePath = Join-Path $repositoryRoot "native\tests\godot_pck_accessor_smoke.cpp"
$accessorRunnerPath = Join-Path $repositoryRoot "tests\native\edition_skeleton\run_pck_accessor_smoke.ps1"
foreach ($path in @($accessorHeaderPath, $accessorSourcePath, $accessorSmokePath, $accessorRunnerPath)) {
    Assert-Condition (Test-Path -LiteralPath $path -PathType Leaf) "Approved PCK accessor artifact is missing: $path"
}
$accessorText = Get-Content -LiteralPath $accessorSourcePath -Raw -Encoding utf8
foreach ($required in @(
    "CesiumAsync::IAssetAccessor",
    "godot::FileAccess::open",
    "runInWorkerThread",
    "GDSPATIAL_RES_ACCESSOR_MAX_SINGLE_CONTENT_BYTES",
    "GDSPATIAL_RES_ACCESSOR_MAX_PROCESS_INFLIGHT_RAW_BYTES",
    "SpatialResourceUriResult::path_escape",
    "GDSPATIAL_RES_SINGLE_CONTENT_LIMIT",
    "GDSPATIAL_RES_PROCESS_RAW_BUDGET"
)) {
    Assert-Condition ($accessorText.Contains($required)) "PCK accessor is missing required contract marker: $required"
}
foreach ($forbidden in @("ProjectSettings", "globalize_path", "file://", "std::ifstream", "CreateFile", "_wfopen")) {
    Assert-Condition (-not $accessorText.Contains($forbidden)) "PCK accessor contains forbidden OS-path access: $forbidden"
}
$smokeText = Get-Content -LiteralPath $accessorSmokePath -Raw -Encoding utf8
foreach ($required in @("PCKPacker", "load_resource_pack", "content/splat.ply", "content/triangle.glb", "Authorization", "X-Api-Key")) {
    Assert-Condition ($smokeText.Contains($required)) "PCK smoke is missing required fixture or redaction marker: $required"
}

Write-Host "[gdspatial-accessor-policy] PASS ($checks checks; bounded PCK and HTTPS accessors admitted)"
