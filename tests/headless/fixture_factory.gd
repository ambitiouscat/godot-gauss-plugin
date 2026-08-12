extends RefCounted

const VALID_POSITIONS := [
	Vector3(-2.0, -1.0, -3.0),
	Vector3(0.0, 2.0, 1.0),
	Vector3(2.0, -1.0, 2.0)
]
const CANCELLATION_POINT_COUNT := 65536

static func generate_all(root_path: String) -> Dictionary:
	var absolute_root := ProjectSettings.globalize_path(root_path) if root_path.begins_with("res://") or root_path.begins_with("user://") else root_path
	var mkdir_error := DirAccess.make_dir_recursive_absolute(absolute_root)
	if mkdir_error != OK:
		return _error(mkdir_error, "Unable to create generated fixture directory: %s" % absolute_root)

	var fixtures := {}
	var valid_path := absolute_root.path_join("valid_standard_3.ply")
	var error := _write_valid_standard(valid_path)
	if error != OK:
		return _error(error, "Unable to write valid standard PLY fixture")
	fixtures["valid_standard_3"] = _describe(valid_path, 3, AABB(Vector3(-2.0, -1.0, -3.0), Vector3(4.0, 3.0, 5.0)))

	var missing_property_path := absolute_root.path_join("malformed_missing_opacity.ply")
	error = _write_missing_opacity(missing_property_path)
	if error != OK:
		return _error(error, "Unable to write missing-property fixture")
	fixtures["malformed_missing_opacity"] = _describe(missing_property_path, 1, AABB())

	var truncated_path := absolute_root.path_join("malformed_truncated.ply")
	error = _write_truncated(truncated_path)
	if error != OK:
		return _error(error, "Unable to write truncated fixture")
	fixtures["malformed_truncated"] = _describe(truncated_path, 2, AABB())

	var cancellation_path := absolute_root.path_join("cancellation_65536.ply")
	error = _write_cancellation(cancellation_path)
	if error != OK:
		return _error(error, "Unable to write cancellation fixture")
	fixtures["cancellation_65536"] = _describe(
		cancellation_path,
		CANCELLATION_POINT_COUNT,
		AABB(Vector3(-127.5, -127.5, 0.0), Vector3(255.0, 255.0, 0.0))
	)

	var compressed_path := absolute_root.path_join("valid_compressed_3.compressed.ply")
	error = _write_valid_compressed_ply(compressed_path)
	if error != OK:
		return _error(error, "Unable to write compressed PLY fixture")
	fixtures["valid_compressed_3"] = _describe(compressed_path, 3, AABB(Vector3(-2.0, -1.0, -3.0), Vector3(4.0, 3.0, 5.0)))

	var splat_path := absolute_root.path_join("valid_legacy_3.splat")
	error = _write_valid_splat(splat_path)
	if error != OK:
		return _error(error, "Unable to write SPLAT fixture")
	fixtures["valid_legacy_3"] = _describe(splat_path, 3, AABB(Vector3(-2.0, -1.0, -3.0), Vector3(4.0, 3.0, 5.0)))

	var sog_path := absolute_root.path_join("valid_bundled_v2_3.sog")
	error = _write_valid_sog(sog_path)
	if error != OK:
		return _error(error, "Unable to write bundled SOG fixture")
	fixtures["valid_bundled_v2_3"] = _describe(sog_path, 3, AABB(Vector3(-1.0, 0.0, 0.0), Vector3(2.0, 0.0, 0.0)))

	var non_finite_path := absolute_root.path_join("malformed_non_finite.ply")
	error = _write_non_finite(non_finite_path)
	if error != OK:
		return _error(error, "Unable to write non-finite PLY fixture")
	fixtures["malformed_non_finite"] = _describe(non_finite_path, 1, AABB())

	var oversized_declared_path := absolute_root.path_join("malformed_declared_oversized.ply")
	error = _write_declared_oversized(oversized_declared_path)
	if error != OK:
		return _error(error, "Unable to write oversized-declaration PLY fixture")
	fixtures["malformed_declared_oversized"] = _describe(oversized_declared_path, 2_000_000_000, AABB())

	return {
		"ok": true,
		"root": absolute_root,
		"fixtures": fixtures
	}

static func _write_valid_standard(path: String) -> Error:
	var file := FileAccess.open(path, FileAccess.WRITE)
	if file == null:
		return FileAccess.get_open_error()
	file.big_endian = false
	file.store_string(_standard_header(VALID_POSITIONS.size(), true))
	for position in VALID_POSITIONS:
		_write_standard_record(file, position, true)
	return OK

static func _write_missing_opacity(path: String) -> Error:
	var file := FileAccess.open(path, FileAccess.WRITE)
	if file == null:
		return FileAccess.get_open_error()
	file.big_endian = false
	file.store_string(_standard_header(1, false))
	_write_standard_record(file, Vector3.ZERO, false)
	return OK

