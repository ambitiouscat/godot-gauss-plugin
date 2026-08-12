[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$ReadyPath,
    [Parameter(Mandatory = $true)]
    [string]$StopPath,
    [Parameter(Mandatory = $true)]
    [string]$CertificatePath,
    [string]$SelectionFixtureDirectory = ""
)

$ErrorActionPreference = "Stop"
$utf8 = [Text.UTF8Encoding]::new($false)
$ascii = [Text.Encoding]::ASCII
$listenerA = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listenerB = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listenerTls = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$retryCount = 0
$cacheCounts = @{}

function New-LoopbackCertificate {
    $rsa = [Security.Cryptography.RSA]::Create(2048)
    $request = [Security.Cryptography.X509Certificates.CertificateRequest]::new(
        "CN=localhost",
        $rsa,
        [Security.Cryptography.HashAlgorithmName]::SHA256,
        [Security.Cryptography.RSASignaturePadding]::Pkcs1)
    $san = [Security.Cryptography.X509Certificates.SubjectAlternativeNameBuilder]::new()
    $san.AddDnsName("localhost")
    $san.AddIpAddress([Net.IPAddress]::Loopback)
    [void]$request.CertificateExtensions.Add($san.Build())
    [void]$request.CertificateExtensions.Add(
        [Security.Cryptography.X509Certificates.X509BasicConstraintsExtension]::new(
            $true,
            $false,
            0,
            $true))
    [void]$request.CertificateExtensions.Add(
        [Security.Cryptography.X509Certificates.X509KeyUsageExtension]::new(
            ([Security.Cryptography.X509Certificates.X509KeyUsageFlags]::DigitalSignature -bor
                [Security.Cryptography.X509Certificates.X509KeyUsageFlags]::KeyEncipherment -bor
                [Security.Cryptography.X509Certificates.X509KeyUsageFlags]::KeyCertSign),
            $true))
    $enhancedKeyUsages = [Security.Cryptography.OidCollection]::new()
    [void]$enhancedKeyUsages.Add(
        [Security.Cryptography.Oid]::new("1.3.6.1.5.5.7.3.1", "Server Authentication"))
    [void]$request.CertificateExtensions.Add(
        [Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension]::new(
            $enhancedKeyUsages,
            $true))
    $createdCertificate = $request.CreateSelfSigned(
        [DateTimeOffset]::UtcNow.AddMinutes(-5),
        [DateTimeOffset]::UtcNow.AddDays(1))
    $pfxPassword = [Guid]::NewGuid().ToString("N")
    $pfxBytes = $createdCertificate.Export(
        [Security.Cryptography.X509Certificates.X509ContentType]::Pfx,
        $pfxPassword)
    $keyStorageFlags =
        [Security.Cryptography.X509Certificates.X509KeyStorageFlags]::UserKeySet -bor
        [Security.Cryptography.X509Certificates.X509KeyStorageFlags]::Exportable
    $certificate = [Security.Cryptography.X509Certificates.X509Certificate2]::new(
        $pfxBytes,
        $pfxPassword,
        $keyStorageFlags)
    $createdCertificate.Dispose()
    $rsa.Dispose()
    $pem = "-----BEGIN CERTIFICATE-----`n" +
        [Convert]::ToBase64String(
            $certificate.Export(
                [Security.Cryptography.X509Certificates.X509ContentType]::Cert),
            [Base64FormattingOptions]::InsertLineBreaks).Replace("`r`n", "`n") +
        "`n-----END CERTIFICATE-----`n"
    [IO.File]::WriteAllText($CertificatePath, $pem, $utf8)
    return [pscustomobject]@{
        Certificate = $certificate
    }
}

