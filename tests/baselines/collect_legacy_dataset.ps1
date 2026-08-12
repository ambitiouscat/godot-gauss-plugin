param(
    [string]$GaussTestPath,
    [string]$OutputPath,
    [int]$ViewportWidth = 1920,
    [int]$ViewportHeight = 1080
)

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path

if ([string]::IsNullOrWhiteSpace($GaussTestPath)) {
    $GaussTestPath = Join-Path (Split-Path $repoRoot -Parent) 'gauss-test'
}
$GaussTestPath = (Resolve-Path -LiteralPath $GaussTestPath).Path

if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    $OutputPath = Join-Path $repoRoot 'tests\.artifacts\legacy-dataset-baseline.json'
}
if (-not [IO.Path]::IsPathRooted($OutputPath)) {
    $OutputPath = Join-Path $repoRoot $OutputPath
}

$ldgPath = Join-Path $GaussTestPath 'ldg_plys'
$tileSetPath = Join-Path $ldgPath 'tileSet.json'
if (-not (Test-Path -LiteralPath $tileSetPath -PathType Leaf)) {
    throw "Legacy dataset manifest not found: $tileSetPath"
}

function Get-PlyHeaderMetadata {
    param([Parameter(Mandatory)][string]$Path)

    $typeSizes = @{
        char = 1; uchar = 1; int8 = 1; uint8 = 1
        short = 2; ushort = 2; int16 = 2; uint16 = 2
        int = 4; uint = 4; int32 = 4; uint32 = 4
        float = 4; float32 = 4; double = 8; float64 = 8
    }
    $stream = [IO.File]::OpenRead($Path)
    try {
        $reader = [IO.StreamReader]::new($stream, [Text.Encoding]::ASCII, $false, 4096, $true)
        try {
            $format = ''
            $currentElement = ''
            [long]$vertexCount = 0
            [long]$vertexStride = 0
            [int]$lineCount = 0
            while (-not $reader.EndOfStream) {
                $line = $reader.ReadLine()
                $lineCount++
                if ($lineCount -gt 4096) {
                    throw "PLY header exceeds 4096 lines: $Path"
                }
                if ($line -eq 'end_header') {
                    break
                }
                $parts = @($line -split '\s+' | Where-Object { $_ })
                if ($parts.Count -eq 0) {
                    continue
                }
                if ($parts[0] -eq 'format' -and $parts.Count -ge 2) {
                    $format = $parts[1]
                } elseif ($parts[0] -eq 'element' -and $parts.Count -ge 3) {
                    $currentElement = $parts[1]
                    if ($currentElement -eq 'vertex') {
                        $vertexCount = [long]$parts[2]
                    }
                } elseif ($parts[0] -eq 'property' -and $currentElement -eq 'vertex') {
                    if ($parts.Count -lt 3 -or $parts[1] -eq 'list') {
                        throw "Unsupported vertex property in baseline parser: $line"
                    }
                    if (-not $typeSizes.ContainsKey($parts[1])) {
                        throw "Unknown PLY scalar type '$($parts[1])' in $Path"
                    }
                    $vertexStride += [long]$typeSizes[$parts[1]]
                }
            }
            if ($format -ne 'binary_little_endian') {
                throw "Expected binary_little_endian PLY, found '$format': $Path"
            }
            if ($vertexCount -lt 0 -or $vertexStride -le 0) {
                throw "Invalid vertex declaration in $Path"
            }
            return [ordered]@{
                vertex_count = $vertexCount
                vertex_stride_bytes = $vertexStride
                format = $format
            }
        } finally {
            $reader.Dispose()
        }
    } finally {
        $stream.Dispose()
    }
}

$plyFiles = @(Get-ChildItem -LiteralPath $ldgPath -Filter '*.ply' -File | Sort-Object Name)
if ($plyFiles.Count -ne 39) {
    throw "Expected 39 PLY files, found $($plyFiles.Count) in $ldgPath"
}

