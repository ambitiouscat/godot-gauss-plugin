extends Node

const PAGE_IDS := ["a", "b", "c", "d", "e"]
const INITIAL_PAGE_IDS := ["a", "b", "c", "d"]
const PAGE_POINT_COUNT := 1
const PAGE_BYTES := 240

var _runtime: Object
var _payload := PackedByteArray()
var _generations: Dictionary = {}
var _upload_to_identity: Dictionary = {}
var _published: Dictionary = {}
var _retired: Dictionary = {}
var _baseline: Dictionary = {}
var _after_add: Dictionary = {}
var _after_remove_request: Dictionary = {}
var _after_remove_completion: Dictionary = {}
var _stage := "configure"
var _render_step_pending := false
var _frame_count := 0

func _ready() -> void:
	var values := PackedFloat32Array()
	values.resize(60)
	_payload = values.to_byte_array()
	if _payload.size() != PAGE_BYTES:
		_fail("payload_size", {"bytes": _payload.size()})

func _process(_delta: float) -> void:
	_frame_count += 1
	if _frame_count > 600:
		_fail("timeout", _runtime_snapshot())
		return
	if _render_step_pending:
		return
	_render_step_pending = true
	RenderingServer.call_on_render_thread(_render_step)

func _render_step() -> void:
	var failure := _advance()
	call_deferred(&"_consume_render_step", failure)

func _advance() -> Dictionary:
	match _stage:
		"configure":
			if not Engine.has_singleton(&"GDSpatialGaussianRuntimeInternal"):
				return _error("native_runtime_missing")
			_runtime = Engine.get_singleton(
				&"GDSpatialGaussianRuntimeInternal"
			)
			var configured: Dictionary = _runtime.call(
				&"configure_reference_high",
				"GodotRenderingServer.main"
			)
			if not bool(configured.get("accepted", false)):
				return _error("configure", configured)
			var admitted := _admit_and_enqueue(INITIAL_PAGE_IDS)
			if not admitted.is_empty():
				return admitted
			_stage = "upload_initial"

		"upload_initial":
			var uploaded := _upload_frame(INITIAL_PAGE_IDS)
			if not uploaded.is_empty():
				return uploaded
			_stage = "wait_initial"

		"wait_initial":
			_collect_publications()
			if not _all_recorded(_published, INITIAL_PAGE_IDS):
				return {}
			_baseline = _runtime_snapshot()
			var baseline_error := _validate_snapshot(
				_baseline,
				INITIAL_PAGE_IDS,
				4,
				4
			)
			if not baseline_error.is_empty():
				return baseline_error
			var duplicate_upload: Dictionary = _runtime.call(
				&"enqueue_upload",
				"gdspatial-runtime-churn-upload-a-duplicate",
				_page_identity("a"),
				int(_generations["a"]),
				PAGE_BYTES
			)
			if (
				bool(duplicate_upload.get("accepted", false))
				or String(duplicate_upload.get("status", ""))
					!= "IMMUTABLE_PAGE_ALREADY_UPLOADED"
			):
				return _error(
					"immutable_page_reupload_not_rejected",
					duplicate_upload
				)
			var after_duplicate_rejection := _runtime_snapshot()
			if after_duplicate_rejection != _baseline:
				return _error(
					"duplicate_rejection_mutated_snapshot",
					{
						"before": _baseline,
						"after": after_duplicate_rejection
					}
				)
			var admitted := _admit_and_enqueue(["e"])
			if not admitted.is_empty():
				return admitted
			_stage = "upload_added"

		"upload_added":
			var uploaded := _upload_frame(["e"])
			if not uploaded.is_empty():
				return uploaded
			_stage = "wait_added"

		"wait_added":
			_collect_publications()
			if not _all_recorded(_published, PAGE_IDS):
				return {}
			_after_add = _runtime_snapshot()
			var add_error := _validate_snapshot(
				_after_add,
				PAGE_IDS,
				5,
				5
			)
			if not add_error.is_empty():
				return add_error
			var unchanged_error := _require_unchanged_pages(
				_baseline,
				_after_add,
				INITIAL_PAGE_IDS,
				"add"
			)
			if not unchanged_error.is_empty():
				return unchanged_error
			var retired: Dictionary = _runtime.call(
				&"request_page_retirement",
				_page_identity("b"),
				int(_generations["b"]),
				0,
				4
			)
			if not bool(retired.get("accepted", false)):
				return _error("retire_b", retired)
			_after_remove_request = _runtime_snapshot()
			var request_error := _validate_remove_request()
			if not request_error.is_empty():
				return request_error
			_stage = "wait_removed"

		"wait_removed":
			_collect_retirements()
			if not _retired.has("b"):
				return {}
			_after_remove_completion = _runtime_snapshot()
			var completion_error := _validate_remove_completion()
			if not completion_error.is_empty():
				return completion_error
			for page_id in ["a", "c", "d", "e"]:
				var retired: Dictionary = _runtime.call(
					&"request_page_retirement",
					_page_identity(page_id),
					int(_generations[page_id]),
					0,
					4
				)
				if not bool(retired.get("accepted", false)):
					return _error(
						"cleanup_retire_%s" % page_id,
						retired
					)
			_stage = "wait_cleanup"

		"wait_cleanup":
			_collect_retirements()
			if not _all_recorded(_retired, PAGE_IDS):
				return {}
			var before_shutdown := _runtime_snapshot()
			if (
				int(before_shutdown.get("active_pages", -1)) != 0
				or int(before_shutdown.get("quarantined_pages", -1)) != 0
				or int(before_shutdown.get("physical_resident_page_count", -1)) != 0
				or int(before_shutdown.get("physical_retiring_page_count", -1)) != 0
				or int(before_shutdown.get("pending_completion_proofs", -1)) != 0
			):
				return _error("cleanup_not_zero", before_shutdown)
			var shutdown: Dictionary = _runtime.call(&"begin_shutdown")
			if not bool(shutdown.get("accepted", false)):
				return _error("begin_shutdown", shutdown)
			var final := _runtime_snapshot()
			if (
				String(final.get("phase", "")) != "destroyed"
				or not bool(final.get("terminal_zero", false))
				or int(final.get("physical_attribute_upload_count", -1)) != 5
				or int(final.get("physical_attribute_upload_bytes", -1))
					!= PAGE_IDS.size() * PAGE_BYTES
			):
				return _error("final_invariants", final)
			_stage = "done"
			return {
				"result": {
					"baseline": _baseline,
					"after_add": _after_add,
					"after_remove_request": _after_remove_request,
					"after_remove_completion": _after_remove_completion,
					"final": final
				}
			}

	return {}

