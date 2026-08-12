[CmdletBinding()]
param()

$ErrorActionPreference = "Stop"

$repositoryRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..\..")).Path
$policyPath = Join-Path $repositoryRoot "native\contracts\spatial-public-classdb-api-policy-v1.json"
$capabilityPath = Join-Path $repositoryRoot "native\contracts\spatial-streaming-core-capability.json"
$bootstrapPath = Join-Path $repositoryRoot "native\src\bootstrap\extension_bootstrap.cpp"
$cmakePath = Join-Path $repositoryRoot "native\CMakeLists.txt"
$checks = 0

function Assert-Condition {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) {
        throw $Message
    }
    $script:checks++
}

$policy = Get-Content -LiteralPath $policyPath -Raw -Encoding UTF8 | ConvertFrom-Json
$capability = Get-Content -LiteralPath $capabilityPath -Raw -Encoding UTF8 | ConvertFrom-Json
$bootstrap = Get-Content -LiteralPath $bootstrapPath -Raw -Encoding UTF8
$cmake = Get-Content -LiteralPath $cmakePath -Raw -Encoding UTF8
Assert-Condition ($policy.schema_version -eq "gdspatial-public-classdb-api-policy-v1") "Unexpected public ABI policy schema."
Assert-Condition ($policy.policy_id -eq "gdspatial-public-classdb-api-v1") "Public ABI policy identity changed."
Assert-Condition ($policy.status -eq "public_frozen_technical_policy") "Public ABI policy is not frozen."
Assert-Condition ($capability.public_classdb_abi.id -eq $policy.policy_id) "Capability references another public ABI."
Assert-Condition ($capability.public_classdb_abi.public_classdb_api -eq $true) "Capability does not report the verified public API."
Assert-Condition ($capability.public_classdb_abi.production_gaussian_mesh_feature_binding -eq $false) "Capability overclaims production feature binding."

$expected = @(
    [ordered]@{
        class_name = "GDSpatialGeoreference3D"
        stem = "gdspatial_georeference_3d"
        base = "godot::Node3D"
    },
    [ordered]@{
        class_name = "GDSpatialAnchor3D"
        stem = "gdspatial_anchor_3d"
        base = "godot::Node3D"
    },
    [ordered]@{
        class_name = "GDSpatialView3D"
        stem = "gdspatial_view_3d"
        base = "godot::Node"
    },
    [ordered]@{
        class_name = "GDSpatialTileset3D"
        stem = "gdspatial_tileset_3d"
        base = "godot::Node3D"
    }
)