static func _write_truncated(path: String) -> Error:
	var file := FileAccess.open(path, FileAccess.WRITE)
	if file == null:
		return FileAccess.get_open_error()
	file.big_endian = false
	file.store_string(_standard_header(2, true))
	_write_standard_record(file, Vector3.ZERO, true)
	return OK

static func _write_cancellation(path: String) -> Error:
	var file := FileAccess.open(path, FileAccess.WRITE)
	if file == null:
		return FileAccess.get_open_error()
	file.big_endian = false
	file.store_string(_standard_header(CANCELLATION_POINT_COUNT, true))
	for i in CANCELLATION_POINT_COUNT:
		var x := float(i % 256) - 128.0
		var y := float(int(i / 256) % 256) - 128.0
		_write_standard_record(file, Vector3(x, y, 0.0), true)
	return OK

static func _write_valid_compressed_ply(path: String) -> Error:
	var file := FileAccess.open(path, FileAccess.WRITE)
	if file == null:
		return FileAccess.get_open_error()
	file.big_endian = false
	var chunk_properties := PackedStringArray([
		"min_x", "min_y", "min_z", "max_x", "max_y", "max_z",
		"min_scale_x", "min_scale_y", "min_scale_z",
		"max_scale_x", "max_scale_y", "max_scale_z",
		"min_r", "min_g", "min_b", "max_r", "max_g", "max_b"
	])
	var lines := PackedStringArray([
		"ply",
		"format binary_little_endian 1.0",
		"comment generated compressed PLY fixture",
		"element chunk 1"
	])
	for property_name in chunk_properties:
		lines.push_back("property float %s" % property_name)
	lines.append_array(PackedStringArray([
		"element vertex 3",
		"property uint packed_position",
		"property uint packed_rotation",
		"property uint packed_scale",
		"property uint packed_color",
		"end_header"
	]))
	file.store_string("\n".join(lines) + "\n")

	var log_scale := log(0.1)
	for value in [-2.0, -1.0, -3.0, 2.0, 2.0, 2.0]:
		file.store_float(value)
	for _index in 6:
		file.store_float(log_scale)
	for value in [0.25, 0.5, 0.75, 0.25, 0.5, 0.75]:
		file.store_float(value)

	var packed_rotation := (512 << 20) | (512 << 10) | 512
	var packed_scale := _pack_111011(Vector3.ZERO)
	var packed_color := _pack_8888(Vector4(0.0, 0.0, 0.0, 1.0))
	for position in VALID_POSITIONS:
		var normalized := Vector3(
			(position.x + 2.0) / 4.0,
			(position.y + 1.0) / 3.0,
			(position.z + 3.0) / 5.0
		)
		file.store_32(_pack_111011(normalized))
		file.store_32(packed_rotation)
		file.store_32(packed_scale)
		file.store_32(packed_color)
	return OK

static func _write_valid_splat(path: String) -> Error:
	var file := FileAccess.open(path, FileAccess.WRITE)
	if file == null:
		return FileAccess.get_open_error()
	file.big_endian = false
	for position in VALID_POSITIONS:
		file.store_float(position.x)
		file.store_float(position.y)
		file.store_float(position.z)
		file.store_float(0.1)
		file.store_float(0.1)
		file.store_float(0.1)
		file.store_8(128)
		file.store_8(128)
		file.store_8(128)
		file.store_8(255)
		file.store_8(255)
		file.store_8(128)
		file.store_8(128)
		file.store_8(128)
	return OK

static func _write_valid_sog(path: String) -> Error:
	var scale_codebook: Array[float] = []
	var sh0_codebook: Array[float] = []
	for _index in 256:
		scale_codebook.push_back(log(0.1))
		sh0_codebook.push_back(0.0)
	var meta := {
		"version": 2,
		"count": 3,
		"means": {
			"files": ["means_l.webp", "means_u.webp"],
			"mins": [-log(2.0), 0.0, 0.0],
			"maxs": [log(2.0), 0.0, 0.0]
		},
		"scales": {"files": ["scales.webp"], "codebook": scale_codebook},
		"quats": {"files": ["quats.webp"]},
		"sh0": {"files": ["sh0.webp"], "codebook": sh0_codebook}
	}
	var entries := {
		"meta.json": JSON.stringify(meta).to_utf8_buffer(),
		"means_l.webp": _webp_bytes(3, 1, Image.FORMAT_RGB8, PackedByteArray([0, 0, 0, 0, 0, 0, 255, 0, 0])),
		"means_u.webp": _webp_bytes(3, 1, Image.FORMAT_RGB8, PackedByteArray([0, 0, 0, 128, 0, 0, 255, 0, 0])),
		"scales.webp": _webp_bytes(3, 1, Image.FORMAT_RGB8, PackedByteArray([0, 0, 0, 0, 0, 0, 0, 0, 0])),
		"quats.webp": _webp_bytes(3, 1, Image.FORMAT_RGBA8, PackedByteArray([128, 128, 128, 252, 128, 128, 128, 252, 128, 128, 128, 252])),
		"sh0.webp": _webp_bytes(3, 1, Image.FORMAT_RGBA8, PackedByteArray([0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255]))
	}
	for bytes in entries.values():
		if bytes.is_empty():
			return ERR_CANT_CREATE

	var packer := ZIPPacker.new()
	var open_error := packer.open(path)
	if open_error != OK:
		return open_error
	for filename in entries:
		var start_error := packer.start_file(filename)
		if start_error != OK:
			packer.close()
			return start_error
		var write_error := packer.write_file(entries[filename])
		if write_error != OK:
			packer.close_file()
			packer.close()
			return write_error
		packer.close_file()
	var close_error := packer.close()
	if close_error != OK:
		return close_error
	return _normalize_zip_timestamps(path)

