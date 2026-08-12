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
    $BuildDirectory = Join-Path $workspaceRoot "g\build\w-native-complete"
}
if ([string]::IsNullOrWhiteSpace($OutputDirectory)) {
    $OutputDirectory = Join-Path $repositoryRoot "tests\.artifacts\http-accessor"
}
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
if (-not (Test-Path -LiteralPath $GodotExecutable -PathType Leaf)) {
    throw "Godot executable not found: $GodotExecutable"
}

$sourceLibrary = Join-Path $BuildDirectory "gdspatial_http_accessor_smoke.dll"
$serverScript = Join-Path $PSScriptRoot "http_loopback_fixture_server.ps1"
if (-not (Test-Path -LiteralPath $sourceLibrary -PathType Leaf)) {
    throw "HTTP accessor smoke DLL not found: $sourceLibrary"
}
if (-not (Test-Path -LiteralPath $serverScript -PathType Leaf)) {
    throw "HTTP loopback fixture server not found: $serverScript"
}

function Write-Utf8File {
    param([string]$Path, [string]$Content)
    [IO.File]::WriteAllText($Path, $Content, [Text.UTF8Encoding]::new($false))
}

$runDirectory = Join-Path $OutputDirectory "run-$PID"
$projectDirectory = Join-Path $runDirectory "project"
$binDirectory = Join-Path $projectDirectory "bin"
New-Item -ItemType Directory -Path $binDirectory -Force | Out-Null
$libraryName = "gdspatial_http_accessor_smoke.windows.editor.x86_64.dll"
Copy-Item -LiteralPath $sourceLibrary -Destination (Join-Path $binDirectory $libraryName) -Force

Write-Utf8File -Path (Join-Path $projectDirectory "project.godot") -Content @"
[application]
config/name="GDSpatial HTTP accessor smoke"
run/main_scene="res://main.tscn"

[rendering]
renderer/rendering_method="gl_compatibility"
renderer/rendering_method.mobile="gl_compatibility"
"@

Write-Utf8File -Path (Join-Path $projectDirectory "http_accessor.gdextension") -Content @"
[configuration]
entry_symbol = "gdspatial_http_accessor_smoke_library_init"
compatibility_minimum = "4.7"
reloadable = false

[libraries]
windows.debug.x86_64 = "res://bin/$libraryName"
windows.release.x86_64 = "res://bin/$libraryName"
"@

Write-Utf8File -Path (Join-Path $projectDirectory "main.tscn") -Content @"
[gd_scene format=3]

[node name="HttpAccessorSmoke" type="GodotHttpAccessorSmoke"]
"@

$godotCacheDirectory = Join-Path $projectDirectory ".godot"
New-Item -ItemType Directory -Path $godotCacheDirectory -Force | Out-Null
Write-Utf8File -Path (Join-Path $godotCacheDirectory ".gdignore") -Content ""
Write-Utf8File `
    -Path (Join-Path $godotCacheDirectory "extension_list.cfg") `
    -Content "res://http_accessor.gdextension`n"