foreach ($entry in $expected) {
    $headerRelative = "native/include/gdspatial/core/$($entry.stem).h"
    $sourceRelative = "native/src/core/$($entry.stem).cpp"
    $headerPath = Join-Path $repositoryRoot ($headerRelative -replace "/", "\")
    $sourcePath = Join-Path $repositoryRoot ($sourceRelative -replace "/", "\")
    Assert-Condition (Test-Path -LiteralPath $headerPath -PathType Leaf) "Missing public header: $headerRelative"
    Assert-Condition (Test-Path -LiteralPath $sourcePath -PathType Leaf) "Missing public source: $sourceRelative"
    $header = Get-Content -LiteralPath $headerPath -Raw -Encoding UTF8
    Assert-Condition ($header.Contains("class $($entry.class_name) final : public $($entry.base)")) "Wrong public base or class name: $($entry.class_name)"
    Assert-Condition ($header.Contains("GDCLASS($($entry.class_name), $($entry.base))")) "Missing GDCLASS declaration: $($entry.class_name)"
    Assert-Condition ($cmake.Contains("include/gdspatial/core/$($entry.stem).h")) "CMake omitted public header: $($entry.class_name)"
    Assert-Condition ($cmake.Contains("src/core/$($entry.stem).cpp")) "CMake omitted public source: $($entry.class_name)"
    Assert-Condition ([Regex]::Matches($bootstrap, "register_class<api::$($entry.class_name)>").Count -eq 1) "Bootstrap registration cardinality changed: $($entry.class_name)"
}

Assert-Condition ($cmake.Contains("if(NOT GDSPATIAL_CONTRACT_ONLY)") -and $cmake.Contains("src/core/gdspatial_public_api.cpp")) "Public runtime sources are not excluded from contract-only builds."
Assert-Condition (-not [Regex]::IsMatch($cmake, 'src/core/spatial_(georeference|tileset|process_services|world_runtime|view_context)_3d\.cpp')) "Quarantined generic drafts entered the product target."
Assert-Condition (-not $bootstrap.Contains("register_class<core::Spatial")) "Quarantined generic drafts entered ClassDB."
Assert-Condition (-not $bootstrap.Contains("register_class<api::GDSpatialProcess")) "Process services became public."
Assert-Condition (-not $bootstrap.Contains("register_class<api::GDSpatialWorld")) "World runtime became public."

$publicApiPath = Join-Path $repositoryRoot "native\src\core\gdspatial_public_api.cpp"
$viewPath = Join-Path $repositoryRoot "native\src\core\gdspatial_view_3d.cpp"
$tilesetPath = Join-Path $repositoryRoot "native\src\core\gdspatial_tileset_3d.cpp"
$georeferencePath = Join-Path $repositoryRoot "native\src\core\gdspatial_georeference_3d.cpp"
$anchorPath = Join-Path $repositoryRoot "native\src\core\gdspatial_anchor_3d.cpp"
$publicApi = Get-Content -LiteralPath $publicApiPath -Raw -Encoding UTF8
$view = Get-Content -LiteralPath $viewPath -Raw -Encoding UTF8
$tileset = Get-Content -LiteralPath $tilesetPath -Raw -Encoding UTF8
$georeference = Get-Content -LiteralPath $georeferencePath -Raw -Encoding UTF8
$anchor = Get-Content -LiteralPath $anchorPath -Raw -Encoding UTF8

Assert-Condition ([Regex]::IsMatch($tileset, 'GDSpatialTileset3D::GDSpatialTileset3D\(\)\s*\{\s*set_process\(false\);\s*last_error_\.clear\(0\);\s*\}')) "Tileset construction boundary changed."
Assert-Condition ($tileset.Contains('starts_with(source, "res://")') -and $tileset.Contains('starts_with(source, "https://")')) "Approved source schemes are missing."
Assert-Condition (-not $tileset.Contains('starts_with(source, "http://")')) "Unapproved HTTP source scheme entered the public node."
Assert-Condition ($tileset.Contains('"Only res and HTTPS source schemes are supported."')) "Public source rejection is not explicit."
Assert-Condition ([Regex]::Matches($tileset, [Regex]::Escape("tileset_->request_load(source)")).Count -eq 1) "Internal source-load entry cardinality changed."
Assert-Condition ($view.Contains("gdspatial_acquire_scene_lease") -and $view.Contains("make_view_context")) "Public view is not connected to real scene/view owners."
Assert-Condition ($tileset.Contains("gdspatial_acquire_scene_lease") -and $tileset.Contains("make_tileset_instance")) "Public tileset is not connected to real scene/tileset owners."
Assert-Condition ($publicApi.Contains("DeviceLeaseRecord") -and $publicApi.Contains("WorldLeaseRecord") -and $publicApi.Contains("leases")) "Shared device/world lease accounting is missing."
Assert-Condition ($publicApi.Contains("remove_world") -and $publicApi.Contains("remove_rendering_device")) "Reverse scene-owner release is missing."
Assert-Condition ($georeference.Contains("configure_wgs84_origin") -and $georeference.Contains("rebase_origin")) "Public georeference is not connected to the DG-3 owner."
Assert-Condition ($anchor.Contains("register_anchor_wgs84") -and $anchor.Contains("register_anchor_ecef") -and $anchor.Contains("remove_anchor")) "Public anchor is not connected to explicit WGS84/ECEF ownership."

$runnerPath = Join-Path $repositoryRoot ([string]$capability.public_classdb_abi.runtime_runner -replace "/", "\")
Assert-Condition (Test-Path -LiteralPath $runnerPath -PathType Leaf) "Public ClassDB runtime runner is missing."
$runner = Get-Content -LiteralPath $runnerPath -Raw -Encoding UTF8
Assert-Condition ($runner.Contains("ClassDB.class_get_property_list") -and $runner.Contains("ClassDB.class_get_method_argument_count") -and $runner.Contains("ClassDB.class_get_signal")) "Runtime runner omitted exact ClassDB introspection."
Assert-Condition ($runner.Contains("implicit_load_generation") -and $runner.Contains("tileset_request_load")) "Runtime runner omitted the no-implicit-load boundary."
Assert-Condition ($runner.Contains("process_shared_device_domain") -and $runner.Contains("process_shared_world_runtime") -and $runner.Contains("process_views_reconciled")) "Runtime runner omitted shared-owner reconciliation."
Assert-Condition ($runner.Contains("anchor_rebase_generation") -and $runner.Contains("anchor_unregister")) "Runtime runner omitted georeference/anchor evidence."

Write-Host "[gdspatial-public-classdb-implementation] PASS ($checks checks; frozen public surface and runtime evidence)"
