param([string]$RepoRoot = "")

$ErrorActionPreference = "Stop"
if ([string]::IsNullOrWhiteSpace($RepoRoot)) {
    $RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
} else {
    $RepoRoot = (Resolve-Path $RepoRoot).Path
}

function Read-Utf8([string]$RelativePath) {
    return Get-Content -Raw -Encoding UTF8 -LiteralPath (
        Join-Path $RepoRoot ($RelativePath -replace "/", "\")
    )
}

function Require([bool]$Condition, [string]$Message) {
    if (-not $Condition) { throw "[v4-profile] $Message" }
}

function Get-CppFunctionBody([string]$Text, [string]$FunctionAnchor) {
    $anchorIndex = $Text.IndexOf($FunctionAnchor, [StringComparison]::Ordinal)
    Require ($anchorIndex -ge 0) "runtime function anchor is missing: $FunctionAnchor"

    $openBrace = -1
    $depth = 0
    $inLineComment = $false
    $inBlockComment = $false
    $inString = $false
    $inCharacter = $false
    $escaped = $false
    for ($index = $anchorIndex + $FunctionAnchor.Length; $index -lt $Text.Length; $index++) {
        $character = $Text[$index]
        $nextCharacter = if ($index + 1 -lt $Text.Length) {
            $Text[$index + 1]
        } else {
            [char]0
        }

        if ($inLineComment) {
            if ($character -eq [char]10) { $inLineComment = $false }
            continue
        }
        if ($inBlockComment) {
            if ($character -eq [char]42 -and $nextCharacter -eq [char]47) {
                $inBlockComment = $false
                $index++
            }
            continue
        }
        if ($inString) {
            if ($escaped) {
                $escaped = $false
            } elseif ($character -eq [char]92) {
                $escaped = $true
            } elseif ($character -eq [char]34) {
                $inString = $false
            }
            continue
        }
        if ($inCharacter) {
            if ($escaped) {
                $escaped = $false
            } elseif ($character -eq [char]92) {
                $escaped = $true
            } elseif ($character -eq [char]39) {
                $inCharacter = $false
            }
            continue
        }
        if ($character -eq [char]47 -and $nextCharacter -eq [char]47) {
            $inLineComment = $true
            $index++
            continue
        }
        if ($character -eq [char]47 -and $nextCharacter -eq [char]42) {
            $inBlockComment = $true
            $index++
            continue
        }
        if ($character -eq [char]34) {
            $inString = $true
            continue
        }
        if ($character -eq [char]39) {
            $inCharacter = $true
            continue
        }
        if ($character -eq [char]123) {
            if ($openBrace -lt 0) { $openBrace = $index }
            $depth++
            continue
        }
        if ($character -eq [char]125 -and $openBrace -ge 0) {
            $depth--
            if ($depth -eq 0) {
                return $Text.Substring($openBrace, $index - $openBrace + 1)
            }
        }
    }
    Require ($openBrace -ge 0) "runtime function body is missing: $FunctionAnchor"
    throw "[v4-profile] runtime function body is unterminated: $FunctionAnchor"
}


$header = Read-Utf8 "native/include/gdspatial/gaussian/gdspatial_gaussian_streaming_profile.h"
$source = Read-Utf8 "native/src/features/gaussian/gdspatial_gaussian_streaming_profile.cpp"
$runtime = Read-Utf8 "native/include/gdspatial/core/spatial_feature_prepare_contract.h"
$rendererRuntime = Read-Utf8 "native/src/features/gaussian/godot_gaussian_renderer_runtime.cpp"

$resolvedProfileParser = Get-CppFunctionBody `
    $rendererRuntime `
    "parse_resolved_renderer_profile"
$parserIdentityAllowlistMatch = [Regex]::Match(
    $resolvedProfileParser,
    '(?s)profile_identity\s*!=\s*"gdspatial\.gaussian\.streaming_profile\.v1".*?classes\.is_empty\(\)'
)
Require $parserIdentityAllowlistMatch.Success `
    "resolved-profile parser identity allowlist is not structurally locatable"
$parserIdentityAllowlist = $parserIdentityAllowlistMatch.Value
foreach ($profileVersion in @("v1", "v2", "v3", "v4")) {
    $profileIdentity = "gdspatial.gaussian.streaming_profile.$profileVersion"
    $identityComparison = 'profile_identity\s*!=\s*"' +
        [Regex]::Escape($profileIdentity) + '"'
    Require ([Regex]::IsMatch($parserIdentityAllowlist, $identityComparison)) `
        "resolved-profile parser does not admit $profileIdentity in its identity allowlist"
}

