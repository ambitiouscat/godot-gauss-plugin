extends Node

# DG-5B matrix entry point.
#
# The Required matrix has editor, template_debug and template_release rows per
# platform family. The template binaries are built with
# `disable_path_overrides=yes`, so they refuse `--path` and can only run an
# exported product. Launching probes by scene path therefore works for the
# editor rows only.
#
# Rather than let the editor rows take one code path and the template rows
# another - which would make their evidence incomparable - every row runs this
# dispatcher as the project's main scene and selects its probe with
# `--probe=<name>`. All six rows then execute identically.

const DEFAULT_PROBE := "paged_stress_probe"

func _ready() -> void:
	var probe := DEFAULT_PROBE
	for argument: String in OS.get_cmdline_user_args():
		if argument.begins_with("--probe="):
			probe = argument.substr("--probe=".length())
	var path := "res://%s.tscn" % probe
	if not ResourceLoader.exists(path):
		push_error(
			"[gdspatial-gaussian-matrix] FAIL missing_probe %s" % path
		)
		get_tree().quit(1)
		return
	var scene: PackedScene = load(path)
	if scene == null:
		push_error(
			"[gdspatial-gaussian-matrix] FAIL probe_load_failed %s" % path
		)
		get_tree().quit(1)
		return
	var instance := scene.instantiate()
	if instance == null:
		push_error(
			"[gdspatial-gaussian-matrix] FAIL probe_instantiate_failed %s"
				% path
		)
		get_tree().quit(1)
		return
	print("[gdspatial-gaussian-matrix] dispatching ", probe)
	add_child(instance)