static func _write_non_finite(path: String) -> Error:
	var file := FileAccess.open(path, FileAccess.WRITE)
	if file == null:
		return FileAccess.get_open_error()
	file.big_endian = false
	file.store_string(_standard_header(1, true))
	_write_standard_record(file, Vector3(NAN, 0.0, 0.0), true)
	return OK

static func _write_declared_oversized(path: String) -> Error:
	var file := FileAccess.open(path, FileAccess.WRITE)
	if file == null:
		return FileAccess.get_open_error()
	file.store_string(_standard_header(2_000_000_000, true))
	return OK

static func _pack_111011(value: Vector3) -> int:
	var x := clampi(int(round(value.x * 2047.0)), 0, 2047)
	var y := clampi(int(round(value.y * 1023.0)), 0, 1023)
	var z := clampi(int(round(value.z * 2047.0)), 0, 2047)
	return (x << 21) | (y << 11) | z

static func _pack_8888(value: Vector4) -> int:
	var r := clampi(int(round(value.x * 255.0)), 0, 255)
	var g := clampi(int(round(value.y * 255.0)), 0, 255)
	var b := clampi(int(round(value.z * 255.0)), 0, 255)
	var a := clampi(int(round(value.w * 255.0)), 0, 255)
	return (r << 24) | (g << 16) | (b << 8) | a

static func _webp_bytes(width: int, height: int, format: Image.Format, data: PackedByteArray) -> PackedByteArray:
	var image := Image.create_from_data(width, height, false, format, data)
	if image == null or image.is_empty():
		return PackedByteArray()
	return image.save_webp_to_buffer(false, 1.0)

static func _normalize_zip_timestamps(path: String) -> Error:
	var bytes := FileAccess.get_file_as_bytes(path)
	for offset in range(maxi(bytes.size() - 16, 0)):
		var signature := bytes.decode_u32(offset)
		if signature == 0x04034b50:
			bytes.encode_u16(offset + 10, 0)
			bytes.encode_u16(offset + 12, 0x0021)
		elif signature == 0x02014b50:
			bytes.encode_u16(offset + 12, 0)
			bytes.encode_u16(offset + 14, 0x0021)
	var file := FileAccess.open(path, FileAccess.WRITE)
	if file == null:
		return FileAccess.get_open_error()
	file.store_buffer(bytes)
	return OK

static func _standard_header(point_count: int, include_opacity: bool) -> String:
	var lines := PackedStringArray([
		"ply",
		"format binary_little_endian 1.0",
		"comment generated by gdgs headless tests",
		"element vertex %d" % point_count,
		"property float x",
		"property float y",
		"property float z",
		"property float f_dc_0",
		"property float f_dc_1",
		"property float f_dc_2"
	])
	if include_opacity:
		lines.push_back("property float opacity")
	lines.append_array(PackedStringArray([
		"property float scale_0",
		"property float scale_1",
		"property float scale_2",
		"property float rot_0",
		"property float rot_1",
		"property float rot_2",
		"property float rot_3",
		"end_header"
	]))
	return "\n".join(lines) + "\n"

static func _write_standard_record(file: FileAccess, position: Vector3, include_opacity: bool) -> void:
	file.store_float(position.x)
	file.store_float(position.y)
	file.store_float(position.z)
	file.store_float(0.1)
	file.store_float(0.2)
	file.store_float(0.3)
	if include_opacity:
		file.store_float(0.0)
	file.store_float(-2.0)
	file.store_float(-2.0)
	file.store_float(-2.0)
	file.store_float(1.0)
	file.store_float(0.0)
	file.store_float(0.0)
	file.store_float(0.0)

static func _describe(path: String, point_count: int, expected_aabb: AABB) -> Dictionary:
	var file := FileAccess.open(path, FileAccess.READ)
	var byte_count := file.get_length() if file != null else 0
	return {
		"path": path,
		"point_count": point_count,
		"expected_aabb_position": [expected_aabb.position.x, expected_aabb.position.y, expected_aabb.position.z],
		"expected_aabb_size": [expected_aabb.size.x, expected_aabb.size.y, expected_aabb.size.z],
		"bytes": byte_count,
		"sha256": FileAccess.get_sha256(path)
	}

static func _error(code: Error, message: String) -> Dictionary:
	return {
		"ok": false,
		"error": code,
		"message": message
	}
