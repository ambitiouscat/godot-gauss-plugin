extends SceneTree


func _init() -> void:
	var output := OS.get_environment("GDSPATIAL_MESH_PCK_OUTPUT")
	var source_root := OS.get_environment("GDSPATIAL_MESH_PCK_SOURCE")
	if output.is_empty() or source_root.is_empty():
		push_error("[gdspatial-mesh-pck-builder] missing environment")
		quit(1)
		return
	var packer := PCKPacker.new()
	if packer.pck_start(output) != OK:
		push_error("[gdspatial-mesh-pck-builder] pck_start failed")
		quit(1)
		return
	var files: Array[String] = []
	_collect_files(source_root, "", files)
	files.sort()
	for relative in files:
		var source := source_root.path_join(relative)
		var destination := "res://mounted-mesh/".path_join(relative)
		if packer.add_file(destination, source) != OK:
			push_error(
				"[gdspatial-mesh-pck-builder] add_file failed: " + relative
			)
			quit(1)
			return
	if packer.flush() != OK:
		push_error("[gdspatial-mesh-pck-builder] flush failed")
		quit(1)
		return
	print(
		"[gdspatial-mesh-pck-builder] PASS files=%d output=%s"
		% [files.size(), output]
	)
	quit(0)


func _collect_files(
	root: String,
	relative: String,
	files: Array[String]
) -> void:
	var current := root if relative.is_empty() else root.path_join(relative)
	var directory := DirAccess.open(current)
	if directory == null:
		return
	directory.list_dir_begin()
	var entry := directory.get_next()
	while not entry.is_empty():
		if entry != "." and entry != "..":
			var child := entry if relative.is_empty() else relative.path_join(entry)
			if directory.current_is_dir():
				_collect_files(root, child, files)
			else:
				files.append(child)
		entry = directory.get_next()
	directory.list_dir_end()