function Write-Response {
    param(
        [IO.Stream]$Stream,
        [int]$Status,
        [string]$Reason,
        [hashtable]$Headers,
        [byte[]]$Body,
        [Nullable[long]]$DeclaredLength = $null
    )

    $length = if ($null -ne $DeclaredLength) { [long]$DeclaredLength } else { [long]$Body.Length }
    $builder = [Text.StringBuilder]::new()
    [void]$builder.Append("HTTP/1.1 $Status $Reason`r`n")
    [void]$builder.Append("Connection: close`r`n")
    [void]$builder.Append("Content-Length: $length`r`n")
    foreach ($entry in $Headers.GetEnumerator()) {
        [void]$builder.Append("$($entry.Key): $($entry.Value)`r`n")
    }
    [void]$builder.Append("`r`n")
    $head = $ascii.GetBytes($builder.ToString())
    $Stream.Write($head, 0, $head.Length)
    if ($Body.Length -ne 0) {
        $Stream.Write($Body, 0, $Body.Length)
    }
    $Stream.Flush()
}

function Read-Request {
    param([IO.Stream]$Stream)

    $Stream.ReadTimeout = 5000
    $bytes = [Collections.Generic.List[byte]]::new()
    $buffer = [byte[]]::new(1024)
    while ($bytes.Count -lt 131072) {
        $read = $Stream.Read($buffer, 0, $buffer.Length)
        if ($read -le 0) {
            break
        }
        for ($index = 0; $index -lt $read; $index++) {
            $bytes.Add($buffer[$index])
        }
        if ($bytes.Count -ge 4 -and
            $bytes[$bytes.Count - 4] -eq 13 -and
            $bytes[$bytes.Count - 3] -eq 10 -and
            $bytes[$bytes.Count - 2] -eq 13 -and
            $bytes[$bytes.Count - 1] -eq 10) {
            break
        }
    }
    $text = $ascii.GetString($bytes.ToArray())
    $lines = $text -split "`r`n"
    $requestLine = $lines[0] -split " "
    $headers = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::OrdinalIgnoreCase)
    for ($index = 1; $index -lt $lines.Count; $index++) {
        $colon = $lines[$index].IndexOf(':')
        if ($colon -gt 0) {
            $headers[$lines[$index].Substring(0, $colon).Trim()] = $lines[$index].Substring($colon + 1).Trim()
        }
    }
    return [pscustomobject]@{
        Method = if ($requestLine.Count -gt 0) { $requestLine[0] } else { "" }
        Target = if ($requestLine.Count -gt 1) { $requestLine[1] } else { "/" }
        Headers = $headers
    }
}

