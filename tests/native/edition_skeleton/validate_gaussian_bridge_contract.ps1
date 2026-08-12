[CmdletBinding()]
param()

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$manifestPath = Join-Path $repositoryRoot "native\contracts\gaussian-gdscript-renderer-bridge.json"
$manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
$checks = 0

function Assert-Condition {
    param(
        [bool]$Condition,
        [string]$Message
    )

    if (-not $Condition) {
        throw $Message
    }
    $script:checks++
}

Assert-Condition `
    ($manifest.schema_version -eq "gdspatial-gaussian-gdscript-renderer-bridge-v1") `
    "Unexpected Gaussian bridge schema."
Assert-Condition `
    ($manifest.renderer_owner -eq "gdscript_glsl_authoritative") `
    "The current GDScript/GLSL renderer must remain authoritative."
Assert-Condition `
    ($manifest.addon_root -eq "addons/gdgs") `
    "The bridge must point at the existing addons/gdgs renderer."

$entrypoints = @{}
foreach ($property in $manifest.runtime_entrypoints.PSObject.Properties) {
    $entrypoints[$property.Name] = [string]$property.Value
    Assert-Condition `
        ($entrypoints[$property.Name].StartsWith("addons/gdgs/", [StringComparison]::Ordinal)) `
        "Entrypoint '$($property.Name)' escaped addons/gdgs."
}

foreach ($relativeAsset in $manifest.required_assets) {
    $relativeAssetText = [string]$relativeAsset
    Assert-Condition `
        (-not [System.IO.Path]::IsPathRooted($relativeAssetText)) `
        "Bridge asset must be repository-relative: $relativeAssetText"
    Assert-Condition `
        (-not ($relativeAssetText -split '[\\/]' | Where-Object { $_ -eq '..' })) `
        "Bridge asset contains a parent traversal: $relativeAssetText"
    Assert-Condition `
        (Test-Path -LiteralPath (Join-Path $repositoryRoot $relativeAssetText) -PathType Leaf) `
        "Bridge asset is missing: $relativeAssetText"
}

foreach ($methodContract in $manifest.method_contracts) {
    $entrypointName = [string]$methodContract.entrypoint
    $methodName = [string]$methodContract.method
    Assert-Condition `
        ($entrypoints.ContainsKey($entrypointName)) `
        "Method '$methodName' refers to unknown entrypoint '$entrypointName'."

    $scriptPath = Join-Path $repositoryRoot $entrypoints[$entrypointName]
    $scriptText = Get-Content -LiteralPath $scriptPath -Raw -Encoding UTF8
    $escapedMethod = [Regex]::Escape($methodName)
    Assert-Condition `
        ([Regex]::IsMatch($scriptText, "(?m)^func\s+$escapedMethod\s*\(")) `
        "Bridge method '$methodName' is missing from '$entrypointName'."
}

$migratedRendererFiles = @(
    Get-ChildItem -LiteralPath (Join-Path $repositoryRoot "native") -Recurse -File |
        Where-Object { $_.Extension -in @(".gd", ".glsl", ".gdshader", ".ply", ".splat") }
)
Assert-Condition `
    ($migratedRendererFiles.Count -eq 0) `
    "Renderer assets were copied into native; keep addons/gdgs authoritative: $($migratedRendererFiles.FullName -join ', ')"

$stateCacheText = Get-Content `
    -LiteralPath (Join-Path $repositoryRoot "addons\gdgs\runtime\render\gaussian_gpu_state_cache.gd") `
    -Raw `
    -Encoding UTF8
$pagedStateCacheText = Get-Content `
    -LiteralPath (Join-Path $repositoryRoot "addons\gdgs\runtime\render\gaussian_paged_gpu_state_cache.gd") `
    -Raw `
    -Encoding UTF8
$pagedRendererText = Get-Content `
    -LiteralPath (Join-Path $repositoryRoot "addons\gdgs\runtime\render\gaussian_paged_renderer.gd") `
    -Raw `
    -Encoding UTF8
$pagedPrefixBlockSumsText = Get-Content `
    -LiteralPath (Join-Path $repositoryRoot "addons\gdgs\runtime\render\shaders\compute\gsplat_paged_prefix_block_sums.glsl") `
    -Raw `
    -Encoding UTF8
