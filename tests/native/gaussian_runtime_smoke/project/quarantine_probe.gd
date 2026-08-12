extends Node

const PAGE_BYTES := 240
const PAGE_CLASS_BYTES := 262144
const COMPLETION_DELAY_FRAMES := 3

var _runtime: Object
var _payload := PackedByteArray()
var _generation_a := 0
var _generation_b := 0
var _offset_a := -1
var _offset_b := -1
var _held_ages: Dictionary = {}
var _retirement: Dictionary = {}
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
		_fail("timeout", _snapshot())
		return
	if _render_step_pending:
		return
	_render_step_pending = true
	RenderingServer.call_on_render_thread(_render_step)

func _render_step() -> void:
	var outcome := _advance()
	call_deferred(&"_consume_render_step", outcome)

func _advance() -> Dictionary:
	match _stage:
		"configure":
			if not Engine.has_singleton(&"GDSpatialGaussianRuntimeInternal"):
				return _error("native_runtime_missing")
			_runtime = Engine.get_singleton(
				&"GDSpatialGaussianRuntimeInternal"
			)
			if (
				not _runtime.has_method(
					&"configure_completion_delay_for_test"
				)
				or not _runtime.has_method(
					&"pump_completion_delay_for_test"
				)
			):
				return _error("test_hooks_missing")
			var configured: Dictionary = _runtime.call(
				&"configure_reference_high",
				"GodotRenderingServer.main"
			)
			if not bool(configured.get("accepted", false)):
				return _error("configure", configured)
			var admitted := _admit("a")
			if admitted.has("reason"):
				return admitted
			_generation_a = int(admitted["generation"])
			_offset_a = int(admitted["byte_offset"])
			if _offset_a != 0:
				return _error("page_a_offset", admitted)
			var enqueued: Dictionary = _runtime.call(
				&"enqueue_upload",
				"quarantine-upload-a",
				_identity("a"),
				_generation_a,
				PAGE_BYTES
			)
			if not bool(enqueued.get("accepted", false)):
				return _error("enqueue_a", enqueued)
			_stage = "upload_a"

		"upload_a":
			var frame: Dictionary = _runtime.call(
				&"begin_upload_frame"
			)
			if not bool(frame.get("accepted", false)):
				return _error("begin_upload", frame)
			var submission_id := int(
				frame.get("submission_id", 0)
			)
			var slices: Array = frame.get("slices", [])
			if (
				submission_id <= 0
				or slices.size() != 1
				or int(frame.get("submitted_bytes", 0))
					!= PAGE_BYTES
			):
				return _error("upload_frame_shape", frame)
			var slice: Dictionary = slices[0]
			if (
				String(slice.get("upload_id", ""))
					!= "quarantine-upload-a"
				or int(slice.get("source_offset_bytes", -1)) != 0
				or int(slice.get("slice_bytes", 0)) != PAGE_BYTES
				or not bool(slice.get("final_slice", false))
			):
				return _error("upload_slice_shape", slice)
			var written: Dictionary = _runtime.call(
				&"write_upload_slice",
				"quarantine-upload-a",
				submission_id,
				0,
				_payload
			)
			if not bool(written.get("accepted", false)):
				return _error("write_a", written)
			var readiness: Dictionary = _runtime.call(
				&"record_readiness",
				"quarantine-upload-a",
				_generation_a,
				1,
				submission_id
			)
			if not bool(readiness.get("accepted", false)):
				return _error("readiness_a", readiness)
			var proof: Dictionary = _runtime.call(
				&"submit_completion_proof",
				_identity("a"),
				_generation_a,
				submission_id,
				0,
				4
			)
			if not bool(proof.get("accepted", false)):
				return _error("proof_a", proof)
			_stage = "wait_ready"

		"wait_ready":
			var publications: Array = _runtime.call(
				&"poll_publications"
			)
			if publications.is_empty():
				return {}
			if (
				publications.size() != 1
				or String(
					(publications[0] as Dictionary).get(
						"content_identity",
						""
					)
				) != _identity("a")
			):
				return _error(
					"unexpected_publication",
					publications
				)
			var delayed: Dictionary = _runtime.call(
				&"configure_completion_delay_for_test",
				COMPLETION_DELAY_FRAMES
			)
			if not bool(delayed.get("accepted", false)):
				return _error("configure_delay", delayed)
			var retire: Dictionary = _runtime.call(
				&"request_page_retirement",
				_identity("a"),
				_generation_a,
				0,
				4
			)
			if not bool(retire.get("accepted", false)):
				return _error("retire_a", retire)
			var quarantined := _snapshot()
			if (
				int(quarantined.get("active_pages", -1)) != 0
				or int(
					quarantined.get("quarantined_pages", -1)
				) != 1
				or int(
					quarantined.get(
						"physical_retiring_page_count",
						-1
					)
				) != 1
				or int(
					quarantined.get(
						"pending_completion_proofs",
						-1
					)
				) != 1
			):
				return _error(
					"retirement_not_quarantined",
					quarantined
				)
			var admitted_b := _admit("b")
			if admitted_b.has("reason"):
				return admitted_b
			_generation_b = int(admitted_b["generation"])
			_offset_b = int(admitted_b["byte_offset"])
			if (
				_offset_b == _offset_a
				or _offset_b != PAGE_CLASS_BYTES
			):
				return _error(
					"offset_reused_before_completion",
					admitted_b
				)
			_stage = "wait_delayed_retirement"

		"wait_delayed_retirement":
			var pumped: Dictionary = _runtime.call(
				&"pump_completion_delay_for_test"
			)
			if not bool(pumped.get("accepted", false)):
				return _error("pump_delay", pumped)
			for value in _runtime.call(&"poll_retirements"):
				var retired: Dictionary = value
				if (
					String(retired.get("content_identity", ""))
					== _identity("a")
				):
					_retirement = retired
			if not _retirement.is_empty():
				return _finish_after_completion(pumped)
			var state := _snapshot()
			var held_count := int(
				state.get("test_held_completion_proofs", 0)
			)
			if held_count == 0:
				return {}
			var current_frame := int(
				pumped.get("current_frame", -1)
			)
			var callback_frame := int(
				state.get(
					"test_oldest_completion_callback_frame",
					-1
				)
			)
			var release_after_frame := int(
				state.get(
					"test_oldest_completion_release_after_frame",
					-1
				)
			)
			var age := current_frame - callback_frame
			if (
				callback_frame < 0
				or release_after_frame - callback_frame
					!= COMPLETION_DELAY_FRAMES
				or age < 0
				or age > COMPLETION_DELAY_FRAMES
				or int(state.get("quarantined_pages", -1)) != 1
				or int(
					state.get(
						"physical_retiring_page_count",
						-1
					)
				) != 1
				or int(
					state.get(
						"pending_completion_proofs",
						-1
					)
				) != 1
				or int(_find_page(state, "b").get(
					"virtual_offset_bytes",
					-1
				)) != _offset_b
			):
				return _error(
					"held_completion_invariant",
					{
						"pump": pumped,
						"snapshot": state,
						"age": age
					}
				)
			if age > 0:
				_held_ages[age] = true

	return {}

