extends Node

const GpuStateCacheScript := preload(
	"res://addons/gdgs/runtime/render/gaussian_gpu_state_cache.gd"
)
const UPLOAD_CAP_BYTES := 64 * 1024 * 1024
const POINT_COUNT := 279621
const PAGE_BYTES := POINT_COUNT * 240

var _cache = GpuStateCacheScript.new()
var _page := {
	"content_identity": "gdspatial-runtime-smoke-page",
	"content_hash": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
	"schema_version": 1,
	"layout_version": 1,
	"shader_version": 1,
	"point_count": POINT_COUNT,
	"aabb_min": Vector3.ZERO,
	"aabb_max": Vector3.ONE,
	"coordinate_space": "model_local_meters",
	"unaligned_bytes": PAGE_BYTES
}
var _bytes := PackedByteArray()
var _render_step_pending := false
var _shutdown_started := false
var _ready_snapshot: Dictionary = {}
var _frame_count := 0
var _descriptor_rejections_checked := false

func _ready() -> void:
	_bytes.resize(PAGE_BYTES)

func _process(_delta: float) -> void:
	_frame_count += 1
	if _frame_count > 600:
		_fail("timeout", _cache.get_residency_snapshot())
		return
	if _render_step_pending:
		return
	_render_step_pending = true
	RenderingServer.call_on_render_thread(_render_step)

func _render_step() -> void:
	_cache.flush_pending_cleanup()
	if not _descriptor_rejections_checked:
		if not _validate_descriptor_rejections():
			return
		_descriptor_rejections_checked = true
	var residency_error := ERR_BUSY
	if not _shutdown_started:
		residency_error = _cache.ensure_resident_page(_page, _bytes)
		var ready: Dictionary = _cache.get_residency_snapshot()
		if residency_error == OK:
			_ready_snapshot = ready.duplicate(true)
			_shutdown_started = true
			_cache.shutdown()
	var snapshot: Dictionary = _cache.get_residency_snapshot()
	call_deferred(
		&"_consume_render_step",
		residency_error,
		snapshot
	)

func _validate_descriptor_rejections() -> bool:
	if not Engine.has_singleton(&"GDSpatialGaussianRuntimeInternal"):
		_fail("native_runtime_missing", {})
		return false
	var runtime: Object = Engine.get_singleton(
		&"GDSpatialGaussianRuntimeInternal"
	)
	var configured: Dictionary = runtime.call(
		&"configure_reference_high",
		"GodotRenderingServer.main"
	)
	if not bool(configured.get("accepted", false)):
		_fail("native_runtime_configuration", configured)
		return false
	var unknown_layout: Dictionary = runtime.call(
		&"admit_page",
		"gdspatial-runtime-reject-layout",
		"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
		1,
		2,
		1,
		POINT_COUNT,
		Vector3.ZERO,
		Vector3.ONE,
		"model_local_meters",
		_bytes
	)
	var invalid_size: Dictionary = runtime.call(
		&"admit_page",
		"gdspatial-runtime-reject-size",
		"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc",
		1,
		1,
		1,
		POINT_COUNT + 1,
		Vector3.ZERO,
		Vector3.ONE,
		"model_local_meters",
		_bytes
	)
	var foreign_write: Dictionary = runtime.call(
		&"write_upload_slice",
		"unknown-upload",
		1,
		0,
		_bytes.slice(0, 4)
	)
	var foreign_proof: Dictionary = runtime.call(
		&"submit_completion_proof",
		"unknown-page",
		1,
		1,
		0,
		4
	)
	var snapshot: Dictionary = runtime.call(&"snapshot")
	if (
		String(unknown_layout.get("status", "")) != "UNKNOWN_LAYOUT_VERSION"
		or bool(unknown_layout.get("accepted", false))
		or String(invalid_size.get("status", "")) != "INVALID_PAYLOAD_SIZE"
		or bool(invalid_size.get("accepted", false))
		or String(foreign_write.get("status", "")) != "UPLOAD_SLICE_MISMATCH"
		or bool(foreign_write.get("accepted", false))
		or String(foreign_proof.get("status", ""))
			!= "COMPLETION_PAGE_IDENTITY_MISMATCH"
		or bool(foreign_proof.get("accepted", false))
		or int(snapshot.get("active_pages", -1)) != 0
		or int(snapshot.get("physical_resident_page_count", -1)) != 0
	):
		_fail(
			"descriptor_rejection_boundary",
			{
				"unknown_layout": unknown_layout,
				"invalid_size": invalid_size,
				"foreign_write": foreign_write,
				"foreign_proof": foreign_proof,
				"native_snapshot": snapshot
			}
		)
		return false
	return true

