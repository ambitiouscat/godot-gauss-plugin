extends Node

const GaussianAssetLoader = preload("res://addons/gdgs/runtime/loading/gaussian_asset_loader.gd")

const SOURCES := [
	"res://assets/valid_standard_3.ply",
	"res://assets/valid_compressed_3.compressed.ply",
	"res://assets/valid_legacy_3.splat",
	"res://assets/valid_bundled_v2_3.sog"
]

var _finished := false

func _ready() -> void:
	get_tree().create_timer(30.0).timeout.connect(_on_timeout)
	call_deferred("_run")

func _run() -> void:
	var loader = GaussianAssetLoader.new()
	add_child(loader)
	var completed := {}
	var failures := {}
	loader.request_completed.connect(func(request_id: int, _generation: int, lease: Variant) -> void:
		completed[request_id] = lease
	)
	loader.request_failed.connect(func(request_id: int, _generation: int, error: int, error_id: String, message: String) -> void:
		failures[request_id] = {"error": error, "error_id": error_id, "message": message}
	)

	var requests: Array[Dictionary] = []
	for index in SOURCES.size():
		var source_path: String = SOURCES[index]
		if not FileAccess.file_exists(source_path):
			_finish(false, {"message": "Packaged source is missing", "source_path": source_path})
			return
		var request: Dictionary = loader.request_load(source_path, 1000 + index, 1)
		if not request.get("ok", false):
			_finish(false, {"message": "Request admission failed", "source_path": source_path, "result": request})
			return
		requests.push_back(request)

	var deadline := Time.get_ticks_msec() + 25_000
	while Time.get_ticks_msec() < deadline:
		var all_finished := true
		for request in requests:
			var request_id := int(request["request_id"])
			if not completed.has(request_id) and not failures.has(request_id):
				all_finished = false
				break
		if all_finished:
			break
		await get_tree().process_frame

	var details := {"sources": {}, "failures": failures}
	var ok := failures.is_empty()
	for index in requests.size():
		var request: Dictionary = requests[index]
		var request_id := int(request["request_id"])
		if not completed.has(request_id):
			ok = false
			details["sources"][SOURCES[index]] = {"ok": false, "message": "No completion"}
			continue
		var lease = completed[request_id]
		var resource: Variant = lease.resource
		var source_ok: bool = resource != null and int(resource.point_count) == 3 and resource.point_data_byte.size() == 720
		details["sources"][SOURCES[index]] = {"ok": source_ok, "point_count": int(resource.point_count) if resource != null else 0}
		ok = ok and source_ok
		loader.release_lease(lease)
	loader.shutdown()
	_finish(ok, details)

func _on_timeout() -> void:
	if not _finished:
		_finish(false, {"message": "Export smoke runtime timed out"})

func _finish(ok: bool, details: Dictionary) -> void:
	if _finished:
		return
	_finished = true
	var report := {
		"schema": "gdgs-export-smoke-v1",
		"ok": ok,
		"details": details
	}
	var report_path := OS.get_environment("GDGS_EXPORT_SMOKE_REPORT")
	if not report_path.is_empty():
		var file := FileAccess.open(report_path, FileAccess.WRITE)
		if file != null:
			file.store_string(JSON.stringify(report, "\t") + "\n")
	get_tree().quit(0 if ok else 1)