function Handle-Client {
    param(
        [Net.Sockets.TcpClient]$Client,
        [string]$Name,
        [string]$OriginB
    )

    try {
        $stream = $Client.GetStream()
        $request = Read-Request -Stream $stream
        $path = ($request.Target -split '\?', 2)[0]
        $authPresent = $request.Headers.ContainsKey("Authorization")
        $textHeaders = @{ "Content-Type" = "text/plain" }

        if ($path.StartsWith("/cache-")) {
            $authorization = if ($authPresent) { $request.Headers["Authorization"] } else { "" }
            $tenant = if ($authorization -eq "Bearer cache-tenant-a-secret") {
                "tenant-a"
            } elseif ($authorization -eq "Bearer cache-tenant-b-secret") {
                "tenant-b"
            } else {
                "anonymous"
            }
            $language = if ($request.Headers.ContainsKey("Accept-Language")) {
                $request.Headers["Accept-Language"]
            } else {
                "none"
            }
            $cacheKey = "$($request.Target)|$tenant|$language"
            $count = if ($script:cacheCounts.ContainsKey($cacheKey)) {
                [int]$script:cacheCounts[$cacheKey] + 1
            } else {
                1
            }
            $script:cacheCounts[$cacheKey] = $count
            if ($path -eq "/cache-coalesce") {
                Start-Sleep -Milliseconds 250
            }
            $textHeaders["Cache-Control"] = "private, max-age=60"
            $textHeaders["ETag"] = '"' + "$tenant-$language-v1" + '"'
            $textHeaders["Vary"] = "Authorization, Accept-Language"
            $textHeaders["X-Fixture-Request-Count"] = [string]$count
            $body = "tenant=$tenant language=$language count=$count"
            Write-Response -Stream $stream -Status 200 -Reason "OK" -Headers $textHeaders -Body $utf8.GetBytes($body)
            return
        }

        if ($path -eq "/ok") {
            $textHeaders["ETag"] = '"root-v1"'
            $textHeaders["Vary"] = "Accept-Language"
            Write-Response -Stream $stream -Status 200 -Reason "OK" -Headers $textHeaders -Body $utf8.GetBytes("ROOT")
        } elseif ($path -eq "/auth-check") {
            $body = if ($authPresent) { "auth=present" } else { "auth=absent" }
            Write-Response -Stream $stream -Status 200 -Reason "OK" -Headers $textHeaders -Body $utf8.GetBytes($body)
        } elseif ($path -eq "/redirect-same") {
            Write-Response -Stream $stream -Status 302 -Reason "Found" -Headers @{ "Location" = "/auth-check" } -Body ([byte[]]::new(0))
        } elseif ($path -eq "/redirect-cross") {
            Write-Response -Stream $stream -Status 302 -Reason "Found" -Headers @{ "Location" = "$OriginB/auth-check" } -Body ([byte[]]::new(0))
        } elseif ($path -eq "/redirect-disallowed") {
            Write-Response -Stream $stream -Status 302 -Reason "Found" -Headers @{ "Location" = "http://127.0.0.1:1/never?token=GDSPATIAL_HTTP_SMOKE_SECRET" } -Body ([byte[]]::new(0))
        } elseif ($path -eq "/retry") {
            $script:retryCount++
            if ($script:retryCount -le 2) {
                Write-Response -Stream $stream -Status 503 -Reason "Retry" -Headers $textHeaders -Body $utf8.GetBytes("retry")
            } else {
                Write-Response -Stream $stream -Status 200 -Reason "OK" -Headers $textHeaders -Body $utf8.GetBytes("retried")
            }
        } elseif ($path -eq "/loop") {
            Write-Response -Stream $stream -Status 302 -Reason "Found" -Headers @{ "Location" = "/loop" } -Body ([byte[]]::new(0))
        } elseif ($path -eq "/oversized-header") {
            Write-Response -Stream $stream -Status 200 -Reason "OK" -Headers @{ "X-Oversized" = ("h" * 70000) } -Body ([byte[]]::new(0))
        } elseif ($path -eq "/oversized-content") {
            Write-Response -Stream $stream -Status 200 -Reason "OK" -Headers $textHeaders -Body ([byte[]]::new(0)) -DeclaredLength 536870913
        } elseif ($path -eq "/truncated") {
            Write-Response -Stream $stream -Status 200 -Reason "OK" -Headers $textHeaders -Body $utf8.GetBytes("abc") -DeclaredLength 10
        } elseif ($path -eq "/query") {
            Write-Response -Stream $stream -Status 200 -Reason "OK" -Headers $textHeaders -Body $utf8.GetBytes("query")
        } else {
            Write-Response -Stream $stream -Status 404 -Reason "Not Found" -Headers $textHeaders -Body $utf8.GetBytes("missing")
        }
    }
    finally {
        $Client.Dispose()
    }
}

