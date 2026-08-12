[CmdletBinding()]
param(
    [string]$GodotExecutable = "",
    [string]$BuildDirectory = "",
    [string]$OutputDirectory = ""
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$workspaceRoot = Split-Path -Parent $repositoryRoot
if ([string]::IsNullOrWhiteSpace($GodotExecutable)) {
    $GodotExecutable = Join-Path $workspaceRoot "godot_work\bin\godot.windows.editor.x86_64.mono.console.exe"
}
if ([string]::IsNullOrWhiteSpace($BuildDirectory)) {
    $BuildDirectory = Join-Path $repositoryRoot "tests\.artifacts\legacy-ldg\windows-gaussian-build"
}
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $repositoryRoot "tests\.artifacts\legacy-ldg\security-matrix-v1"
}

$GodotExecutable = (Resolve-Path -LiteralPath $GodotExecutable).Path
$BuildDirectory = (Resolve-Path -LiteralPath $BuildDirectory).Path
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null

function Write-Utf8File {
    param([string]$Path, [string]$Content)
    [IO.File]::WriteAllText($Path, $Content, [Text.UTF8Encoding]::new($false))
}

function Get-Sha256 {
    param([string]$Path)
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Invoke-NativeCase {
    param(
        [string]$Name,
        [string]$ExecutableName,
        [string]$ExpectedMarker
    )

    $executable = Join-Path $BuildDirectory $ExecutableName
    if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) {
        throw "Native security executable not found: $executable"
    }
    $nativeDirectory = Join-Path $OutputDirectory "native"
    New-Item -ItemType Directory -Path $nativeDirectory -Force | Out-Null
    $stdoutPath = Join-Path $nativeDirectory "$Name.stdout.log"
    $stderrPath = Join-Path $nativeDirectory "$Name.stderr.log"
    $process = Start-Process `
        -FilePath $executable `
        -NoNewWindow `
        -Wait `
        -PassThru `
        -RedirectStandardOutput $stdoutPath `
        -RedirectStandardError $stderrPath
    $stdout = Get-Content -LiteralPath $stdoutPath -Raw -Encoding UTF8
    $stderr = Get-Content -LiteralPath $stderrPath -Raw -Encoding UTF8
    $passed = $process.ExitCode -eq 0 -and $stdout.Contains($ExpectedMarker)
    if (-not $passed) {
        Write-Host $stdout
        Write-Host $stderr
        throw "Native security case failed: $Name"
    }
    return [ordered]@{
        result = "PASS"
        exit_code = $process.ExitCode
        expected_marker = $ExpectedMarker
        executable = $executable
        executable_sha256 = Get-Sha256 $executable
        stdout = $stdoutPath
        stdout_sha256 = Get-Sha256 $stdoutPath
        stderr = $stderrPath
        stderr_sha256 = Get-Sha256 $stderrPath
    }
}

$profileAdmission = Invoke-NativeCase `
    -Name "profile-admission" `
    -ExecutableName "gdspatial_core_tileset_profile_admission_test.exe" `
    -ExpectedMarker "[gdspatial-profile-admission] PASS (63 checks; real Cesium reader, deterministic graph rejection)"
$profileAbuse = Invoke-NativeCase `
    -Name "legacy-profile-abuse" `
    -ExecutableName "gdspatial_legacy_ldg_profile_abuse_test.exe" `
    -ExpectedMarker "[legacy-ldg-profile-abuse] PASS frozen_cases=20 hardening_cases=3 json_byte_limit=PASS pre_content_io=PASS"