$entries = [System.Collections.Generic.List[object]]::new()
$destinationFiles = [System.Collections.Generic.List[IO.FileInfo]]::new()
[long]$totalPoints = 0
[long]$totalSourceBytes = 0
[long]$totalImportedBytes = 0

foreach ($ply in $plyFiles) {
    $header = Get-PlyHeaderMetadata -Path $ply.FullName
    $importMetadataPath = "$($ply.FullName).import"
    $destinationPath = $null
    if (Test-Path -LiteralPath $importMetadataPath -PathType Leaf) {
        $importMetadata = Get-Content -LiteralPath $importMetadataPath -Raw -Encoding UTF8
        $match = [regex]::Match($importMetadata, '(?m)^path="res://([^"]+)"')
        if ($match.Success) {
            $destinationPath = Join-Path $GaussTestPath ($match.Groups[1].Value -replace '/', '\')
        }
    }

    $destination = $null
    if ($destinationPath -and (Test-Path -LiteralPath $destinationPath -PathType Leaf)) {
        $destination = Get-Item -LiteralPath $destinationPath
        $destinationFiles.Add($destination)
        $totalImportedBytes += [long]$destination.Length
    }

    $totalPoints += [long]$header.vertex_count
    $totalSourceBytes += [long]$ply.Length
    $entries.Add([ordered]@{
        source = "ldg_plys/$($ply.Name)"
        source_bytes = [long]$ply.Length
        source_sha256 = (Get-FileHash -LiteralPath $ply.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        vertex_count = [long]$header.vertex_count
        vertex_stride_bytes = [long]$header.vertex_stride_bytes
        import_metadata_present = Test-Path -LiteralPath $importMetadataPath -PathType Leaf
        imported_resource = if ($destination) { ".godot/imported/$($destination.Name)" } else { $null }
        imported_resource_bytes = if ($destination) { [long]$destination.Length } else { 0 }
        imported_resource_sha256 = if ($destination) { (Get-FileHash -LiteralPath $destination.FullName -Algorithm SHA256).Hash.ToLowerInvariant() } else { $null }
        imported_resource_written_at = if ($destination) { $destination.LastWriteTime.ToString('o') } else { $null }
    })
}

$firstImported = $destinationFiles | Sort-Object LastWriteTime | Select-Object -First 1
$lastImported = $destinationFiles | Sort-Object LastWriteTime | Select-Object -Last 1
$importSpanSeconds = if ($firstImported -and $lastImported) { ($lastImported.LastWriteTime - $firstImported.LastWriteTime).TotalSeconds } else { $null }

[long]$serializedFloatBytes = $totalPoints * 240
[long]$serializedByteBytes = $totalPoints * 240
[long]$serializedXyzBytes = $totalPoints * 12
[long]$serializedPayloadBytes = $serializedFloatBytes + $serializedByteBytes + $serializedXyzBytes

[long]$sortElementCount = $totalPoints * 10
[long]$partitionSize = 4096
[long]$partitionCount = [long][Math]::Ceiling($sortElementCount / [double]$partitionSize)
[long]$tileWidth = [long][Math]::Ceiling($ViewportWidth / 16.0)
[long]$tileHeight = [long][Math]::Ceiling($ViewportHeight / 16.0)
$gpu = [ordered]@{
    splats = $totalPoints * 240
    culled_splats = $totalPoints * 64
    grid_dimensions = 24
    histogram = 4 + (1 + 4 * 256 + $partitionCount * 256) * 4
    sort_keys = $sortElementCount * 8
    sort_values = $sortElementCount * 8
    splat_instance_ids = $totalPoints * 8
    instance_transforms = $plyFiles.Count * 64
    uniforms = 32
    tile_bounds = $tileWidth * $tileHeight * 8
    tile_splat_pos = 16
    render_texture_rgba32f = [long]$ViewportWidth * $ViewportHeight * 16
    depth_texture_r32f = [long]$ViewportWidth * $ViewportHeight * 4
}
[long]$gpuTotal = 0
foreach ($value in $gpu.Values) {
    $gpuTotal += [long]$value
}
$gpu['total'] = $gpuTotal

$medianSource = $plyFiles | Sort-Object Length | Select-Object -Index ([Math]::Floor($plyFiles.Count / 2))
$report = [ordered]@{
    schema = 'gdgs-legacy-baseline-v1'
    captured_at = (Get-Date).ToString('o')
    repository_commit = (git -C $repoRoot rev-parse HEAD).Trim()
    dataset = [ordered]@{
        path = $ldgPath
        redistribution_status = 'Local acceptance dataset only; redistribution rights have not been established'
        tileset_bytes = (Get-Item -LiteralPath $tileSetPath).Length
        tileset_sha256 = (Get-FileHash -LiteralPath $tileSetPath -Algorithm SHA256).Hash.ToLowerInvariant()
        ply_count = $plyFiles.Count
        source_bytes = $totalSourceBytes
        point_count = $totalPoints
        vertex_stride_bytes = @($entries | ForEach-Object { $_['vertex_stride_bytes'] } | Sort-Object -Unique)
        representative_single_file = "ldg_plys/$($medianSource.Name)"
    }
    editor_scan_artifacts = [ordered]@{
        import_metadata_count = @($plyFiles | Where-Object { Test-Path -LiteralPath "$($_.FullName).import" -PathType Leaf }).Count
        imported_resource_count = $destinationFiles.Count
        imported_resource_bytes = $totalImportedBytes
        first_imported_at = if ($firstImported) { $firstImported.LastWriteTime.ToString('o') } else { $null }
        last_imported_at = if ($lastImported) { $lastImported.LastWriteTime.ToString('o') } else { $null }
        observed_output_timestamp_span_seconds = $importSpanSeconds
    }
    cpu_payload_model = [ordered]@{
        point_data_float_bytes = $serializedFloatBytes
        point_data_byte_bytes = $serializedByteBytes
        xyz_bytes = $serializedXyzBytes
        serialized_payload_bytes = $serializedPayloadBytes
        bytes_per_splat = 492
        note = 'Logical serialized array payload only; decoder temporaries, Variant/Array overhead, registry copies, allocator overhead, and editor process baseline are excluded.'
    }
    gpu_all_loaded_model = [ordered]@{
        viewport = @($ViewportWidth, $ViewportHeight)
        render_state_count = 1
        allocations = $gpu
        note = 'Formula mirror of the current GaussianGpuStateCache for one render state. Driver allocation granularity and additional RenderingDevice overhead are excluded.'
    }
    limitations = @(
        'The 39-file editor-scan duration is reconstructed from existing imported-resource timestamps; it is not a fresh destructive reimport.',
        'Actual process RSS and driver-reported VRAM require a controlled Godot run and are recorded by the companion single-file benchmark.',
        'The local dataset is hashed for acceptance but is not copied into this repository.'
    )
    files = $entries
}

$outputDirectory = Split-Path $OutputPath -Parent
New-Item -ItemType Directory -Path $outputDirectory -Force | Out-Null
[IO.File]::WriteAllText($OutputPath, ($report | ConvertTo-Json -Depth 10), [Text.UTF8Encoding]::new($false))

Write-Output "baseline_report=$OutputPath"
Write-Output "ply_count=$($plyFiles.Count)"
Write-Output "point_count=$totalPoints"
Write-Output "source_bytes=$totalSourceBytes"
Write-Output "imported_resource_bytes=$totalImportedBytes"
Write-Output "import_span_seconds=$importSpanSeconds"
Write-Output "serialized_payload_bytes=$serializedPayloadBytes"
Write-Output "gpu_model_bytes=$gpuTotal"
Write-Output "representative_source=$($medianSource.FullName)"