func _finish_after_completion(pumped: Dictionary) -> Dictionary:
	for required_age in range(1, COMPLETION_DELAY_FRAMES + 1):
		if not _held_ages.has(required_age):
			return _error(
				"missing_full_held_frame",
				{
					"required_age": required_age,
					"held_ages": _held_ages,
					"pump": pumped
				}
			)
	var released := _snapshot()
	if (
		int(released.get("quarantined_pages", -1)) != 0
		or int(
			released.get("physical_retiring_page_count", -1)
		) != 0
		or int(
			released.get("pending_completion_proofs", -1)
		) != 0
		or int(
			released.get("test_held_completion_proofs", -1)
		) != 0
	):
		return _error("completion_did_not_release", released)
	var admitted_c := _admit("c")
	if admitted_c.has("reason"):
		return admitted_c
	if int(admitted_c.get("byte_offset", -1)) != _offset_a:
		return _error(
			"offset_not_reused_after_completion",
			admitted_c
		)
	for page in [
		{"id": "b", "generation": _generation_b},
		{"id": "c", "generation": int(admitted_c["generation"])}
	]:
		var abandoned: Dictionary = _runtime.call(
			&"abandon_unsubmitted_page",
			_identity(String(page["id"])),
			int(page["generation"])
		)
		if not bool(abandoned.get("accepted", false)):
			return _error(
				"abandon_%s" % page["id"],
				abandoned
			)
	var delay_off: Dictionary = _runtime.call(
		&"configure_completion_delay_for_test",
		0
	)
	if not bool(delay_off.get("accepted", false)):
		return _error("disable_delay", delay_off)
	var shutdown: Dictionary = _runtime.call(&"begin_shutdown")
	if not bool(shutdown.get("accepted", false)):
		return _error("begin_shutdown", shutdown)
	var final := _snapshot()
	if (
		String(final.get("phase", "")) != "destroyed"
		or not bool(final.get("terminal_zero", false))
		or int(final.get("page_count", -1)) != 0
		or int(final.get("physical_resident_page_count", -1)) != 0
		or int(final.get("physical_retiring_page_count", -1)) != 0
		or int(final.get("pending_completion_proofs", -1)) != 0
		or int(final.get("test_held_completion_proofs", -1)) != 0
		or int(final.get("completion_callbacks", -1)) != 2
	):
		return _error("final_invariants", final)
	_stage = "done"
	return {
		"result": {
			"page_a_offset": _offset_a,
			"page_b_offset_while_a_quarantined": _offset_b,
			"page_c_offset_after_completion": int(
				admitted_c["byte_offset"]
			),
			"held_ages": _held_ages,
			"retirement": _retirement,
			"final": final
		}
	}

