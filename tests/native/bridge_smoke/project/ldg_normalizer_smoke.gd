extends Node

const RESULT_PATH := "res://ldg-normalizer-result.json"
const PLACEMENT_PATH := "res://ldg-placement.png"
const FIXTURE_PATH := "res://fixtures/ldg/legacy_ldg_minimal.json"
const UNSAFE_FIXTURE_PATH := "res://fixtures/ldg/legacy_ldg_unsafe_uri.json"
const EXPECTED_WGS84 := [116.18418608646236, 40.232498008481, 0.0]
const EXPECTED_GCJ02 := [116.19035331311177, 40.2337976447043, 0.0]
const EXPECTED_ECEF := [-2151607.3199450253, 4375691.70101426, 4097727.9383945013]
const EXPECTED_ENU_TO_ECEF := [
	-0.897380193257386, -0.44125818830854163, 0.0, 0.0,
	0.2850046072892233, -0.5796096171015752, 0.7634298039684336, 0.0,
	-0.3368696521998561, 0.6850867850236413, 0.6458908068804812, 0.0,
	-2151607.3199450253, 4375691.70101426, 4097727.9383945013, 1.0,
]


func _ready() -> void:
	call_deferred("_run_smoke")


func _record(condition: bool, code: String, failures: Array[String]) -> void:
	if not condition:
		failures.push_back(code)


func _near_array(actual, expected: Array, tolerance: float) -> bool:
	if actual.size() != expected.size():
		return false
	for index in actual.size():
		if absf(float(actual[index]) - float(expected[index])) > tolerance:
			return false
	return true


func _transform_point(matrix, point: Array) -> Array:
	var result: Array = []
	for row in 3:
		result.push_back(
			float(matrix[row]) * float(point[0])
			+ float(matrix[4 + row]) * float(point[1])
			+ float(matrix[8 + row]) * float(point[2])
			+ float(matrix[12 + row])
		)
	return result


func _unique_string_count(values: Array) -> int:
	var unique := {}
	for value in values:
		unique[String(value)] = true
	return unique.size()


func _read_text(path: String) -> String:
	var file := FileAccess.open(path, FileAccess.READ)
	if file == null:
		return ""
	var text := file.get_as_text()
	file.close()
	return text


func _find_local_tileset_path() -> String:
	for argument in OS.get_cmdline_user_args():
		if argument.begins_with("--gdgs-local-tileset="):
			return argument.trim_prefix("--gdgs-local-tileset=")
	return ""


func _capture_visible_placement(target_values: Array, camera_values: Array) -> Dictionary:
	var target := Vector3(float(target_values[0]), float(target_values[1]), float(target_values[2]))
	var camera_position := Vector3(float(camera_values[0]), float(camera_values[1]), float(camera_values[2]))

	var environment := Environment.new()
	environment.background_mode = Environment.BG_COLOR
	environment.background_color = Color(0.01, 0.02, 0.04, 1.0)
	var world_environment := WorldEnvironment.new()
	world_environment.environment = environment
	add_child(world_environment)

	var marker := MeshInstance3D.new()
	var sphere := SphereMesh.new()
	sphere.radius = 120.0
	sphere.height = 240.0
	var material := StandardMaterial3D.new()
	material.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	material.albedo_color = Color(0.2, 0.85, 0.35, 1.0)
	sphere.material = material
	marker.mesh = sphere
	marker.position = target
	add_child(marker)

	var camera := Camera3D.new()
	camera.position = camera_position
	camera.near = 0.1
	camera.far = 5000.0
	camera.current = true
	add_child(camera)
	camera.look_at(target, Vector3.UP)

	for frame in 4:
		await get_tree().process_frame
	var image := get_viewport().get_texture().get_image()
	var center_pixel := Color(0.0, 0.0, 0.0, 0.0)
	if not image.is_empty():
		center_pixel = image.get_pixel(int(image.get_width() / 2), int(image.get_height() / 2))
	var background := environment.background_color
	var contrast := absf(center_pixel.r - background.r) + absf(center_pixel.g - background.g) + absf(center_pixel.b - background.b)
	var save_error := image.save_png(PLACEMENT_PATH) if not image.is_empty() else ERR_UNAVAILABLE
	return {
		"ok": not image.is_empty() and save_error == OK and contrast > 0.25,
		"image_size": [image.get_width(), image.get_height()],
		"center_pixel": [center_pixel.r, center_pixel.g, center_pixel.b, center_pixel.a],
		"background": [background.r, background.g, background.b, background.a],
		"center_contrast": contrast,
		"png_path": PLACEMENT_PATH,
		"save_error": save_error,
	}


