extends Node

const ITERATIONS := 100
const PAGE_BYTES := 240

var _runtime: Object
var _payload := PackedByteArray()
var _stage := "configure"
var _iteration := 0
var _frame_count := 0
var _render_step_pending := false
var _identity := ""
var _upload_id := ""
var _generation := 0
var _retirements := 0

func _ready() -> void:
	var values := PackedFloat32Array()
	values.resize(60)
	_payload = values.to_byte_array()
	if _payload.size() != PAGE_BYTES:
		_fail("payload_size", {"bytes": _payload.size()})

func _process(_delta: float) -> void:
	_frame_count += 1
	if _frame_count > 1800:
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
			if not Engine.has_singleton(
				&"GDSpatialGaussianRuntimeInternal"
			):
				return _error("native_runtime_missing")
			if _runtime == null:
				_runtime = Engine.get_singleton(
					&"GDSpatialGaussianRuntimeInternal"
				)
			var configured: Dictionary = _runtime.call(
				&"configure_reference_high",
				"GodotRenderingServer.main"
			)
			if not bool(configured.get("accepted", false)):
				return _error("configure", configured)
			var baseline := _baseline_error("configured", "running")
			if not baseline.is_empty():
				return baseline
			_identity = "gdspatial-runtime-lifecycle-%03d" % _iteration
			_upload_id = "lifecycle-upload-%03d" % _iteration
			_stage = "load"

		"load":
			var admitted := _admit(
				_identity,
				_iteration + 1,
				true
			)
			if admitted.has("reason"):
				return admitted
			_generation = int(admitted["generation"])
			var enqueued: Dictionary = _runtime.call(
				&"enqueue_upload",
				_upload_id,
				_identity,
				_generation,
				PAGE_BYTES
			)
			if not bool(enqueued.get("accepted", false)):
				return _error("enqueue_upload", enqueued)
			var submitted := _submit_upload()
			if submitted.has("reason"):
				return submitted
			var loading := _snapshot()
			if (
				String(loading.get("phase", "")) != "running"
				or int(loading.get("page_count", -1)) != 1
				or int(loading.get("active_pages", -1)) != 1
				or int(
					loading.get("physical_resident_page_count", -1)
				) != 1
				or int(loading.get("pending_readiness", -1)) != 1
				or int(loading.get("upload_binding_count", -1)) != 1
				or int(
					loading.get("pending_completion_proofs", -1)
				) != 1
				or int(loading.get("staging_committed_bytes", 0)) <= 0
			):
				return _error("load_not_pending", loading)
			_stage = "wait_ready"

		"wait_ready":
			var publications: Array = _runtime.call(
				&"poll_publications"
			)
			if publications.is_empty():
				return {}
			if publications.size() != 1:
				return _error("publication_count", publications)
			var publication: Dictionary = publications[0]
			if (
				String(publication.get("content_identity", ""))
					!= _identity
				or int(publication.get("owner_generation", 0))
					!= _generation
			):
				return _error("publication_identity", publication)
			var ready := _snapshot()
			if (
				String(ready.get("phase", "")) != "running"
				or int(ready.get("page_count", -1)) != 1
				or int(ready.get("active_pages", -1)) != 1
				or int(
					ready.get("physical_resident_page_count", -1)
				) != 1
				or int(ready.get("pending_readiness", -1)) != 0
				or int(ready.get("upload_binding_count", -1)) != 0
				or int(
					ready.get("pending_completion_proofs", -1)
				) != 0
				or int(ready.get("queued_publications", -1)) != 0
			):
				return _error("ready_invariants", ready)
			_stage = "start_shutdown"

		"start_shutdown":
			var live_shutdown: Dictionary = _runtime.call(
				&"begin_shutdown"
			)
			if (
				bool(live_shutdown.get("accepted", false))
				or String(live_shutdown.get("status", ""))
					!= "LIVE_PAGE_RETIREMENT_REQUIRED"
			):
				return _error(
					"live_page_shutdown_not_rejected",
					live_shutdown
				)
			var after_rejection := _snapshot()
			if (
				String(after_rejection.get("phase", "")) != "running"
				or bool(
					after_rejection.get("shutdown_requested", true)
				)
				or int(after_rejection.get("page_count", -1)) != 1
				or int(after_rejection.get("active_pages", -1)) != 1
			):
				return _error(
					"live_page_rejection_mutated_state",
					after_rejection
				)
			var retirement: Dictionary = _runtime.call(
				&"request_page_retirement",
				_identity,
				_generation,
				0,
				4
			)
			if not bool(retirement.get("accepted", false)):
				return _error(
					"request_page_retirement",
					retirement
				)
			var retiring := _snapshot()
			if (
				String(retiring.get("phase", "")) != "running"
				or int(retiring.get("page_count", -1)) != 0
				or int(retiring.get("active_pages", -1)) != 0
				or int(retiring.get("quarantined_pages", -1)) != 1
				or int(
					retiring.get("physical_resident_page_count", -1)
				) != 0
				or int(
					retiring.get("physical_retiring_page_count", -1)
				) != 1
				or int(
					retiring.get("pending_completion_proofs", -1)
				) != 1
			):
				return _error("retirement_not_pending", retiring)
			var shutdown: Dictionary = _runtime.call(
				&"begin_shutdown"
			)
			if not bool(shutdown.get("accepted", false)):
				return _error("begin_shutdown", shutdown)
			var draining := _snapshot()
			if (
				String(draining.get("phase", "")) != "draining"
				or not bool(
					draining.get("shutdown_requested", false)
				)
				or int(draining.get("page_count", -1)) != 0
				or int(draining.get("quarantined_pages", -1)) != 1
				or int(
					draining.get("physical_retiring_page_count", -1)
				) != 1
				or int(
					draining.get("pending_completion_proofs", -1)
				) != 1
			):
				return _error("shutdown_not_draining", draining)
			var rejected := _admit(
				"%s-rejected" % _identity,
				10000 + _iteration,
				false
			)
			if (
				bool(rejected.get("accepted", false))
				or String(rejected.get("status", ""))
					!= "SHUTTING_DOWN"
			):
				return _error(
					"shutdown_admission_not_rejected",
					rejected
				)
			var after_admission := _snapshot()
			if (
				int(after_admission.get("page_count", -1)) != 0
				or int(
					after_admission.get(
						"physical_resident_page_count",
						-1
					)
				) != 0
				or int(
					after_admission.get(
						"physical_retiring_page_count",
						-1
					)
				) != 1
				or int(
					after_admission.get(
						"pending_completion_proofs",
						-1
					)
				) != 1
			):
				return _error(
					"rejected_admission_mutated_state",
					after_admission
				)
			_stage = "wait_shutdown"

		"wait_shutdown":
			var publications: Array = _runtime.call(
				&"poll_publications"
			)
			if not publications.is_empty():
				return _error(
					"publication_during_shutdown",
					publications
				)
			var retirements: Array = _runtime.call(
				&"poll_retirements"
			)
			if retirements.is_empty():
				return {}
			if retirements.size() != 1:
				return _error("retirement_count", retirements)
			var retirement: Dictionary = retirements[0]
			if (
				String(retirement.get("content_identity", ""))
					!= _identity
				or int(retirement.get("generation", 0))
					!= _generation
			):
				return _error("retirement_identity", retirement)
			_retirements += 1
			var baseline := _baseline_error("shutdown", "destroyed")
			if not baseline.is_empty():
				return baseline
			var final := _snapshot()
			var completed_cycles := _iteration + 1
			if (
				int(
					final.get(
						"physical_attribute_upload_count",
						-1
					)
				) != completed_cycles
				or int(
					final.get(
						"physical_attribute_upload_bytes",
						-1
					)
				) != completed_cycles * PAGE_BYTES
				or int(final.get("completion_callbacks", -1))
					!= completed_cycles * 2
				or int(final.get("completion_watermark", -1)) != 2
				or int(final.get("rejected_completion_proofs", -1))
					!= 0
				or int(final.get("stale_completion_callbacks", -1))
					!= 0
			):
				return _error(
					"production_counter_mismatch",
					final
				)
			_iteration += 1
			if _iteration >= ITERATIONS:
				if _retirements != ITERATIONS:
					return _error(
						"retirement_total",
						{"retirements": _retirements}
					)
				_stage = "done"
				return {
					"result": {
						"cycles": _iteration,
						"retirements": _retirements,
						"final": final
					}
				}
			_stage = "configure"

	return {}