function Handle-TlsClient {
    param(
        [Net.Sockets.TcpClient]$Client,
        [Security.Cryptography.X509Certificates.X509Certificate2]$Certificate,
        [string]$OriginA,
        [string]$SelectionFixtureDirectory
    )

    $ssl = $null
    try {
        $ssl = [Net.Security.SslStream]::new($Client.GetStream(), $false)
        $ssl.AuthenticateAsServer(
            $Certificate,
            $false,
            [Security.Authentication.SslProtocols]::Tls12,
            $false)
        $request = Read-Request -Stream $ssl
        $path = ($request.Target -split '\?', 2)[0]
        if ($path.StartsWith("/selection/", [StringComparison]::Ordinal)) {
            if ([string]::IsNullOrWhiteSpace($SelectionFixtureDirectory)) {
                Write-Response -Stream $ssl -Status 404 -Reason "Not Found" -Headers @{ "Content-Type" = "text/plain" } -Body $utf8.GetBytes("missing")
                return
            }
            $decodedRelative = [Uri]::UnescapeDataString($path.Substring(11))
            if ([string]::IsNullOrWhiteSpace($decodedRelative) -or
                $decodedRelative.Contains("\") -or
                $decodedRelative.Split('/') -contains "..") {
                Write-Response -Stream $ssl -Status 403 -Reason "Forbidden" -Headers @{ "Content-Type" = "text/plain" } -Body $utf8.GetBytes("forbidden")
                return
            }
            $fixtureRoot = [IO.Path]::GetFullPath($SelectionFixtureDirectory)
            $rootPrefix = $fixtureRoot.TrimEnd([IO.Path]::DirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
            $relativePath = $decodedRelative.Replace('/', [IO.Path]::DirectorySeparatorChar)
            $fixturePath = [IO.Path]::GetFullPath((Join-Path $fixtureRoot $relativePath))
            if (-not $fixturePath.StartsWith($rootPrefix, [StringComparison]::OrdinalIgnoreCase) -or
                -not (Test-Path -LiteralPath $fixturePath -PathType Leaf)) {
                Write-Response -Stream $ssl -Status 404 -Reason "Not Found" -Headers @{ "Content-Type" = "text/plain" } -Body $utf8.GetBytes("missing")
                return
            }
            $extension = [IO.Path]::GetExtension($fixturePath).ToLowerInvariant()
            $contentType = if ($extension -eq ".json") {
                "application/json"
            } elseif ($extension -eq ".glb") {
                "model/gltf-binary"
            } else {
                "application/octet-stream"
            }
            Write-Response `
                -Stream $ssl `
                -Status 200 `
                -Reason "OK" `
                -Headers @{ "Content-Type" = $contentType } `
                -Body ([IO.File]::ReadAllBytes($fixturePath))
        } elseif ($path -eq "/redirect-downgrade") {
            Write-Response `
                -Stream $ssl `
                -Status 302 `
                -Reason "Found" `
                -Headers @{ "Location" = "$OriginA/ok" } `
                -Body ([byte[]]::new(0))
        } elseif ($path -eq "/stall") {
            Start-Sleep -Seconds 2
        } else {
            Write-Response `
                -Stream $ssl `
                -Status 200 `
                -Reason "OK" `
                -Headers @{ "Content-Type" = "text/plain" } `
                -Body $utf8.GetBytes("TLS")
        }
    }
    catch [Security.Authentication.AuthenticationException] {
        # Expected when the client deliberately rejects this self-signed fixture.
    }
    catch [IO.IOException] {
        # Expected when a timeout test closes the TLS stream while the server stalls.
    }
    finally {
        if ($null -ne $ssl) {
            $ssl.Dispose()
        }
        $Client.Dispose()
    }
}

try {
    $certificateState = New-LoopbackCertificate
    $listenerA.Start()
    $listenerB.Start()
    $listenerTls.Start()
    $originA = "http://127.0.0.1:$(([Net.IPEndPoint]$listenerA.LocalEndpoint).Port)"
    $originB = "http://127.0.0.1:$(([Net.IPEndPoint]$listenerB.LocalEndpoint).Port)"
    $originTls = "https://127.0.0.1:$(([Net.IPEndPoint]$listenerTls.LocalEndpoint).Port)"
    [IO.File]::WriteAllText(
        $ReadyPath,
        (([ordered]@{
            origin_a = $originA
            origin_b = $originB
            origin_tls = $originTls
            ca_bundle = $CertificatePath
        } | ConvertTo-Json -Compress) + "`n"),
        $utf8)

    while (-not (Test-Path -LiteralPath $StopPath)) {
        if ($listenerA.Pending()) {
            Handle-Client -Client $listenerA.AcceptTcpClient() -Name "A" -OriginB $originB
        }
        if ($listenerB.Pending()) {
            Handle-Client -Client $listenerB.AcceptTcpClient() -Name "B" -OriginB $originB
        }
        if ($listenerTls.Pending()) {
            Handle-TlsClient `
                -Client $listenerTls.AcceptTcpClient() `
                -Certificate $certificateState.Certificate `
                -OriginA $originA `
                -SelectionFixtureDirectory $SelectionFixtureDirectory
        }
        Start-Sleep -Milliseconds 2
    }
}
finally {
    $listenerA.Stop()
    $listenerB.Stop()
    $listenerTls.Stop()
    if ($null -ne $certificateState) {
        $certificateState.Certificate.Dispose()
    }
}