func _consume_render_step(
	residency_error: int,
	snapshot: Dictionary
) -> void:
	_render_step_pending = false
	if residency_error != OK and residency_error != ERR_BUSY:
		_fail("residency_error_%d" % residency_error, snapshot)
		return
	if not _shutdown_started:
		return
	var native_ready: Dictionary = _ready_snapshot.get(
		"native_snapshot",
		{}
	)
	var page_table: Array = native_ready.get("page_table", [])
	var resident_page: Dictionary = (
		page_table[0] if page_table.size() == 1 else {}
	)
	if (
		String(_ready_snapshot.get("residency_state", "")) != "ready"
		or int(_ready_snapshot.get("uploaded_bytes", 0)) != PAGE_BYTES
		or int(_ready_snapshot.get("buffer_offset_bytes", -1)) != 0
		or int(_ready_snapshot.get("virtual_offset_bytes", -1)) < 0
		or int(native_ready.get("active_pages", 0)) != 1
		or int(native_ready.get("physical_resident_page_count", 0)) != 1
		or int(native_ready.get("physical_resident_bytes", 0)) != PAGE_BYTES
		or int(native_ready.get("physical_retiring_page_count", -1)) != 0
		or int(native_ready.get("pending_upload_slice_count", -1)) != 0
		or page_table.size() != 1
		or String(resident_page.get("content_identity", "")) != String(
			_page["content_identity"]
		)
		or int(resident_page.get("generation", 0)) != int(
			_ready_snapshot.get("generation", -1)
		)
		or int(resident_page.get("virtual_offset_bytes", -1)) != int(
			_ready_snapshot.get("virtual_offset_bytes", -2)
		)
		or int(resident_page.get("buffer_offset_bytes", -1)) != 0
		or int(resident_page.get("physical_bytes", 0)) != PAGE_BYTES
		or not bool(resident_page.get("buffer_valid", false))
		or int(native_ready.get("active_bytes", 0))
			+ int(native_ready.get("quarantined_bytes", 0))
			+ int(native_ready.get("total_free_bytes", 0))
			!= int(native_ready.get("resident_capacity_bytes", -1))
		or int(native_ready.get("largest_free_block_bytes", -1))
			> int(native_ready.get("total_free_bytes", -1))
		or int(native_ready.get("pending_completion_proofs", -1)) != 0
		or int(native_ready.get("completion_callbacks", 0)) < 1
		or int(native_ready.get("upload_bytes_per_frame", 0)) != UPLOAD_CAP_BYTES
		or int(native_ready.get("upload_frames_submitted", 0)) != 2
		or int(native_ready.get("upload_peak_frame_submitted_bytes", 0)) != UPLOAD_CAP_BYTES
		or int(native_ready.get("upload_last_frame_submitted_bytes", 0)) != PAGE_BYTES - UPLOAD_CAP_BYTES
	):
		_fail("ready_invariants", _ready_snapshot)
		return
	var native_final: Dictionary = snapshot.get("native_snapshot", {})
	if (
		String(native_final.get("phase", "")) == "destroyed"
		and bool(native_final.get("terminal_zero", false))
		and int(native_final.get("pending_completion_proofs", -1)) == 0
		and int(native_final.get("pending_upload_slice_count", -1)) == 0
		and int(native_final.get("physical_resident_page_count", -1)) == 0
		and int(native_final.get("physical_resident_bytes", -1)) == 0
		and int(native_final.get("physical_retiring_page_count", -1)) == 0
		and int(native_final.get("physical_retiring_bytes", -1)) == 0
		and Array(native_final.get("page_table", [])).is_empty()
		and int(native_final.get("total_free_bytes", 0))
			== int(native_final.get("resident_capacity_bytes", -1))
		and int(snapshot.get("retiring_page_count", -1)) == 0
		and int(native_final.get("completion_callbacks", 0)) >= 2
	):
		print(
			"[gdspatial-gaussian-runtime] PASS ",
			JSON.stringify({
				"ready": _ready_snapshot,
				"final": snapshot
			})
		)
		get_tree().quit(0)

func _fail(reason: String, snapshot: Dictionary) -> void:
	push_error(
		"[gdspatial-gaussian-runtime] FAIL %s %s" % [
			reason,
			JSON.stringify(snapshot)
		]
	)
	get_tree().quit(1)