func _admit_and_enqueue(page_ids: Array) -> Dictionary:
	for page_id: String in page_ids:
		var admitted: Dictionary = _runtime.call(
			&"admit_page",
			_page_identity(page_id),
			_page_hash(page_id),
			1,
			1,
			1,
			PAGE_POINT_COUNT,
			Vector3.ZERO,
			Vector3.ONE,
			"model_local_meters",
			_payload
		)
		if not bool(admitted.get("accepted", false)):
			return _error("admit_%s" % page_id, admitted)
		var generation := int(admitted.get("generation", 0))
		var buffer_rid: RID = admitted.get("buffer_rid", RID())
		if (
			generation <= 0
			or not buffer_rid.is_valid()
			or int(admitted.get("buffer_offset_bytes", -1)) != 0
			or int(admitted.get("physical_bytes", 0)) != PAGE_BYTES
		):
			return _error("admit_identity_%s" % page_id, admitted)
		_generations[page_id] = generation
		var upload_id := _upload_id(page_id)
		_upload_to_identity[upload_id] = page_id
		var enqueued: Dictionary = _runtime.call(
			&"enqueue_upload",
			upload_id,
			_page_identity(page_id),
			generation,
			PAGE_BYTES
		)
		if not bool(enqueued.get("accepted", false)):
			return _error("enqueue_%s" % page_id, enqueued)
	return {}