$assetAccessor = Invoke-NativeCase `
    -Name "legacy-asset-accessor" `
    -ExecutableName "gdspatial_legacy_ldg_asset_accessor_test.exe" `
    -ExpectedMarker '"schema":"gdspatial-legacy-ldg-accessor-test-v1","checks":17,"passed":17'

$assetAccessorOutput = Get-Content -LiteralPath $assetAccessor.stdout -Raw -Encoding UTF8
$assetAccessorJson = $assetAccessorOutput.Trim() | ConvertFrom-Json
if ($assetAccessorJson.schema -ne "gdspatial-legacy-ldg-accessor-test-v1" -or
    $assetAccessorJson.checks -ne 17 -or
    $assetAccessorJson.passed -ne 17) {
    throw "Legacy LDG asset accessor machine result changed"
}

$pckOutput = Join-Path $OutputDirectory "pck"
$httpOutput = Join-Path $OutputDirectory "http"
$pckRunner = Join-Path $repositoryRoot "tests\native\edition_skeleton\run_pck_accessor_smoke.ps1"
$httpRunner = Join-Path $repositoryRoot "tests\native\edition_skeleton\run_http_accessor_smoke.ps1"

& $pckRunner `
    -GodotExecutable $GodotExecutable `
    -BuildDirectory $BuildDirectory `
    -OutputDirectory $pckOutput