func _admit(page_id: String) -> Dictionary:
	var admitted: Dictionary = _runtime.call(
		&"admit_page",
		_identity(page_id),
		str(page_id.unicode_at(0)).lpad(64, "0"),
		1,
		1,
		1,
		1,
		Vector3.ZERO,
		Vector3.ONE,
		"model_local_meters",
		_payload
	)
	if not bool(admitted.get("accepted", false)):
		return _error("admit_%s" % page_id, admitted)
	var buffer_rid: RID = admitted.get("buffer_rid", RID())
	if (
		int(admitted.get("generation", 0)) <= 0
		or not buffer_rid.is_valid()
		or int(admitted.get("class_bytes", 0))
			!= PAGE_CLASS_BYTES
		or int(admitted.get("physical_bytes", 0)) != PAGE_BYTES
	):
		return _error("admit_shape_%s" % page_id, admitted)
	return admitted

func _find_page(snapshot: Dictionary, page_id: String) -> Dictionary:
	for value in snapshot.get("page_table", []):
		var page: Dictionary = value
		if String(page.get("content_identity", "")) == _identity(page_id):
			return page
	return {}

func _snapshot() -> Dictionary:
	if _runtime == null or not is_instance_valid(_runtime):
		return {}
	return _runtime.call(&"snapshot")

func _identity(page_id: String) -> String:
	return "gdspatial-runtime-quarantine-%s" % page_id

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
			"[gdspatial-gaussian-quarantine] PASS ",
			JSON.stringify(outcome["result"])
		)
		get_tree().quit(0)

func _fail(reason: String, detail: Variant) -> void:
	push_error(
		"[gdspatial-gaussian-quarantine] FAIL %s %s" % [
			reason,
			JSON.stringify(detail)
		]
	)
	get_tree().quit(1)
