[CmdletBinding()]
param(
    [string]$CMakeExecutable = "cmake"
)

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$nativeSource = Join-Path $repositoryRoot "native"
$artifactParent = Join-Path $repositoryRoot "tests\.artifacts\lifecycle-contract"
$runRoot = Join-Path $artifactParent ([Guid]::NewGuid().ToString("N"))
$buildRoot = Join-Path $runRoot "build"

New-Item -ItemType Directory -Path $runRoot -Force | Out-Null

try {
    & $CMakeExecutable `
        -S $nativeSource `
        -B $buildRoot `
        -G Ninja `
        -DGDSPATIAL_EDITION=complete `
        -DGDSPATIAL_CONTRACT_ONLY=ON `
        -DGDSPATIAL_BUILD_SKELETON_TESTS=ON
    if ($LASTEXITCODE -ne 0) {
        throw "Lifecycle contract configure failed with exit code $LASTEXITCODE."
    }

    & $CMakeExecutable --build $buildRoot --target gdspatial_lifecycle_contract_test
    if ($LASTEXITCODE -ne 0) {
        throw "Lifecycle contract build failed with exit code $LASTEXITCODE."
    }

    $executablePath = Join-Path $buildRoot "gdspatial_lifecycle_contract_test.exe"
    if (-not (Test-Path -LiteralPath $executablePath -PathType Leaf)) {
        $executablePath = Join-Path $buildRoot "gdspatial_lifecycle_contract_test"
    }
    if (-not (Test-Path -LiteralPath $executablePath -PathType Leaf)) {
        throw "Lifecycle contract executable is missing from $buildRoot."
    }

    $output = & $executablePath 2>&1
    if ($LASTEXITCODE -ne 0) {
        throw "Lifecycle contract executable failed:`n$($output -join "`n")"
    }
    $joinedOutput = $output -join "`n"
    if (-not $joinedOutput.Contains("[gdspatial-lifecycle] PASS")) {
        throw "Lifecycle contract executable did not emit its PASS marker:`n$joinedOutput"
    }

    Write-Host $joinedOutput
}
finally {
    if (Test-Path -LiteralPath $runRoot) {
        $resolvedRunRoot = (Resolve-Path -LiteralPath $runRoot).Path
        $resolvedArtifactParent = (Resolve-Path -LiteralPath $artifactParent).Path
        if (-not $resolvedRunRoot.StartsWith($resolvedArtifactParent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to remove unexpected validation directory: $resolvedRunRoot"
        }
        Remove-Item -LiteralPath $resolvedRunRoot -Recurse -Force
    }
}

exit 0
