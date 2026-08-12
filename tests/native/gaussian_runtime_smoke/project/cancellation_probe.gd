extends Node

const ITERATIONS := 100
const PAGE_BYTES := 240
const COMPLETION_DELAY_FRAMES := 3

var _runtime: Object
var _payload := PackedByteArray()
var _stage := "configure"
var _iteration := 0
var _frame_count := 0
var _render_step_pending := false
var _identity := ""
var _upload_id := ""
var _generation := 0
var _stale_generation := 0
var _successor_generation := 0
var _stale_submission := 0
var _stale_retired := false
var _counts := {
	"pre_upload": 0,
	"submitted": 0,
	"completed_before_publication": 0,
	"stale_publications": 0,
	"successor_publications": 0,
	"retirements": 0
}

func _ready() -> void:
	var values := PackedFloat32Array()
	values.resize(60)
	_payload = values.to_byte_array()
	if _payload.size() != PAGE_BYTES:
		_fail("payload_size", {"bytes": _payload.size()})

func _process(_delta: float) -> void:
	_frame_count += 1
	if _frame_count > 4800:
		_fail("timeout", {
			"stage": _stage,
			"iteration": _iteration,
			"snapshot": _snapshot()
		})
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
			for method in [
				&"configure_completion_delay_for_test",
				&"pump_completion_delay_for_test"
			]:
				if not _runtime.has_method(method):
					return _error("test_hook_missing", method)
			var configured: Dictionary = _runtime.call(
				&"configure_reference_high",
				"GodotRenderingServer.main"
			)
			if not bool(configured.get("accepted", false)):
				return _error("configure", configured)
			var baseline := _baseline_error("configured")
			if not baseline.is_empty():
				return baseline
			_stage = "pre_start"

		"pre_start":
			if _iteration >= ITERATIONS:
				_iteration = 0
				_stage = "submitted_start"
				return {}
			_identity = _page_identity("pre", _iteration)
			_upload_id = _page_upload("pre", _iteration)
			var admitted := _admit(_identity, _iteration + 1)
			if admitted.has("reason"):
				return admitted
			_generation = int(admitted["generation"])
			var enqueued := _enqueue(
				_identity,
				_generation,
				_upload_id
			)
			if enqueued.has("reason"):
				return enqueued
			var queued := _snapshot()
			if (
				int(queued.get("active_pages", -1)) != 1
				or int(queued.get("staging_committed_bytes", 0)) <= 0
				or int(queued.get("upload_binding_count", -1)) != 1
				or int(queued.get("pending_readiness", -1)) != 0
			):
				return _error("pre_not_queued", queued)
			var retired := _retire(_identity, _generation)
			if retired.has("reason"):
				return retired
			var cancelling := _snapshot()
			if (
				int(cancelling.get("active_pages", -1)) != 0
				or int(cancelling.get("quarantined_pages", -1)) != 1
				or int(
					cancelling.get(
						"physical_retiring_page_count",
						-1
					)
				) != 1
				or int(
					cancelling.get(
						"pending_completion_proofs",
						-1
					)
				) != 1
				or int(
					cancelling.get(
						"staging_committed_bytes",
						-1
					)
				) != 0
				or int(cancelling.get("upload_binding_count", -1)) != 0
			):
				return _error("pre_not_cancelled", cancelling)
			_stage = "pre_wait"

		"pre_wait":
			var publication_error := _reject_publications("pre")
			if not publication_error.is_empty():
				return publication_error
			if not _poll_retirement(_identity, _generation):
				return {}
			var baseline := _baseline_error("pre")
			if not baseline.is_empty():
				return baseline
			_counts["pre_upload"] = int(_counts["pre_upload"]) + 1
			_iteration += 1
			_stage = "pre_start"

		"submitted_start":
			if _iteration >= ITERATIONS:
				_iteration = 0
				_stage = "completed_start"
				return {}
			_identity = _page_identity("submitted", _iteration)
			_upload_id = _page_upload("submitted", _iteration)
			var admitted := _admit(
				_identity,
				ITERATIONS + _iteration + 1
			)
			if admitted.has("reason"):
				return admitted
			_generation = int(admitted["generation"])
			var enqueued := _enqueue(
				_identity,
				_generation,
				_upload_id
			)
			if enqueued.has("reason"):
				return enqueued
			var submitted := _submit_upload(
				_identity,
				_generation,
				_upload_id,
				false
			)
			if submitted.has("reason"):
				return submitted
			var before_cancel := _snapshot()
			if (
				int(before_cancel.get("active_pages", -1)) != 1
				or int(
					before_cancel.get(
						"staging_committed_bytes",
						0
					)
				) <= 0
				or int(
					before_cancel.get("pending_readiness", -1)
				) != 1
				or int(
					before_cancel.get("upload_binding_count", -1)
				) != 1
				or int(
					before_cancel.get(
						"pending_completion_proofs",
						-1
					)
				) != 0
			):
				return _error(
					"submitted_not_pending",
					before_cancel
				)
			var retired := _retire(_identity, _generation)
			if retired.has("reason"):
				return retired
			var cancelling := _snapshot()
			if (
				int(cancelling.get("active_pages", -1)) != 0
				or int(cancelling.get("quarantined_pages", -1)) != 1
				or int(
					cancelling.get(
						"pending_completion_proofs",
						-1
					)
				) != 1
				or int(
					cancelling.get(
						"staging_committed_bytes",
						0
					)
				) <= 0
				or int(cancelling.get("pending_readiness", -1)) != 1
				or int(cancelling.get("upload_binding_count", -1)) != 0
			):
				return _error(
					"submitted_not_cancelled",
					cancelling
				)
			_stage = "submitted_wait"

		"submitted_wait":
			var publication_error := _reject_publications("submitted")
			if not publication_error.is_empty():
				return publication_error
			if not _poll_retirement(_identity, _generation):
				return {}
			var baseline := _baseline_error("submitted")
			if not baseline.is_empty():
				return baseline
			_counts["submitted"] = int(_counts["submitted"]) + 1
			_iteration += 1
			_stage = "submitted_start"

		"completed_start":
			if _iteration >= ITERATIONS:
				_stage = "finish"
				return {}
			var delayed: Dictionary = _runtime.call(
				&"configure_completion_delay_for_test",
				COMPLETION_DELAY_FRAMES
			)
			if not bool(delayed.get("accepted", false)):
				return _error("configure_delay", delayed)
			_identity = _page_identity("completed", _iteration)
			_upload_id = _page_upload("stale", _iteration)
			var admitted := _admit(
				_identity,
				ITERATIONS * 2 + _iteration + 1
			)
			if admitted.has("reason"):
				return admitted
			_stale_generation = int(admitted["generation"])
			var enqueued := _enqueue(
				_identity,
				_stale_generation,
				_upload_id
			)
			if enqueued.has("reason"):
				return enqueued
			var submitted := _submit_upload(
				_identity,
				_stale_generation,
				_upload_id,
				true
			)
			if submitted.has("reason"):
				return submitted
			_stale_submission = int(submitted["submission_id"])
			_stale_retired = false
			_stage = "completed_wait_callback"

		"completed_wait_callback":
			var pumped := _pump_delay()
			if pumped.has("reason"):
				return pumped
			if int(pumped.get("completed_count", 0)) != 0:
				return _error(
					"stale_published_before_cancel",
					pumped
				)
			var publication_error := _reject_publications(
				"completed_before_cancel"
			)
			if not publication_error.is_empty():
				return publication_error
			var held := _snapshot()
			if int(held.get("test_held_completion_proofs", 0)) == 0:
				return {}
			if (
				int(
					held.get("test_held_completion_proofs", -1)
				) != 1
				or int(
					held.get("pending_completion_proofs", -1)
				) != 1
				or int(held.get("pending_readiness", -1)) != 1
				or int(held.get("active_pages", -1)) != 1
			):
				return _error("stale_callback_shape", held)
			var retired := _retire(
				_identity,
				_stale_generation
			)
			if retired.has("reason"):
				return retired
			var cancelled := _snapshot()
			if (
				int(cancelled.get("active_pages", -1)) != 0
				or int(cancelled.get("quarantined_pages", -1)) != 1
				or int(
					cancelled.get(
						"physical_retiring_page_count",
						-1
					)
				) != 1
				or int(
					cancelled.get(
						"pending_completion_proofs",
						-1
					)
				) != 2
				or int(cancelled.get("pending_readiness", -1)) != 1
				or int(cancelled.get("upload_binding_count", -1)) != 0
			):
				return _error(
					"completed_not_cancelled",
					cancelled
				)
			_stage = "completed_wait_retirement"

		"completed_wait_retirement":
			var pumped := _pump_delay()
			if pumped.has("reason"):
				return pumped
			var publication_error := _reject_publications(
				"completed_stale"
			)
			if not publication_error.is_empty():
				return publication_error
			if not _stale_retired:
				_stale_retired = _poll_retirement(
					_identity,
					_stale_generation
				)
			var waiting := _snapshot()
			if (
				not _stale_retired
				or int(
					waiting.get(
						"pending_completion_proofs",
						-1
					)
				) != 0
				or int(
					waiting.get(
						"test_held_completion_proofs",
						-1
					)
				) != 0
			):
				return {}
			var delay_off: Dictionary = _runtime.call(
				&"configure_completion_delay_for_test",
				0
			)
			if not bool(delay_off.get("accepted", false)):
				return _error("disable_delay", delay_off)
			var baseline := _baseline_error("completed_stale")
			if not baseline.is_empty():
				return baseline
			_upload_id = _page_upload("successor", _iteration)
			var admitted := _admit(
				_identity,
				ITERATIONS * 3 + _iteration + 1
			)
			if admitted.has("reason"):
				return admitted
			_successor_generation = int(admitted["generation"])
			if _successor_generation <= _stale_generation:
				return _error(
					"successor_generation_not_advanced",
					{
						"stale": _stale_generation,
						"successor": _successor_generation
					}
				)
			var enqueued := _enqueue(
				_identity,
				_successor_generation,
				_upload_id
			)
			if enqueued.has("reason"):
				return enqueued
			var submitted := _submit_upload(
				_identity,
				_successor_generation,
				_upload_id,
				true
			)
			if submitted.has("reason"):
				return submitted
			_stage = "successor_wait_ready"

		"successor_wait_ready":
			var publications: Array = _runtime.call(
				&"poll_publications"
			)
			if publications.is_empty():
				return {}
			if publications.size() != 1:
				return _error(
					"successor_publication_count",
					publications
				)
			var publication: Dictionary = publications[0]
			if (
				String(publication.get("content_identity", ""))
					!= _identity
				or int(
					publication.get("owner_generation", 0)
				) != _successor_generation
				or int(publication.get("submission_id", 0))
					<= _stale_submission
			):
				return _error(
					"unexpected_successor_publication",
					publication
				)
			_counts["successor_publications"] = int(
				_counts["successor_publications"]
			) + 1
			var retired := _retire(
				_identity,
				_successor_generation
			)
			if retired.has("reason"):
				return retired
			_stage = "successor_wait_retirement"

		"successor_wait_retirement":
			var publication_error := _reject_publications(
				"successor_retirement"
			)
			if not publication_error.is_empty():
				return publication_error
			if not _poll_retirement(
				_identity,
				_successor_generation
			):
				return {}
			var baseline := _baseline_error("successor")
			if not baseline.is_empty():
				return baseline
			_counts["completed_before_publication"] = int(
				_counts["completed_before_publication"]
			) + 1
			_iteration += 1
			_stage = "completed_start"

		"finish":
			if (
				int(_counts["pre_upload"]) != ITERATIONS
				or int(_counts["submitted"]) != ITERATIONS
				or int(
					_counts["completed_before_publication"]
				) != ITERATIONS
				or int(_counts["stale_publications"]) != 0
				or int(_counts["successor_publications"])
					!= ITERATIONS
				or int(_counts["retirements"]) != ITERATIONS * 4
			):
				return _error("counter_mismatch", _counts)
			var before_shutdown := _snapshot()
			if (
				int(
					before_shutdown.get(
						"physical_attribute_upload_count",
						-1
					)
				) != ITERATIONS * 3
				or int(
					before_shutdown.get(
						"physical_attribute_upload_bytes",
						-1
					)
				) != ITERATIONS * 3 * PAGE_BYTES
				or int(
					before_shutdown.get(
						"completion_callbacks",
						-1
					)
				) != ITERATIONS * 6
				or int(
					before_shutdown.get(
						"completion_watermark",
						-1
					)
				) != ITERATIONS * 7
			):
				return _error(
					"production_counter_mismatch",
					before_shutdown
				)
			var shutdown: Dictionary = _runtime.call(&"begin_shutdown")
			if not bool(shutdown.get("accepted", false)):
				return _error("begin_shutdown", shutdown)
			var final := _snapshot()
			if (
				String(final.get("phase", "")) != "destroyed"
				or not bool(final.get("terminal_zero", false))
				or int(
					final.get(
						"physical_resident_page_count",
						-1
					)
				) != 0
				or int(
					final.get(
						"physical_retiring_page_count",
						-1
					)
				) != 0
				or int(
					final.get(
						"pending_completion_proofs",
						-1
					)
				) != 0
				or int(final.get("rejected_completion_proofs", -1))
					!= 0
			):
				return _error("final_invariants", final)
			_stage = "done"
			return {
				"result": {
					"iterations_per_point": ITERATIONS,
					"counts": _counts,
					"production": {
						"physical_attribute_upload_count": int(
							final[
								"physical_attribute_upload_count"
							]
						),
						"physical_attribute_upload_bytes": int(
							final[
								"physical_attribute_upload_bytes"
							]
						),
						"completion_callbacks": int(
							final["completion_callbacks"]
						),
						"completion_watermark": int(
							final["completion_watermark"]
						)
					},
					"final": final
				}
			}

	return {}