$parserPolicyGateMatch = [Regex]::Match(
    $resolvedProfileParser,
    '(?s)if\s*\(\s*profile_identity\s*!=.*?(?=\s*if\s*\(\s*!value\.has\(\s*"v3_policy"\s*\))'
)
Require $parserPolicyGateMatch.Success `
    "resolved-profile parser v3 policy gate is not structurally locatable"
$parserPolicyGate = $parserPolicyGateMatch.Value
foreach ($profileVersion in @("v3", "v4")) {
    $profileIdentity = "gdspatial.gaussian.streaming_profile.$profileVersion"
    $identityComparison = 'profile_identity\s*!=\s*"' +
        [Regex]::Escape($profileIdentity) + '"'
    Require ([Regex]::IsMatch($parserPolicyGate, $identityComparison)) `
        "resolved-profile parser does not route $profileIdentity through the v3 page-ready policy"
}
foreach ($profileVersion in @("v1", "v2")) {
    $profileIdentity = "gdspatial.gaussian.streaming_profile.$profileVersion"
    $identityComparison = 'profile_identity\s*!=\s*"' +
        [Regex]::Escape($profileIdentity) + '"'
    Require (-not [Regex]::IsMatch($parserPolicyGate, $identityComparison)) `
        "resolved-profile parser must keep $profileIdentity outside the v3 page-ready policy"
}
Require ([Regex]::IsMatch($parserPolicyGate, '(?s)\breturn\s+true\s*;')) `
    "resolved-profile parser page-ready policy gate lost its fail-through branch"

$configureBudget = Get-CppFunctionBody `
    $rendererRuntime `
    "GodotGaussianRendererRuntime::configure_budget"
$pageReadyProfileMatch = [Regex]::Match(
    $configureBudget,
    '(?s)\bconst\s+bool\s+page_ready_profile\s*=\s*(?<expression>.*?);'
)
Require $pageReadyProfileMatch.Success `
    "configure_budget page-ready profile expression is not structurally locatable"
$pageReadyProfileExpression = $pageReadyProfileMatch.Groups["expression"].Value
foreach ($profileVersion in @("v3", "v4")) {
    $profileIdentity = "gdspatial.gaussian.streaming_profile.$profileVersion"
    $identityComparison = 'profile_identity\s*==\s*"' +
        [Regex]::Escape($profileIdentity) + '"'
    Require ([Regex]::IsMatch($pageReadyProfileExpression, $identityComparison)) `
        "configure_budget does not classify $profileIdentity as page-ready"
}
foreach ($profileVersion in @("v1", "v2")) {
    $profileIdentity = "gdspatial.gaussian.streaming_profile.$profileVersion"
    $identityComparison = 'profile_identity\s*==\s*"' +
        [Regex]::Escape($profileIdentity) + '"'
    Require (-not [Regex]::IsMatch($pageReadyProfileExpression, $identityComparison)) `
        "configure_budget must keep $profileIdentity outside the page-ready profile"
}
Require ([Regex]::IsMatch(
    $configureBudget,
    '(?s)page_ready_profile\s*!=\s*\(\s*page_upload_slice_bytes\s*!=\s*0\s*\).*?page_ready_profile\s*&&.*?page_upload_slice_bytes\s*%\s*config\.allocation_alignment_bytes'
)) "configure_budget page-ready profile no longer enforces upload-slice semantics"
Require ([Regex]::IsMatch(
    $configureBudget,
    '(?s)page_ready_profile\s*&&.*?page_upload_slice_bytes\s*>\s*config\.upload_bytes_per_frame'
)) "configure_budget no longer caps page upload slices at upload_bytes_per_frame"
Require ([Regex]::IsMatch(
    $configureBudget,
    '(?s)page_ready_profile\s*&&.*?page_upload_slice_bytes\s*>\s*config\.staging_bytes'
)) "configure_budget no longer caps page upload slices at staging_bytes"

Require ($header.Contains("HIERARCHICAL_CHUNK_FRONTIER = 3")) "policy 3 is not frozen"
Require ($runtime.Contains("publication_policy_hierarchical_chunk_frontier = 3")) "runtime policy 3 is missing"
foreach ($property in @(
    "hierarchical_interactive_error_pixels",
    "hierarchical_settled_error_pixels",
    "hierarchical_interactive_maximum_lod_index",
    "hierarchical_maximum_active_splats_per_view",
    "hierarchical_maximum_count_chunks_per_frame",
    "hierarchical_maximum_upgrade_chunks_per_frame",
    "hierarchical_maximum_presented_camera_age_frames",
    "hierarchical_transition_policy"
)) {
    Require ($header.Contains("set_$property") -and $header.Contains("get_$property")) "missing header property $property"
    Require ($source.Contains("set_$property") -and $source.Contains("get_$property")) "missing source property $property"
}
Require ($source.Contains('"gdspatial.gaussian.streaming_profile.v4"')) "v4 identity is missing"
Require ($source.Contains('"gdspatial-gaussian-streaming-profile-snapshot-v4"')) "v4 snapshot schema is missing"
Require ($source.Contains('"HIERARCHICAL_CHUNK_FRONTIER"')) "v4 policy name is missing"
Require ($source.Contains('"GAUSSIAN_V4_ACTIVATION_REQUIRED"')) "v4 fail-closed activation is missing"
Require ($source.Contains('"GAUSSIAN_V4_POLICY_INVALID"')) "v4 field validation is missing"

Write-Output "[v4-profile] PASS"