func _upload_frame(expected_page_ids: Array) -> Dictionary:
	var frame: Dictionary = _runtime.call(&"begin_upload_frame")
	if not bool(frame.get("accepted", false)):
		return _error("begin_upload_frame", frame)
	var submission_id := int(frame.get("submission_id", 0))
	var slices: Array = frame.get("slices", [])
	if (
		submission_id <= 0
		or slices.size() != expected_page_ids.size()
		or int(frame.get("submitted_bytes", 0))
			!= expected_page_ids.size() * PAGE_BYTES
	):
		return _error("upload_frame_shape", frame)
	var completed_ids: Dictionary = {}
	for value in slices:
		var slice: Dictionary = value
		var upload_id := String(slice.get("upload_id", ""))
		if not _upload_to_identity.has(upload_id):
			return _error("unknown_upload_slice", slice)
		var page_id := String(_upload_to_identity[upload_id])
		if not expected_page_ids.has(page_id):
			return _error("unexpected_upload_slice", slice)
		var source_offset := int(slice.get("source_offset_bytes", -1))
		var slice_bytes := int(slice.get("slice_bytes", 0))
		if (
			source_offset != 0
			or slice_bytes != PAGE_BYTES
			or not bool(slice.get("final_slice", false))
		):
			return _error("invalid_upload_slice", slice)
		var written: Dictionary = _runtime.call(
			&"write_upload_slice",
			upload_id,
			submission_id,
			source_offset,
			_payload
		)
		if not bool(written.get("accepted", false)):
			return _error("write_%s" % page_id, written)
		var readiness: Dictionary = _runtime.call(
			&"record_readiness",
			upload_id,
			int(_generations[page_id]),
			1,
			submission_id
		)
		if not bool(readiness.get("accepted", false)):
			return _error("readiness_%s" % page_id, readiness)
		completed_ids[page_id] = true
	if not _all_recorded(completed_ids, expected_page_ids):
		return _error("upload_set_incomplete", completed_ids)
	for page_id: String in expected_page_ids:
		var proof: Dictionary = _runtime.call(
			&"submit_completion_proof",
			_page_identity(page_id),
			int(_generations[page_id]),
			submission_id,
			0,
			4
		)
		if not bool(proof.get("accepted", false)):
			return _error("proof_%s" % page_id, proof)
	return {}

func _collect_publications() -> void:
	for value in _runtime.call(&"poll_publications"):
		var publication: Dictionary = value
		var identity := String(publication.get("content_identity", ""))
		var page_id := _page_id_from_identity(identity)
		if not page_id.is_empty():
			_published[page_id] = publication

func _collect_retirements() -> void:
	for value in _runtime.call(&"poll_retirements"):
		var retirement: Dictionary = value
		var identity := String(retirement.get("content_identity", ""))
		var page_id := _page_id_from_identity(identity)
		if not page_id.is_empty():
			_retired[page_id] = retirement

func _validate_snapshot(
	snapshot: Dictionary,
	expected_page_ids: Array,
	expected_page_count: int,
	expected_upload_count: int
) -> Dictionary:
	var pages := _page_map(snapshot)
	if (
		int(snapshot.get("active_pages", -1)) != expected_page_count
		or int(snapshot.get("physical_resident_page_count", -1)) != expected_page_count
		or int(snapshot.get("physical_resident_bytes", -1))
			!= expected_page_count * PAGE_BYTES
		or int(snapshot.get("physical_retiring_page_count", -1)) != 0
		or int(snapshot.get("pending_upload_slice_count", -1)) != 0
		or int(snapshot.get("pending_completion_proofs", -1)) != 0
		or int(snapshot.get("physical_attribute_upload_count", -1))
			!= expected_upload_count
		or int(snapshot.get("physical_attribute_upload_bytes", -1))
			!= expected_upload_count * PAGE_BYTES
		or pages.size() != expected_page_count
	):
		return _error("snapshot_totals", snapshot)
	for page_id: String in expected_page_ids:
		var identity := _page_identity(page_id)
		if not pages.has(identity):
			return _error("snapshot_page_missing_%s" % page_id, snapshot)
		var page: Dictionary = pages[identity]
		if (
			int(page.get("allocation_id", 0)) <= 0
			or int(page.get("generation", 0)) != int(_generations[page_id])
			or int(page.get("virtual_offset_bytes", -1)) < 0
			or int(page.get("virtual_offset_bytes", -1))
				% int(snapshot.get("allocation_alignment_bytes", 1)) != 0
			or int(page.get("buffer_offset_bytes", -1)) != 0
			or int(page.get("physical_bytes", 0)) != PAGE_BYTES
			or int(page.get("attribute_upload_count", 0)) != 1
			or int(page.get("attribute_upload_bytes", 0)) != PAGE_BYTES
			or not bool(page.get("buffer_valid", false))
		):
			return _error("snapshot_page_invalid_%s" % page_id, page)
	return {}