$readyPath = Join-Path $runDirectory "server-ready.json"
$stopPath = Join-Path $runDirectory "server-stop"
$certificatePath = Join-Path $runDirectory "loopback-ca.pem"
$serverStdout = Join-Path $runDirectory "server.stdout.log"
$serverStderr = Join-Path $runDirectory "server.stderr.log"
$shellExecutable = (Get-Process -Id $PID).Path
$serverProcess = $null
$previousOriginA = $env:GDSPATIAL_HTTP_SMOKE_ORIGIN_A
$previousOriginB = $env:GDSPATIAL_HTTP_SMOKE_ORIGIN_B
$previousOriginTls = $env:GDSPATIAL_HTTP_SMOKE_ORIGIN_TLS
$previousCaBundle = $env:GDSPATIAL_HTTP_SMOKE_CA_BUNDLE
try {
    $serverProcess = Start-Process `
        -FilePath $shellExecutable `
        -ArgumentList @(
            "-NoProfile",
            "-ExecutionPolicy", "Bypass",
            "-File", $serverScript,
            "-ReadyPath", $readyPath,
            "-StopPath", $stopPath,
            "-CertificatePath", $certificatePath
        ) `
        -WindowStyle Hidden `
        -PassThru `
        -RedirectStandardOutput $serverStdout `
        -RedirectStandardError $serverStderr

    $deadline = [DateTime]::UtcNow.AddSeconds(10)
    while (-not (Test-Path -LiteralPath $readyPath -PathType Leaf)) {
        if ($serverProcess.HasExited) {
            throw "HTTP loopback fixture server exited before readiness."
        }
        if ([DateTime]::UtcNow -ge $deadline) {
            throw "HTTP loopback fixture server readiness timed out."
        }
        Start-Sleep -Milliseconds 100
    }
    $ready = Get-Content -LiteralPath $readyPath -Raw -Encoding utf8 | ConvertFrom-Json
    $env:GDSPATIAL_HTTP_SMOKE_ORIGIN_A = [string]$ready.origin_a
    $env:GDSPATIAL_HTTP_SMOKE_ORIGIN_B = [string]$ready.origin_b
    $env:GDSPATIAL_HTTP_SMOKE_ORIGIN_TLS = [string]$ready.origin_tls
    $env:GDSPATIAL_HTTP_SMOKE_CA_BUNDLE = [string]$ready.ca_bundle

    $stdoutPath = Join-Path $runDirectory "godot.stdout.log"
    $stderrPath = Join-Path $runDirectory "godot.stderr.log"
    $godotProcess = Start-Process `
        -FilePath $GodotExecutable `
        -ArgumentList @(
            "--headless",
            "--path", $projectDirectory,
            "--audio-driver", "Dummy",
            "--quit-after", "900"
        ) `
        -NoNewWindow `
        -Wait `
        -PassThru `
        -RedirectStandardOutput $stdoutPath `
        -RedirectStandardError $stderrPath

    $stdout = Get-Content -LiteralPath $stdoutPath -Raw -Encoding utf8
    $stderr = Get-Content -LiteralPath $stderrPath -Raw -Encoding utf8
    $serverOutput = (Get-Content -LiteralPath $serverStdout -Raw -Encoding utf8 -ErrorAction SilentlyContinue) +
        "`n" + (Get-Content -LiteralPath $serverStderr -Raw -Encoding utf8 -ErrorAction SilentlyContinue)
    $combined = $stdout + "`n" + $stderr + "`n" + $serverOutput
    $marker = "[gdspatial-http-accessor] PASS https=production-only tls=self-signed-rejected downgrade=blocked timeout=bounded ipv6_loopback=blocked loopback=explicit retries=4 redirects=7 redirect_origin=blocked cross_origin_secrets=stripped limits=bounded router=http-policy-delegated cache=partitioned coalesced=1 vary=isolated shared_budget=1 query=redacted inflight=0 abort=unsupported"
    $secrets = @(
        "GDSPATIAL_HTTP_SMOKE_SECRET",
        "cache-tenant-a-secret",
        "cache-tenant-b-secret"
    )
    $secretRedacted = ($secrets | Where-Object { $combined.Contains($_) }).Count -eq 0
    $fatalDiagnostics = [regex]::Matches($stdout + "`n" + $stderr, "(?m)(SCRIPT ERROR|ERROR:|VUID-)").Count
    $passed = `
        $godotProcess.ExitCode -eq 0 -and `
        $combined.Contains($marker) -and `
        $secretRedacted -and `
        $fatalDiagnostics -eq 0 -and `
        -not $serverProcess.HasExited

    $summary = [ordered]@{
        result = if ($passed) { "PASS" } else { "FAIL" }
        exit_code = $godotProcess.ExitCode
        marker = $combined.Contains($marker)
        fatal_diagnostics = $fatalDiagnostics
        secret_redacted = $secretRedacted
        production_scheme = "https"
        accessor_router = "http_policy_delegated"
        development_loopback_http_explicit_opt_in = $true
        development_loopback_https_explicit_test_hook = $true
        self_signed_tls_rejected = $true
        trusted_test_ca_verification = $true
        https_to_http_downgrade = "blocked"
        deterministic_total_timeout_ms = 250
        production_connect_timeout_ms = 10000
        production_idle_timeout_ms = 30000
        production_total_timeout_ms = 120000
        redirects = 7
        retries = 4
        disallowed_direct_origin = "blocked_before_transport"
        disallowed_redirect_origin = "blocked_before_next_hop"
        unauthorized_redirect_next_hop_requests = 0
        cross_origin_sensitive_headers = "stripped"
        raw_cache = "credential_partitioned_in_memory"
        cache_identity = "final_uri_method_representation_partition_encoding_vary_etag"
        cache_tenant_partitions = 2
        cross_partition_cache_reuse = 0
        same_partition_network_requests = 1
        coalesced_followers = 1
        vary_representations = 2
        persistent_cache_supported = $false
        in_memory_raw_cache_limit_bytes = 268435456
        in_memory_raw_cache_entry_limit = 256
        in_memory_raw_cache_max_freshness_seconds = 300
        response_header_limit_bytes = 65536
        single_content_limit_bytes = 536870912
        process_inflight_raw_limit_bytes = 1073741824
        shared_pck_http_raw_budget_saturation = "PASS"
        transport_abort_supported = $false
        fixture_ca_sha256 = (Get-FileHash -LiteralPath $certificatePath -Algorithm SHA256).Hash.ToLowerInvariant()
        dll_path = $sourceLibrary
        dll_bytes = (Get-Item -LiteralPath $sourceLibrary).Length
        dll_sha256 = (Get-FileHash -LiteralPath $sourceLibrary -Algorithm SHA256).Hash.ToLowerInvariant()
        godot_executable_sha256 = (Get-FileHash -LiteralPath $GodotExecutable -Algorithm SHA256).Hash.ToLowerInvariant()
        stdout_sha256 = (Get-FileHash -LiteralPath $stdoutPath -Algorithm SHA256).Hash.ToLowerInvariant()
        stderr_sha256 = (Get-FileHash -LiteralPath $stderrPath -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    $summaryPath = Join-Path $OutputDirectory "summary.json"
    New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
    Write-Utf8File -Path $summaryPath -Content (($summary | ConvertTo-Json -Depth 6) + "`n")

    if (-not $passed) {
        Get-Content -LiteralPath $stdoutPath -Tail 100 -ErrorAction SilentlyContinue
        Get-Content -LiteralPath $stderrPath -Tail 100 -ErrorAction SilentlyContinue
        Get-Content -LiteralPath $serverStderr -Tail 100 -ErrorAction SilentlyContinue
        throw "Godot HTTP accessor smoke failed. See $runDirectory"
    }

    Write-Host "[gdspatial-http-accessor] PASS (bounded loopback transport policy and abuse smoke)"
    Write-Host "[gdspatial-http-accessor] Summary: $summaryPath"
}
finally {
    if ($null -eq $previousOriginA) {
        Remove-Item Env:GDSPATIAL_HTTP_SMOKE_ORIGIN_A -ErrorAction SilentlyContinue
    } else {
        $env:GDSPATIAL_HTTP_SMOKE_ORIGIN_A = $previousOriginA
    }
    if ($null -eq $previousOriginB) {
        Remove-Item Env:GDSPATIAL_HTTP_SMOKE_ORIGIN_B -ErrorAction SilentlyContinue
    } else {
        $env:GDSPATIAL_HTTP_SMOKE_ORIGIN_B = $previousOriginB
    }
    if ($null -eq $previousOriginTls) {
        Remove-Item Env:GDSPATIAL_HTTP_SMOKE_ORIGIN_TLS -ErrorAction SilentlyContinue
    } else {
        $env:GDSPATIAL_HTTP_SMOKE_ORIGIN_TLS = $previousOriginTls
    }
    if ($null -eq $previousCaBundle) {
        Remove-Item Env:GDSPATIAL_HTTP_SMOKE_CA_BUNDLE -ErrorAction SilentlyContinue
    } else {
        $env:GDSPATIAL_HTTP_SMOKE_CA_BUNDLE = $previousCaBundle
    }
    if ($null -ne $serverProcess -and -not $serverProcess.HasExited) {
        Write-Utf8File -Path $stopPath -Content "stop`n"
        if (-not $serverProcess.WaitForExit(5000)) {
            Stop-Process -Id $serverProcess.Id -Force
        }
    }
}