$pagedGroupCompleteText = Get-Content `
    -LiteralPath (Join-Path $repositoryRoot "addons\gdgs\runtime\render\shaders\compute\gsplat_paged_group_complete.glsl") `
    -Raw `
    -Encoding UTF8
$pagedRenderShaderText = Get-Content `
    -LiteralPath (Join-Path $repositoryRoot "addons\gdgs\runtime\render\shaders\compute\gsplat_paged_render.glsl") `
    -Raw `
    -Encoding UTF8
$deviceContextText = Get-Content `
    -LiteralPath (Join-Path $repositoryRoot "addons\gdgs\runtime\render\gaussian_rendering_device_context.gd") `
    -Raw `
    -Encoding UTF8
$nativeRuntimeText = Get-Content `
    -LiteralPath (Join-Path $repositoryRoot "native\src\features\gaussian\godot_gaussian_renderer_runtime.cpp") `
    -Raw `
    -Encoding UTF8
$nativeRuntimeHeaderText = Get-Content `
    -LiteralPath (Join-Path $repositoryRoot "native\include\gdspatial\gaussian\godot_gaussian_renderer_runtime.h") `
    -Raw `
    -Encoding UTF8
$legacyPayloadText = Get-Content `
    -LiteralPath (Join-Path $repositoryRoot "native\src\features\gaussian\legacy_ldg_gaussian_payload.cpp") `
    -Raw `
    -Encoding UTF8
$legacyContentIdentityText = Get-Content `
    -LiteralPath (Join-Path $repositoryRoot "native\src\features\gaussian\legacy_ldg_content_identity.cpp") `
    -Raw `
    -Encoding UTF8
$legacyBridgeHeaderText = Get-Content `
    -LiteralPath (Join-Path $repositoryRoot "native\include\gdspatial\gaussian\legacy_ldg_godot_bridge.h") `
    -Raw `
    -Encoding UTF8
$legacyAdapterText = Get-Content `
    -LiteralPath (Join-Path $repositoryRoot "native\src\features\gaussian\legacy_ldg_feature_adapter.cpp") `
    -Raw `
    -Encoding UTF8
$pageSourceHeaderPath = Join-Path `
    $repositoryRoot `
    "native\include\gdspatial\gaussian\godot_gaussian_page_source_resource.h"
$pageSourceSourcePath = Join-Path `
    $repositoryRoot `
    "native\src\features\gaussian\godot_gaussian_page_source_resource.cpp"
$pageSourceHeaderText = if (
    Test-Path -LiteralPath $pageSourceHeaderPath -PathType Leaf
) {
    Get-Content -LiteralPath $pageSourceHeaderPath -Raw -Encoding UTF8
} else {
    ""
}
$pageSourceSourceText = if (
    Test-Path -LiteralPath $pageSourceSourcePath -PathType Leaf
) {
    Get-Content -LiteralPath $pageSourceSourcePath -Raw -Encoding UTF8
} else {
    ""
}
$worldRegistryText = Get-Content `
    -LiteralPath (Join-Path $repositoryRoot "addons\gdgs\runtime\render\gaussian_world_registry.gd") `
    -Raw `
    -Encoding UTF8