& $httpRunner `
    -GodotExecutable $GodotExecutable `
    -BuildDirectory $BuildDirectory `
    -OutputDirectory $httpOutput

$pckSummaryPath = Join-Path $pckOutput "summary.json"
$httpSummaryPath = Join-Path $httpOutput "summary.json"
$pckSummary = Get-Content -LiteralPath $pckSummaryPath -Raw -Encoding UTF8 | ConvertFrom-Json
$httpSummary = Get-Content -LiteralPath $httpSummaryPath -Raw -Encoding UTF8 | ConvertFrom-Json

$pckPassed =
    $pckSummary.result -eq "PASS" -and
    $pckSummary.traversal_uri -eq "blocked_before_file_access" -and
    $pckSummary.absolute_local_uri -eq "blocked_before_file_access" -and
    $pckSummary.absolute_remote_uri -eq "blocked_before_file_access" -and
    $pckSummary.unauthorized_file_reads -eq 0 -and
    -not $pckSummary.os_path_fallback_allowed -and
    $pckSummary.secret_redacted
$httpPassed =
    $httpSummary.result -eq "PASS" -and
    $httpSummary.disallowed_direct_origin -eq "blocked_before_transport" -and
    $httpSummary.disallowed_redirect_origin -eq "blocked_before_next_hop" -and
    $httpSummary.unauthorized_redirect_next_hop_requests -eq 0 -and
    $httpSummary.cache_tenant_partitions -eq 2 -and
    $httpSummary.cross_partition_cache_reuse -eq 0 -and
    $httpSummary.cross_origin_sensitive_headers -eq "stripped" -and
    $httpSummary.secret_redacted
if (-not $pckPassed -or -not $httpPassed) {
    throw "PCK or HTTP security sub-report changed"
}

$logFiles = Get-ChildItem -LiteralPath $OutputDirectory -Recurse -File |
    Where-Object { $_.Extension -eq ".log" }
$knownSecrets = @(
    "GDSPATIAL_PCK_SMOKE_SECRET",
    "GDSPATIAL_HTTP_SMOKE_SECRET",
    "cache-tenant-a-secret",
    "cache-tenant-b-secret"
)
$unsafeLogPatterns = @(
    "(?i)authorization\s*[:=]\s*\S+",
    "(?i)cookie\s*[:=]\s*\S+",
    "(?i)x-api-key\s*[:=]\s*\S+",
    "(?i)(?:token|sig|api[_-]?key)=[^&\s]+"
)
$logViolations = [System.Collections.Generic.List[object]]::new()
foreach ($logFile in $logFiles) {
    $content = Get-Content -LiteralPath $logFile.FullName -Raw -Encoding UTF8
    if ($null -eq $content) {
        $content = ""
    }
    foreach ($secret in $knownSecrets) {
        if ($content.Contains($secret)) {
            $logViolations.Add([ordered]@{
                file = $logFile.FullName
                rule = "known_secret"
            })
        }
    }
    foreach ($pattern in $unsafeLogPatterns) {
        if ($content -match $pattern) {
            $logViolations.Add([ordered]@{
                file = $logFile.FullName
                rule = "sensitive_field"
            })
        }
    }
}

$fixturePath = Join-Path $PSScriptRoot "fixtures\profile\malicious-cases.json"
$summary = [ordered]@{
    schema = "gdspatial-legacy-ldg-security-matrix-v1"
    result = if ($logViolations.Count -eq 0) { "PASS" } else { "FAIL" }
    scope = "stream-legacy-ldg-gaussian-tileset-task-6.3"
    frozen_inputs = [ordered]@{
        malicious_cases = $fixturePath
        malicious_cases_sha256 = Get-Sha256 $fixturePath
        malicious_case_count = 20
    }
    uri_resolution = [ordered]@{
        result = $profileAdmission.result
        checks = 63
        percent_encoded_parent_traversal = "rejected"
        encoded_path_separator = "rejected"
        windows_absolute_path = "rejected"
        root_absolute_path = "rejected"
        absolute_res_outside_declared_root = "rejected"
        query_or_fragment = "rejected"
        invalid_percent_encoding = "rejected"
        evidence = $profileAdmission
    }
    legacy_manifest = [ordered]@{
        result = $profileAbuse.result
        frozen_cases = 20
        hardening_cases = 3
        parent_traversal = "rejected_before_content_io"
        percent_encoded_traversal = "rejected_before_content_io"
        absolute_uri = "rejected_before_content_io"
        unauthorized_content_body_reads = 0
        evidence = $profileAbuse
    }
    legacy_accessor = [ordered]@{
        result = $assetAccessor.result
        checks = $assetAccessorJson.checks
        passed = $assetAccessorJson.passed
        outside_normalized_closure = "rejected_before_source_io"
        duplicate_selected_uri_additional_source_io = 0
        request_budget_denial_source_io = 0
        strict_rejection_content_body_reads = 0
        evidence = $assetAccessor
    }
    pck_accessor = [ordered]@{
        result = $pckSummary.result
        traversal_uri = $pckSummary.traversal_uri
        absolute_local_uri = $pckSummary.absolute_local_uri
        absolute_remote_uri = $pckSummary.absolute_remote_uri
        unauthorized_file_reads = $pckSummary.unauthorized_file_reads
        os_path_fallback_allowed = $pckSummary.os_path_fallback_allowed
        stripped_sensitive_request_headers = $pckSummary.stripped_sensitive_request_headers
        summary = $pckSummaryPath
        summary_sha256 = Get-Sha256 $pckSummaryPath
    }
    http_accessor = [ordered]@{
        result = $httpSummary.result
        direct_disallowed_origin = $httpSummary.disallowed_direct_origin
        redirect_disallowed_origin = $httpSummary.disallowed_redirect_origin
        unauthorized_redirect_next_hop_requests = $httpSummary.unauthorized_redirect_next_hop_requests
        cross_origin_sensitive_headers = $httpSummary.cross_origin_sensitive_headers
        cache_tenant_partitions = $httpSummary.cache_tenant_partitions
        cross_partition_cache_reuse = $httpSummary.cross_partition_cache_reuse
        query_secret = "redacted"
        summary = $httpSummaryPath
        summary_sha256 = Get-Sha256 $httpSummaryPath
    }
    log_redaction = [ordered]@{
        result = if ($logViolations.Count -eq 0) { "PASS" } else { "FAIL" }
        scanned_files = $logFiles.Count
        known_secret_literals = $knownSecrets.Count
        sensitive_field_patterns = $unsafeLogPatterns.Count
        violations = $logViolations
    }
}

$summaryPath = Join-Path $OutputDirectory "security-matrix-summary.json"
Write-Utf8File -Path $summaryPath -Content (($summary | ConvertTo-Json -Depth 30) + "`n")
if ($summary.result -ne "PASS") {
    throw "Legacy LDG security matrix failed. See $summaryPath"
}

Write-Host "[gdspatial-legacy-ldg-security] PASS uri=blocked pck=contained http=partitioned secrets=redacted unauthorized_io=0"
Write-Host "[gdspatial-legacy-ldg-security] Summary: $summaryPath"