func _admit(
	content_identity: String,
	hash_seed: int,
	require_acceptance: bool
) -> Dictionary:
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
	if not require_acceptance:
		return admitted
	if not bool(admitted.get("accepted", false)):
		return _error("admit", admitted)
	var rid: RID = admitted.get("buffer_rid", RID())
	if (
		int(admitted.get("generation", 0)) <= 0
		or not rid.is_valid()
		or int(admitted.get("physical_bytes", 0)) != PAGE_BYTES
	):
		return _error("admit_shape", admitted)
	return admitted

func _submit_upload() -> Dictionary:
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
		String(slice.get("upload_id", "")) != _upload_id
		or int(slice.get("source_offset_bytes", -1)) != 0
		or int(slice.get("slice_bytes", 0)) != PAGE_BYTES
		or not bool(slice.get("final_slice", false))
	):
		return _error("upload_slice_shape", slice)
	var written: Dictionary = _runtime.call(
		&"write_upload_slice",
		_upload_id,
		submission_id,
		0,
		_payload
	)
	if not bool(written.get("accepted", false)):
		return _error("write_upload_slice", written)
	var readiness: Dictionary = _runtime.call(
		&"record_readiness",
		_upload_id,
		_generation,
		1,
		submission_id
	)
	if not bool(readiness.get("accepted", false)):
		return _error("record_readiness", readiness)
	var proof: Dictionary = _runtime.call(
		&"submit_completion_proof",
		_identity,
		_generation,
		submission_id,
		0,
		4
	)
	if not bool(proof.get("accepted", false)):
		return _error("submit_completion_proof", proof)
	return {"submission_id": submission_id}

func _baseline_error(point: String, expected_phase: String) -> Dictionary:
	var state := _snapshot()
	if (
		String(state.get("phase", "")) != expected_phase
		or int(state.get("page_count", -1)) != 0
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
		or bool(state.get("shutdown_requested", true))
		or int(state.get("total_free_bytes", -1))
			!= int(state.get("resident_capacity_bytes", -2))
		or int(state.get("largest_free_block_bytes", -1))
			!= int(state.get("resident_capacity_bytes", -2))
		or int(state.get("free_block_count", -1)) != 1
		or not bool(state.get("terminal_zero", false))
	):
		return _error("%s_not_baseline" % point, state)
	return {}

func _snapshot() -> Dictionary:
	if _runtime == null or not is_instance_valid(_runtime):
		return {}
	return _runtime.call(&"snapshot")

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
			"[gdspatial-gaussian-lifecycle] PASS ",
			JSON.stringify(outcome["result"])
		)
		get_tree().quit(0)

func _fail(reason: String, detail: Variant) -> void:
	push_error(
		"[gdspatial-gaussian-lifecycle] FAIL %s %s" % [
			reason,
			JSON.stringify(detail)
		]
	)
	get_tree().quit(1)