func _admit(content_identity: String, hash_seed: int) -> Dictionary:
	var admitted: Dictionary = _runtime.call(
		&"admit_page",
		content_identity,
		str(hash_seed).lpad(64, "0"),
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
		return _error("admit", {
			"identity": content_identity,
			"result": admitted
		})
	var rid: RID = admitted.get("buffer_rid", RID())
	if (
		int(admitted.get("generation", 0)) <= 0
		or not rid.is_valid()
		or int(admitted.get("physical_bytes", 0)) != PAGE_BYTES
	):
		return _error("admit_shape", admitted)
	return admitted

func _enqueue(
	content_identity: String,
	generation: int,
	upload_id: String
) -> Dictionary:
	var enqueued: Dictionary = _runtime.call(
		&"enqueue_upload",
		upload_id,
		content_identity,
		generation,
		PAGE_BYTES
	)
	if not bool(enqueued.get("accepted", false)):
		return _error("enqueue", {
			"identity": content_identity,
			"upload_id": upload_id,
			"result": enqueued
		})
	return enqueued

func _submit_upload(
	content_identity: String,
	generation: int,
	upload_id: String,
	schedule_proof: bool
) -> Dictionary:
	var frame: Dictionary = _runtime.call(&"begin_upload_frame")
	if not bool(frame.get("accepted", false)):
		return _error("begin_upload_frame", frame)
	var submission_id := int(frame.get("submission_id", 0))
	var slices: Array = frame.get("slices", [])
	if (
		submission_id <= 0
		or int(frame.get("submitted_bytes", 0)) != PAGE_BYTES
		or slices.size() != 1
	):
		return _error("upload_frame_shape", frame)
	var slice: Dictionary = slices[0]
	if (
		String(slice.get("upload_id", "")) != upload_id
		or int(slice.get("source_offset_bytes", -1)) != 0
		or int(slice.get("slice_bytes", 0)) != PAGE_BYTES
		or not bool(slice.get("final_slice", false))
	):
		return _error("upload_slice_shape", slice)
	var written: Dictionary = _runtime.call(
		&"write_upload_slice",
		upload_id,
		submission_id,
		0,
		_payload
	)
	if not bool(written.get("accepted", false)):
		return _error("write_upload_slice", written)
	var readiness: Dictionary = _runtime.call(
		&"record_readiness",
		upload_id,
		generation,
		1,
		submission_id
	)
	if not bool(readiness.get("accepted", false)):
		return _error("record_readiness", readiness)
	if schedule_proof:
		var proof: Dictionary = _runtime.call(
			&"submit_completion_proof",
			content_identity,
			generation,
			submission_id,
			0,
			4
		)
		if not bool(proof.get("accepted", false)):
			return _error("submit_completion_proof", proof)
	return {
		"submission_id": submission_id
	}

func _retire(
	content_identity: String,
	generation: int
) -> Dictionary:
	var retired: Dictionary = _runtime.call(
		&"request_page_retirement",
		content_identity,
		generation,
		0,
		4
	)
	if not bool(retired.get("accepted", false)):
		return _error("request_page_retirement", {
			"identity": content_identity,
			"generation": generation,
			"result": retired
		})
	return retired

func _pump_delay() -> Dictionary:
	var pumped: Dictionary = _runtime.call(
		&"pump_completion_delay_for_test"
	)
	if not bool(pumped.get("accepted", false)):
		return _error("pump_completion_delay", pumped)
	return pumped

func _reject_publications(point: String) -> Dictionary:
	var publications: Array = _runtime.call(&"poll_publications")
	if publications.is_empty():
		return {}
	_counts["stale_publications"] = int(
		_counts["stale_publications"]
	) + publications.size()
	return _error("%s_stale_publication" % point, publications)

func _poll_retirement(
	content_identity: String,
	generation: int
) -> bool:
	var matched := false
	for value in _runtime.call(&"poll_retirements"):
		var retirement: Dictionary = value
		if (
			String(retirement.get("content_identity", ""))
				== content_identity
			and int(retirement.get("generation", 0)) == generation
		):
			if matched:
				return false
			matched = true
			_counts["retirements"] = int(
				_counts["retirements"]
			) + 1
		else:
			_fail("unexpected_retirement", retirement)
	return matched

func _baseline_error(point: String) -> Dictionary:
	var state := _snapshot()
	if (
		int(state.get("page_count", -1)) != 0
		or int(state.get("active_pages", -1)) != 0
		or int(state.get("quarantined_pages", -1)) != 0
		or int(
			state.get("physical_resident_page_count", -1)
		) != 0
		or int(
			state.get("physical_retiring_page_count", -1)
		) != 0
		or int(state.get("pending_upload_slice_count", -1)) != 0
		or int(state.get("pending_completion_proofs", -1)) != 0
		or int(state.get("pending_readiness", -1)) != 0
		or int(state.get("upload_binding_count", -1)) != 0
		or int(state.get("staging_committed_bytes", -1)) != 0
		or int(state.get("queued_publications", -1)) != 0
		or int(state.get("queued_retirements", -1)) != 0
		or int(
			state.get("test_held_completion_proofs", -1)
		) != 0
		or not bool(state.get("terminal_zero", false))
	):
		return _error("%s_not_baseline" % point, state)
	return {}

func _snapshot() -> Dictionary:
	if _runtime == null or not is_instance_valid(_runtime):
		return {}
	return _runtime.call(&"snapshot")

func _page_identity(point: String, iteration: int) -> String:
	return "gdspatial-runtime-cancel-%s-%03d" % [
		point,
		iteration
	]

func _page_upload(point: String, iteration: int) -> String:
	return "cancel-upload-%s-%03d" % [
		point,
		iteration
	]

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
			"[gdspatial-gaussian-cancellation] PASS ",
			JSON.stringify(outcome["result"])
		)
		get_tree().quit(0)

func _fail(reason: String, detail: Variant) -> void:
	push_error(
		"[gdspatial-gaussian-cancellation] FAIL %s %s" % [
			reason,
			JSON.stringify(detail)
		]
	)
	get_tree().quit(1)