func _run_smoke() -> void:
	var failures: Array[String] = []
	var normalizer := LegacyLdgTilesetNormalizer.new()
	var fixture_text := _read_text(FIXTURE_PATH)
	var fixture_document: Dictionary = JSON.parse_string(fixture_text)
	var fixture_before := JSON.stringify(fixture_document)

	var strict: Dictionary = normalizer.normalize_document(fixture_document, "strict")
	var strict_errors: Array = strict.errors
	_record(not bool(strict.ok), "STRICT_ACCEPTED_LEGACY_DIALECT", failures)
	_record(strict_errors.has("GDGS_LDG_STRICT_MISSING_ASSET"), "STRICT_MISSING_ASSET_ERROR", failures)
	_record(strict_errors.has("GDGS_LDG_STRICT_MISSING_GEOMETRIC_ERROR"), "STRICT_MISSING_GEOMETRIC_ERROR", failures)
	_record(strict_errors.has("GDGS_LDG_STRICT_INVALID_REFINE_NONE"), "STRICT_REFINE_NONE_ERROR", failures)

	var compat: Dictionary = normalizer.normalize_document(fixture_document, "compat", "WGS84")
	_record(bool(compat.ok), "COMPAT_REJECTED_VALID_FIXTURE", failures)
	_record(JSON.stringify(fixture_document) == fixture_before, "COMPAT_MUTATED_INPUT", failures)
	if bool(compat.ok):
		var document: Dictionary = compat.document
		var root: Dictionary = document.root
		var stats: Dictionary = compat.stats
		var coordinate: Dictionary = compat.coordinate
		_record(document.asset.version == "1.1", "NORMALIZED_ASSET_VERSION", failures)
		_record(float(document.geometricError) == 128.0, "NORMALIZED_GEOMETRIC_ERROR", failures)
		_record(not root.has("content"), "ROOT_EMPTY_CONTENT_NOT_REMOVED", failures)
		_record(root.refine == "ADD", "ROOT_NONE_NOT_MAPPED", failures)
		_record(int(stats.node_count) == 3, "FIXTURE_NODE_COUNT", failures)
		_record(int(stats.uri_count) == 2, "FIXTURE_URI_COUNT", failures)
		_record(int(stats.replace_count) == 2, "FIXTURE_REPLACE_COUNT", failures)
		_record(_unique_string_count(stats.uris) == 2, "FIXTURE_URI_UNIQUENESS", failures)
		_record(_near_array(coordinate.wgs84_center, EXPECTED_WGS84, 1e-12), "WGS84_CENTER", failures)
		_record(_near_array(coordinate.ecef_origin_m, EXPECTED_ECEF, 1e-6), "ECEF_ORIGIN", failures)
		_record(_near_array(coordinate.enu_to_ecef_column_major, EXPECTED_ENU_TO_ECEF, 1e-6), "ENU_TO_ECEF_MATRIX", failures)
		_record(coordinate.godot_axes == "X=east,Y=up,Z=-north", "GODOT_AXIS_MAPPING", failures)
		_record(coordinate.handedness == "right", "GODOT_HANDEDNESS", failures)
		_record(coordinate.units == "meters", "COORDINATE_UNITS", failures)
		_record(coordinate.matrix_order == "column-major", "MATRIX_ORDER", failures)
		_record(_near_array(_transform_point(coordinate.ecef_to_godot_local_column_major, coordinate.ecef_origin_m), [0.0, 0.0, 0.0], 1e-6), "LOCAL_ORIGIN", failures)
		_record(_near_array(_transform_point(coordinate.enu_to_godot_local_column_major, [10.0, 20.0, 30.0]), [10.0, 30.0, -20.0], 1e-12), "ENU_TO_GODOT_AXES", failures)
		var normalized_trace: Array = stats.normalized_refinement_trace
		_record(normalized_trace[0].refine == "ADD", "NORMALIZED_ROOT_REFINEMENT_TRACE", failures)
		var legacy_metadata: Dictionary = document.extras.gdgsLegacyLdg
		_record(_near_array(legacy_metadata.enuCenterForWGS84, EXPECTED_WGS84, 1e-12), "PRESERVED_WGS84_SOURCE_CENTER", failures)
		_record(_near_array(legacy_metadata.enuCenterForGCJ02, EXPECTED_GCJ02, 1e-12), "PRESERVED_GCJ02_SOURCE_CENTER", failures)
		var provenance_codes: Array = compat.provenance.map(func(entry): return entry.code)
		for expected_code in [
			"GDGS_LDG_ADD_ASSET",
			"GDGS_LDG_PROMOTE_GEOMETRIC_ERROR",
			"GDGS_LDG_REMOVE_EMPTY_CONTENT",
			"GDGS_LDG_MAP_CONTENTLESS_ROOT_NONE_TO_ADD",
			"GDGS_LDG_MOVE_PRIVATE_ROOT_METADATA",
			"GDGS_LDG_REPLACE_ROOT_TRANSFORM_WITH_ENU_TO_ECEF",
		]:
			_record(provenance_codes.has(expected_code), "MISSING_PROVENANCE_" + expected_code, failures)

	var no_provider: Dictionary = normalizer.normalize_document(fixture_document, "compat", "GCJ02")
	_record(not bool(no_provider.ok) and no_provider.errors.has("GDGS_LDG_GCJ02_PROVIDER_REQUIRED"), "GCJ02_WITHOUT_PROVIDER_ACCEPTED", failures)

	var raw_gcj_provider := {
		"approved": true,
		"id": "fixture-oracle",
		"version": "1",
		"gcj02_center": EXPECTED_GCJ02,
		"wgs84_center": EXPECTED_GCJ02,
		"tolerance_m": 0.5,
	}
	var raw_gcj: Dictionary = normalizer.normalize_document(fixture_document, "compat", "GCJ02", raw_gcj_provider)
	_record(not bool(raw_gcj.ok) and raw_gcj.errors.has("GDGS_LDG_GCJ02_PROVIDER_OUTPUT_OUT_OF_TOLERANCE"), "RAW_GCJ02_USED_AS_WGS84", failures)
	var unapproved_provider := raw_gcj_provider.duplicate(true)
	unapproved_provider.id = "caller-asserted-provider"
	var unapproved: Dictionary = normalizer.normalize_document(fixture_document, "compat", "GCJ02", unapproved_provider)
	_record(not bool(unapproved.ok) and unapproved.errors.has("GDGS_LDG_GCJ02_PROVIDER_NOT_APPROVED"), "UNLISTED_GCJ02_PROVIDER_ACCEPTED", failures)

	var approved_provider := raw_gcj_provider.duplicate(true)
	approved_provider.wgs84_center = EXPECTED_WGS84
	var converted: Dictionary = normalizer.normalize_document(fixture_document, "compat", "GCJ02", approved_provider)
	_record(bool(converted.ok), "APPROVED_GCJ02_PROVIDER_REJECTED", failures)
	if bool(converted.ok):
		_record(converted.coordinate.provider_id == "fixture-oracle", "GCJ02_PROVIDER_ID", failures)
		_record(converted.coordinate.provider_version == "1", "GCJ02_PROVIDER_VERSION", failures)
		_record(_near_array(converted.coordinate.ecef_origin_m, EXPECTED_ECEF, 1e-6), "GCJ02_CONVERTED_ECEF", failures)

	var unsafe: Dictionary = normalizer.normalize_json(_read_text(UNSAFE_FIXTURE_PATH), "compat")
	_record(not bool(unsafe.ok) and unsafe.errors.has("GDGS_LDG_UNSAFE_CONTENT_URI"), "UNSAFE_URI_ACCEPTED", failures)

	var oversized_json := '{"padding":"' + "x".repeat(1024 * 1024) + '"}'
	var oversized: Dictionary = normalizer.normalize_json(oversized_json, "compat")
	_record(not bool(oversized.ok) and oversized.errors.has("GDGS_LDG_LIMIT_JSON_BYTES"), "OVERSIZED_JSON_ACCEPTED", failures)

	var deep_document: Dictionary = fixture_document.duplicate(true)
	var cursor: Dictionary = deep_document.root
	cursor.children = []
	for depth in 66:
		var child := {
			"boundingVolume": {"sphere": [0.0, 0.0, 0.0, 1.0]},
			"geometricError": 0.0,
			"refine": "ADD",
			"children": [],
		}
		cursor.children = [child]
		cursor = child
	var deep: Dictionary = normalizer.normalize_document(deep_document, "compat")
	_record(not bool(deep.ok) and deep.errors.has("GDGS_LDG_LIMIT_DEPTH"), "OVER_DEPTH_TREE_ACCEPTED", failures)

	var long_uri_document: Dictionary = fixture_document.duplicate(true)
	long_uri_document.root.children[0].content.uri = "x".repeat(2049) + ".ply"
	var long_uri: Dictionary = normalizer.normalize_document(long_uri_document, "compat")
	_record(not bool(long_uri.ok) and long_uri.errors.has("GDGS_LDG_LIMIT_URI_BYTES"), "OVER_LENGTH_URI_ACCEPTED", failures)

	var non_finite_document: Dictionary = fixture_document.duplicate(true)
	non_finite_document.root.geometricError = INF
	var non_finite: Dictionary = normalizer.normalize_document(non_finite_document, "compat")
	_record(not bool(non_finite.ok) and non_finite.errors.has("GDGS_LDG_INVALID_NODE_GEOMETRIC_ERROR"), "NON_FINITE_NUMBER_ACCEPTED", failures)

	var root_none_with_content: Dictionary = fixture_document.duplicate(true)
	root_none_with_content.root.content.uri = "tiles/root.ply"
	var root_none: Dictionary = normalizer.normalize_document(root_none_with_content, "compat")
	_record(not bool(root_none.ok) and root_none.errors.has("GDGS_LDG_ROOT_NONE_WITH_CONTENT_UNSUPPORTED"), "CONTENTFUL_ROOT_NONE_ACCEPTED", failures)

	var descendant_none_document: Dictionary = fixture_document.duplicate(true)
	descendant_none_document.root.children[0].refine = "NONE"
	var descendant_none: Dictionary = normalizer.normalize_document(descendant_none_document, "compat")
	_record(not bool(descendant_none.ok) and descendant_none.errors.has("GDGS_LDG_NON_ROOT_REFINE_NONE"), "DESCENDANT_NONE_ACCEPTED", failures)

	var node_limit_document: Dictionary = fixture_document.duplicate(true)
	var many_children: Array = []
	for node_index in 4096:
		many_children.push_back({
			"boundingVolume": {"sphere": [float(node_index), 0.0, 0.0, 1.0]},
			"geometricError": 0.0,
			"refine": "ADD",
			"children": [],
		})
	node_limit_document.root.children = many_children
	var too_many_nodes: Dictionary = normalizer.normalize_document(node_limit_document, "compat")
	_record(not bool(too_many_nodes.ok) and too_many_nodes.errors.has("GDGS_LDG_LIMIT_NODES"), "OVER_NODE_LIMIT_TREE_ACCEPTED", failures)

	var local_path := _find_local_tileset_path()
	var local_result: Dictionary = {"tested": false}
	if not local_path.is_empty():
		var local_text := _read_text(local_path)
		var local_document: Dictionary = JSON.parse_string(local_text)
		var local_before := JSON.stringify(local_document)
		local_result = normalizer.normalize_document(local_document, "compat", "WGS84")
		local_result.tested = true
		_record(bool(local_result.ok), "LOCAL_TILESET_NORMALIZATION_FAILED", failures)
		_record(JSON.stringify(local_document) == local_before, "LOCAL_TILESET_MUTATED", failures)
		if bool(local_result.ok):
			_record(int(local_result.stats.node_count) == 40, "LOCAL_NODE_COUNT", failures)
			_record(int(local_result.stats.uri_count) == 39, "LOCAL_URI_COUNT", failures)
			_record(_unique_string_count(local_result.stats.uris) == 39, "LOCAL_URI_UNIQUENESS", failures)
			_record(int(local_result.stats.replace_count) == 39, "LOCAL_REPLACE_COUNT", failures)
			_record(_near_array(local_result.coordinate.wgs84_center, EXPECTED_WGS84, 1e-12), "LOCAL_WGS84_CENTER", failures)
			var local_legacy: Dictionary = local_result.document.extras.gdgsLegacyLdg
			_record(_near_array(local_legacy.enuCenterForGCJ02, EXPECTED_GCJ02, 1e-12), "LOCAL_GCJ02_CENTER", failures)
			var local_trace: Array = local_result.stats.normalized_refinement_trace
			_record(local_trace.size() == 40 and local_trace[0].refine == "ADD", "LOCAL_REFINEMENT_TRACE", failures)
			for trace_index in range(1, local_trace.size()):
				_record(local_trace[trace_index].refine == "REPLACE", "LOCAL_DESCENDANT_REFINEMENT_" + str(trace_index), failures)
	else:
		failures.push_back("LOCAL_TILESET_PATH_REQUIRED")

	var local_target := [-28.331809997558594, 84.7508316040039, 176.73915100097656]
	var local_camera := [-28.331809997558594, 884.7508316040039, 1776.7391510009766]
	var visible_placement: Dictionary = await _capture_visible_placement(local_target, local_camera)
	_record(bool(visible_placement.ok), "VISIBLE_PLACEMENT_CAPTURE", failures)

	var result := {
		"schema": "gdgs-dg3-legacy-ldg-normalizer-v1",
		"ok": failures.is_empty(),
		"failures": failures,
		"fixture": {
			"strict_errors": strict.errors,
			"compat_stats": compat.get("stats", {}),
			"provenance": compat.get("provenance", []),
			"coordinate": compat.get("coordinate", {}),
		},
		"gcj02": {
			"without_provider_errors": no_provider.errors,
			"unapproved_provider_errors": unapproved.errors,
			"raw_gcj_errors": raw_gcj.errors,
			"approved_provider": converted.get("coordinate", {}),
		},
		"local_dataset": {
			"path": local_path,
			"tested": local_result.get("tested", false),
			"errors": local_result.get("errors", []),
			"stats": local_result.get("stats", {}),
			"coordinate": local_result.get("coordinate", {}),
		},
		"camera_golden": {
			"local_target_m": local_target,
			"local_camera_m": local_camera,
			"axis_mapping": "ENU(east,north,up)->Godot(east,up,-north)",
			"status": "numeric placement and generated marker visibility validated; Gaussian draw remains deferred to content-render gate",
		},
		"visible_placement": visible_placement,
	}

	var output := FileAccess.open(RESULT_PATH, FileAccess.WRITE)
	if output == null:
		push_error("GDGS_LDG_RESULT_WRITE_FAILED")
		get_tree().quit(2)
		return
	output.store_string(JSON.stringify(result, "  "))
	output.close()
	print("GDGS_LDG_NORMALIZER_RESULT:", JSON.stringify(result))
	get_tree().quit(0 if bool(result.ok) else 1)