func _validate_remove_request() -> Dictionary:
	var expected_ids := ["a", "c", "d", "e"]
	var unchanged := _require_unchanged_pages(
		_after_add,
		_after_remove_request,
		expected_ids,
		"remove_request"
	)
	if not unchanged.is_empty():
		return unchanged
	var pages := _page_map(_after_remove_request)
	if (
		pages.has(_page_identity("b"))
		or int(_after_remove_request.get("active_pages", -1)) != 4
		or int(_after_remove_request.get("quarantined_pages", -1)) != 1
		or int(_after_remove_request.get("physical_resident_page_count", -1)) != 4
		or int(_after_remove_request.get("physical_retiring_page_count", -1)) != 1
		or int(_after_remove_request.get("physical_attribute_upload_count", -1)) != 5
	):
		return _error("remove_request_totals", _after_remove_request)
	return {}

func _validate_remove_completion() -> Dictionary:
	var expected_ids := ["a", "c", "d", "e"]
	var unchanged := _require_unchanged_pages(
		_after_add,
		_after_remove_completion,
		expected_ids,
		"remove_completion"
	)
	if not unchanged.is_empty():
		return unchanged
	var pages := _page_map(_after_remove_completion)
	if (
		pages.has(_page_identity("b"))
		or int(_after_remove_completion.get("active_pages", -1)) != 4
		or int(_after_remove_completion.get("quarantined_pages", -1)) != 0
		or int(_after_remove_completion.get("physical_resident_page_count", -1)) != 4
		or int(_after_remove_completion.get("physical_retiring_page_count", -1)) != 0
		or int(_after_remove_completion.get("physical_attribute_upload_count", -1)) != 5
	):
		return _error("remove_completion_totals", _after_remove_completion)
	return {}

func _require_unchanged_pages(
	before: Dictionary,
	after: Dictionary,
	page_ids: Array,
	operation: String
) -> Dictionary:
	var before_pages := _page_map(before)
	var after_pages := _page_map(after)
	var fields := [
		"content_identity",
		"content_hash",
		"layout_version",
		"shader_version",
		"allocation_id",
		"generation",
		"virtual_offset_bytes",
		"class_bytes",
		"physical_bytes",
		"buffer_offset_bytes",
		"buffer_valid",
		"attribute_upload_count",
		"attribute_upload_bytes"
	]
	for page_id: String in page_ids:
		var identity := _page_identity(page_id)
		if not before_pages.has(identity) or not after_pages.has(identity):
			return _error(
				"%s_page_missing_%s" % [operation, page_id],
				{"before": before, "after": after}
			)
		var before_page: Dictionary = before_pages[identity]
		var after_page: Dictionary = after_pages[identity]
		for field: String in fields:
			if before_page.get(field) != after_page.get(field):
				return _error(
					"%s_changed_%s_%s" % [operation, page_id, field],
					{
						"before": before_page,
						"after": after_page
					}
				)
	return {}

func _page_map(snapshot: Dictionary) -> Dictionary:
	var result: Dictionary = {}
	for value in snapshot.get("page_table", []):
		var page: Dictionary = value
		result[String(page.get("content_identity", ""))] = page
	return result

func _all_recorded(records: Dictionary, page_ids: Array) -> bool:
	for page_id: String in page_ids:
		if not records.has(page_id):
			return false
	return true

func _runtime_snapshot() -> Dictionary:
	if _runtime == null or not is_instance_valid(_runtime):
		return {}
	return _runtime.call(&"snapshot")

func _page_identity(page_id: String) -> String:
	return "gdspatial-runtime-churn-%s" % page_id

func _page_id_from_identity(identity: String) -> String:
	var prefix := "gdspatial-runtime-churn-"
	return identity.trim_prefix(prefix) if identity.begins_with(prefix) else ""

func _page_hash(page_id: String) -> String:
	return str(page_id.unicode_at(0)).lpad(64, "0")

func _upload_id(page_id: String) -> String:
	return "gdspatial-runtime-churn-upload-%s" % page_id

func _error(reason: String, detail: Variant = {}) -> Dictionary:
	return {
		"reason": reason,
		"detail": detail
	}

func _consume_render_step(outcome: Dictionary) -> void:
	_render_step_pending = false
	if outcome.has("reason"):
		_fail(String(outcome["reason"]), outcome.get("detail", {}))
		return
	if outcome.has("result"):
		print(
			"[gdspatial-gaussian-churn] PASS ",
			JSON.stringify(outcome["result"])
		)
		get_tree().quit(0)

func _fail(reason: String, detail: Variant) -> void:
	push_error(
		"[gdspatial-gaussian-churn] FAIL %s %s" % [
			reason,
			JSON.stringify(detail)
		]
	)
	get_tree().quit(1)