$nativeCMakeText = Get-Content `
    -LiteralPath (Join-Path $repositoryRoot "native\CMakeLists.txt") `
    -Raw `
    -Encoding UTF8

Assert-Condition `
    ($stateCacheText.Contains('wrap_borrowed_storage_buffer(native_buffer_rid)')) `
    "Production GDScript must borrow the native arena-owned resident RID."
Assert-Condition `
    ($stateCacheText.Contains('&"write_upload_slice"')) `
    "Production GDScript must route immutable page writes through the native arena."
Assert-Condition `
    (-not $stateCacheText.Contains('_resident_page_context.device.buffer_update')) `
    "GDScript must not write the resident page RID outside native arena validation."
Assert-Condition `
    (-not $stateCacheText.Contains('release_rid_ownership(')) `
    "GDScript must never transfer resident RID ownership after native admission."
Assert-Condition `
    ($deviceContextText.Contains('func wrap_borrowed_storage_buffer(rid: RID)')) `
    "The RenderingDevice context must expose an explicitly borrowed descriptor wrapper."
Assert-Condition `
    ($nativeRuntimeText.Contains('device->storage_buffer_create(')) `
    "The native device arena must create the physical resident page RID."
Assert-Condition `
    ($nativeRuntimeText.Contains('device->buffer_update(')) `
    "The native device arena must perform bounded physical page writes."
Assert-Condition `
    ($nativeRuntimeText.Contains('device->free_rid(proof.owned_buffer)')) `
    "The native device arena must release retired RIDs from the completion callback."
Assert-Condition `
    ($legacyPayloadText.Contains('output.canonical_sha256')) `
    "Legacy worker preparation must compute the canonical page hash beside the canonical bytes."
Assert-Condition `
    ($legacyPayloadText.Contains("picosha2::hash256_one_by_one")) `
    "Legacy worker hashing must use bounded incremental processing."
Assert-Condition `
    (-not $legacyPayloadText.Contains("picosha2::hash256_hex_string")) `
    "Legacy worker hashing must not let PicoSHA2 duplicate the complete random-access page."
Assert-Condition `
    ([Regex]::IsMatch(
        $legacyContentIdentityText,
        '(?s)sha256_hex\(\s*std::span<const std::byte>.*?' +
        'hash256_one_by_one'
    )) `
    "Legacy raw-content identity hashing must use bounded incremental processing."
Assert-Condition `
    ([Regex]::IsMatch(
        $legacyContentIdentityText,
        '(?s)source_digest\s*=\s*sha256_hex\(source_bytes\).*?' +
        'if\s*\(\s*!is_lower_sha256\(source_digest\)\s*\)\s*\{' +
        '\s*return\s*\{\};'
    )) `
    "Legacy raw-content hash failure must reject the converter identity instead of collapsing sources into one prefix."
Assert-Condition `
    (([Regex]::Matches(
        $legacyContentIdentityText,
        '(?s)identity_digest\s*=\s*sha256_hex\(preimage\).*?' +
        'if\s*\(\s*!is_lower_sha256\(identity_digest\)\s*\)\s*\{' +
        '\s*return\s*\{\};'
    )).Count -eq 2) `
    "Both converter and partitioned identity final hashes must fail closed."
Assert-Condition `
    ($legacyBridgeHeaderText.Contains('GodotGaussianPageSourceResource')) `
    "The internal Legacy Godot resource must carry one validated native page source."
Assert-Condition `
    ([Regex]::IsMatch(
        $worldRegistryText,
        '(?s)LegacyLdgGaussianResource.*?' +
        'describe_page_source'
    )) `
    "The world registry must obtain trusted Legacy metadata through a direct native cast instead of dynamic script getters."
Assert-Condition `
    (-not $pageSourceHeaderText.Contains("get_canonical_point_bytes")) `
    "The validated native page source must not expose whole-page materialization."
Assert-Condition `
    ([Regex]::IsMatch(
        $pageSourceHeaderText,
        '(?s)initialize_page_source.*?' +
        'std::shared_ptr<const GaussianPageDescriptor>.*?' +
        'page_descriptor\(\)'
    )) `
    "The internal page source must own one immutable worker-validated descriptor."
Assert-Condition `
    ([Regex]::IsMatch(
        $pageSourceSourceText,
        '(?s)_bind_methods\(\).*?' +
        'get_payload_byte_count.*?' +
        'get_content_hash'
    )) `
    "The internal page source may bind metadata but must keep initialization and payload access native-only."
Assert-Condition `
    (-not $pageSourceSourceText.Contains(
        'D_METHOD("initialize_page_source"'
    ) -and -not $pageSourceSourceText.Contains(
        'D_METHOD("page_descriptor"'
    ) -and -not $pageSourceSourceText.Contains(
        'D_METHOD("copy_payload_slice"'
    )) `
    "The internal page source must not bind its initializer, descriptor or payload bytes to scripts."
Assert-Condition `
    ([Regex]::IsMatch(
        $legacyBridgeHeaderText,
        'LegacyLdgGaussianResource\s+final\s*:\s*public\s+' +
        'GodotGaussianPageSourceResource'
    )) `
    "The Legacy resource must reuse the internal validated native page source."
Assert-Condition `
    (-not $legacyBridgeHeaderText.Contains("canonical_bytes_")) `
    "The Legacy resource must not duplicate the complete canonical page in a PackedByteArray."
Assert-Condition `
    ($legacyAdapterText.Contains(
        "std::move(built.payload.canonical_bytes)"
    ) -and $legacyAdapterText.Contains(
        "make_gaussian_page_descriptor"
    )) `
    "Legacy worker preparation must move canonical bytes into one validated native page descriptor."
Assert-Condition `
    ($nativeRuntimeHeaderText.Contains("admit_page_source")) `
    "The native runtime must admit an internal validated page source without a render-thread full-page scan."
Assert-Condition `
    ($nativeRuntimeHeaderText.Contains("write_upload_slice_from_source")) `
    "The native runtime must materialize only upload-queue-bounded source slices."
Assert-Condition `
    ([Regex]::IsMatch(
        $nativeRuntimeHeaderText,
        '(?s)struct\s+ResidentPage.*?' +
        'std::shared_ptr<const\s+GaussianPageDescriptor>\s+' +
        'source_descriptor'
    )) `
    "Resident upload state must retain only the immutable C++ descriptor, not a Godot Resource."
Assert-Condition `
    (-not $nativeRuntimeText.Contains(
        "godot::Ref<GodotGaussianPageSourceResource>"
    )) `
    "The render-thread page-source path must not acquire or release a Godot Ref."
Assert-Condition `
    ($nativeRuntimeText.Contains("source_upload_frame_cap(") -and
        [Regex]::IsMatch(
            $nativeRuntimeText,
            '(?s)lifecycle_->begin_frame\s*\(\s*effective_frame_cap\s*,\s*' +
                'page_ready_upload_scheduling_\s*\?\s*page_upload_slice_bytes_\s*:\s*0\s*\)'
        ) -and
        $nativeRuntimeText.Contains(
            'value["source_upload_frame_cap_bytes"]'
        )) `
    "Native page-source uploads must use and report a profile-derived frame cap."
Assert-Condition `
    ([Regex]::IsMatch(
        $worldRegistryText,
        '(?s)LegacyLdgGaussianResource.*?' +
        'describe_page_source.*?' +
        'payload_source'
    )) `
    "The world registry must publish Legacy source metadata without requesting whole-page bytes."
Assert-Condition `
    ($pagedStateCacheText.Contains('&"admit_page_source"')) `
    "The paged cache must route internal Legacy sources through validated native admission."
Assert-Condition `
    ($pagedStateCacheText.Contains('&"write_upload_slice_from_source"')) `
    "The paged cache must upload internal Legacy sources through bounded native slices."
Assert-Condition `
    (-not [Regex]::IsMatch(
        $pagedRendererText,
        '(?s)func\s+_render_reference_batches\s*\(.*?&"collect_stream"'
    )) `
    "The production paged frame path must read bounded telemetry, not the diagnostic overlap stream."
Assert-Condition `
    ([Regex]::IsMatch(
        $pagedStateCacheText,
        '(?s)func\s+collect_stream\s*\(.*?' +
        'if\s+entry_count\s*==\s*0\s*:.*?' +
        'return\s+stream.*?' +
        'buffer_get_data\s*\(\s*' +
        'state\.descriptors\["sort_keys"\]\.rid'
    )) `
    "A zero-entry diagnostic stream must return before Godot interprets a zero-sized buffer read as a full-buffer readback."
Assert-Condition `
    ([Regex]::IsMatch(
        $pagedRendererText,
        '(?s)func\s+_scatter_sort_and_render\s*\(.*?' +
        'state\.pipelines\["radix_upsweep"\].*?' +
        'state\.descriptors\["grid_dimensions"\]\.rid,\s*0.*?' +
        'state\.pipelines\["boundaries"\].*?' +
        'state\.descriptors\["grid_dimensions"\]\.rid,\s*3\s*\*\s*4'
    )) `
    "Paged radix and boundary work must consume the GPU-authored indirect dispatch commands."
Assert-Condition `
    (-not [Regex]::IsMatch(
        $pagedRendererText,
        '(?s)func\s+_scatter_sort_and_render\s*\(.*?' +
        'grid_dimensions.*?buffer_update'
    )) `
    "The production paged frame path must not read back a pair count and write indirect dispatch dimensions from the CPU."
Assert-Condition `
    ([Regex]::IsMatch(
        $pagedPrefixBlockSumsText,
        '(?s)binding\s*=\s*3.*?IndirectDispatchBuffer.*?' +
        'indirect_dispatch\[0\].*?' +
        'indirect_dispatch\[3\]'
    )) `
    "The paged prefix finalizer must write both sort and boundary dispatch commands on the GPU."
Assert-Condition `
    ([Regex]::IsMatch(
        $pagedRenderShaderText,
        '(?s)TelemetryBuffer.*?' +
        'telemetry\.flags.*?return'
    )) `
    "The paged render shader must preserve the previous complete target when GPU admission rejects a batch."

$renderBatchFunction = [Regex]::Match(
    $pagedRendererText,
    '(?s)func\s+_render_reference_batches\s*\(.*?(?=\r?\nfunc\s+)'
).Value
$candidateAdvanceFunction = [Regex]::Match(
    $pagedRendererText,
    '(?s)func\s+_advance_candidate_reference_batches\s*\(.*?(?=\r?\nfunc\s+)'
).Value
$candidateStartFunction = [Regex]::Match(
    $pagedRendererText,
    '(?s)func\s+_start_candidate_build\s*\(.*?(?=\r?\nfunc\s+)'
).Value
$immediateBatchFunction = [Regex]::Match(
    $pagedRendererText,
    '(?s)func\s+_render_reference_batches_immediate\s*\(.*?(?=\r?\nfunc\s+)'
).Value
Assert-Condition `
    (([Regex]::Matches(
        $renderBatchFunction,
        '&"collect_admission"'
    )).Count -eq 0) `
    "The production paged frame path must not perform a synchronous telemetry readback."
Assert-Condition `
    (
        ([Regex]::Matches(
            $candidateAdvanceFunction,
            '&"request_group_admission_readback"'
        )).Count -eq 1 -and
        ([Regex]::Matches(
            $immediateBatchFunction,
            '&"request_group_admission_readback"'
        )).Count -eq 1
    ) `
    "The mutually exclusive candidate and committed submission paths must each schedule exactly one bounded asynchronous admission readback."
Assert-Condition `
    ([Regex]::IsMatch(
        $candidateAdvanceFunction,
        '(?s)GROUP_PHASE_COUNT.*?GROUP_PHASE_FULL.*?' +
        '&"request_group_admission_readback"'
    ) -and [Regex]::IsMatch(
        $immediateBatchFunction,
        '(?s)GROUP_PHASE_COUNT.*?GROUP_PHASE_FULL.*?' +
        '&"request_group_admission_readback"'
    )) `
    "Both paged submission paths must finish the GPU count and full passes before scheduling group admission readback."
Assert-Condition `
    (
        ([Regex]::Matches(
            $candidateStartFunction,
            '&"begin_group_submission"'
        )).Count -eq 1 -and
        ([Regex]::Matches(
            $immediateBatchFunction,
            '&"begin_group_submission"'
        )).Count -eq 1
    ) `
    "Each paged submission path must allocate exactly one group serial before its matching readback."
Assert-Condition `
    ([Regex]::IsMatch(
        $pagedStateCacheText,
        '(?s)func\s+request_group_admission_readback\s*\(.*?' +
        'if\s+state\.group_readbacks\.has\(submission_serial\)\s*:.*?' +
        '"already_pending"\s*:\s*true'
    )) `
    "A duplicate group serial must reuse its existing bounded asynchronous readback."
Assert-Condition `
    ([Regex]::IsMatch(
        $pagedStateCacheText,
        '(?s)const\s+MAX_RENDER_TARGET_COUNT\s*:=\s*3.*?' +
        'func\s+_find_free_render_target\s*\(.*?' +
        'state\.visible_render_target_index.*?' +
        'state\.group_readbacks\.values\(\).*?' +
        'return\s+-1'
    )) `
    "Committed publication pipelining must be bounded to one visible plus at most two independently owned in-flight targets."
Assert-Condition `
    ([Regex]::IsMatch(
        $pagedStateCacheText,
        '(?s)render_target_count\s*<\s*MAX_RENDER_TARGET_COUNT.*?' +
        'layout_bytes.*?accounted_overhead_bytes.*?' +
        'render_target_bytes.*?' +
        '_configured_sort_workspace_bytes_per_view.*?' +
        'render_target_count\s*\+=\s*1'
    )) `
    "Every additional publication target must be admitted from real post-layout per-view budget headroom."
Assert-Condition `
    (-not [Regex]::IsMatch(
        $pagedRendererText,
        '\bbuffer_get_data\s*\('
    )) `
    "The production paged renderer must not issue a synchronous RenderingDevice readback."
Assert-Condition `
    ([Regex]::IsMatch(
        $pagedStateCacheText,
        '(?s)buffer_get_data_async\s*\(.*?' +
        'Capacity\.GROUP_TELEMETRY_OFFSET_BYTES.*?' +
        'Capacity\.GROUP_TELEMETRY_BYTES'
    )) `
    "Paged group admission must read back only the explicit bounded group telemetry range asynchronously."
Assert-Condition `
    ([Regex]::IsMatch(
        $pagedGroupCompleteText,
        '(?s)group_submission_serial.*?group_view_generation.*?' +
        'group_expected_batches.*?reject_and_disable_indirect\s*\('
    )) `
    "The group completion shader must fail closed on stale or incomplete submission identity."
Assert-Condition `
    ([Regex]::IsMatch(
        $pagedGroupCompleteText,
        '(?s)reject_and_disable_indirect\s*\(\).*?' +
        'indirect_dispatch\[index\]\s*=\s*0u'
    )) `
    "Rejected paged groups must disable downstream indirect sort and boundary dispatches."
Assert-Condition `
    ([Regex]::IsMatch(
        $pagedStateCacheText,
        '(?s)var\s+adopt_test_override\s*:=\s*\(' +
        '.*?_streaming_profile\.is_empty\(\)' +
        '.*?test_hooks_enabled' +
        '.*?configured_profile_identity.*?\.is_empty\(\)' +
        '.*?device_identity.*?NATIVE_DEVICE_IDENTITY' +
        '.*?phase.*?==\s*"running"' +
        '.*?\)'
    )) `
    "An unprofiled native runtime may be adopted only behind the complete test-hook, empty-profile, exact-device and running-phase guard."
Assert-Condition `
    ([Regex]::IsMatch(
        $pagedStateCacheText,
        '(?s)"status"\s*:\s*"ADOPTED_TEST_OVERRIDE"' +
        '.*?if\s+adopt_test_override' +
        '.*?else\s*\(' +
        '.*?_native_runtime\.call\s*\('
    )) `
    "Production and explicitly profiled caches must configure the native runtime instead of adopting test overrides."

$testHookHeaderPattern = (
    '(?s)#ifdef\s+GDSPATIAL_GAUSSIAN_TEST_HOOKS' +
    '.*configure_overlap_limit_for_test' +
    '.*configure_completion_delay_for_test' +
    '.*pump_completion_delay_for_test' +
    '.*configure_completion_callback_drop_for_test' +
    '.*configure_upload_failure_for_test' +
    '.*#endif'
)
Assert-Condition `
    ([Regex]::IsMatch($nativeRuntimeHeaderText, $testHookHeaderPattern)) `
    "Gaussian completion-delay, callback-drop and upload-failure test methods must remain compile-time guarded."

$testHookBindingPattern = (
    '(?s)#ifdef\s+GDSPATIAL_GAUSSIAN_TEST_HOOKS' +
    '.*configure_overlap_limit_for_test' +
    '.*configure_completion_delay_for_test' +
    '.*pump_completion_delay_for_test' +
    '.*configure_completion_callback_drop_for_test' +
    '.*configure_upload_failure_for_test' +
    '.*#endif'
)
Assert-Condition `
    ([Regex]::IsMatch($nativeRuntimeText, $testHookBindingPattern)) `
    "Gaussian completion-delay, callback-drop and upload-failure ClassDB methods must remain compile-time guarded."

Assert-Condition `
    (([Regex]::Matches(
        $nativeCMakeText,
        'GDSPATIAL_GAUSSIAN_TEST_HOOKS=1'
    )).Count -eq 2) `
    "Gaussian test-hook compilation must have the guarded runtime/ClassDB and feature definition sites."

$testHookCMakePattern = (
    '(?s)if\(\s*' +
    'GDSPATIAL_BUILD_SKELETON_TESTS\s+' +
    'AND\s+GDSPATIAL_HAS_GAUSSIAN\s+' +
    'AND\s+NOT\s+GDSPATIAL_CONTRACT_ONLY\s*' +
    '\).*?' +
    'gdspatial_gaussian_gdscript_bridge.*?' +
    'gdspatial_extension_bootstrap.*?' +
    'GDSPATIAL_GAUSSIAN_TEST_HOOKS=1.*?' +
    'gdspatial_gaussian_feature.*?' +
    'GDSPATIAL_GAUSSIAN_TEST_HOOKS=1.*?' +
    'endif\(\)'
)
Assert-Condition `
    ([Regex]::IsMatch($nativeCMakeText, $testHookCMakePattern)) `
    "Gaussian test hooks must be test-only and applied to runtime, ClassDB registration and converter targets."

Write-Host "[gdspatial-gaussian-bridge] PASS ($checks checks; addons/gdgs remains authoritative)"
exit 0
