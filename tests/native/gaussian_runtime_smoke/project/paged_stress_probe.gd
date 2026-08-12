extends Node3D

# Task 6.1: long-running fixed camera/view stress trace.
#
# Repeated page churn, concurrent transitions and delayed completions against
# one real RenderingDevice under the validation layer. The acceptance criteria
# are all "zero" or "not growing", so the probe samples the native counters on a
# fixed cadence and reports the whole series rather than a final value: a leak
# that is flat at the end but grew in the middle must still fail.
#
# Duration is a user argument so the same scene serves the short self-check and
# the full 30-minute matrix row.

const WorldRegistryScript := preload("res://addons/gdgs/runtime/render/gaussian_world_registry.gd")
const PagedCacheScript := preload("res://addons/gdgs/runtime/render/gaussian_paged_gpu_state_cache.gd")
const PagedRendererScript := preload("res://addons/gdgs/runtime/render/gaussian_paged_renderer.gd")
const GaussianResourceScript := preload("res://addons/gdgs/runtime/resources/gaussian_resource.gd")
const GaussianSourceDecoder := preload("res://addons/gdgs/importers/gaussian_source_decoder.gd")
const GaussianResourceBuilder := preload("res://addons/gdgs/importers/builders/gaussian_resource_builder.gd")

const MARKER := "[gdspatial-gaussian-stress] PASS "
const RUNTIME_SINGLETON := &"GDSpatialGaussianRuntimeInternal"

const VIEW_ID := "dg5b-stress-view"
const VIEW_GENERATION := 1
const TEXTURE_SIZE := Vector2i(64, 64)
# Page A has 50,952 real splats.  The old generated-only value was too small
# to let that digest-bound source exercise the paged stream without turning
# the acceptance trace into an intentional overflow fixture.
const WORKSPACE_BUDGET_BYTES := 16 * 1024 * 1024
const POINTS_PER_PAGE := 24

# Rotating working set: each cycle selects a different subset, so pages are
# admitted and retired continuously instead of settling.
const TOTAL_OWNERS := 6
const SELECTED_PER_CYCLE := 3

const DEFAULT_DURATION_SECONDS := 60.0
const WARMUP_SECONDS := 10.0
const SAMPLE_INTERVAL_SECONDS := 2.0
const RETIREMENT_DELAY_FRAMES := 2
const CONCURRENT_TRANSITION_ID := \
	"dg5b-stress-world-b-view-b-tileset-b"
# Teardown drains asynchronous retirements, so it needs headroom past the
# measured duration; beyond this the run is stalled, not slow.
const GUARD_MARGIN_SECONDS := 90.0

var duration_seconds := DEFAULT_DURATION_SECONDS
var row_label := "unlabelled"
var page_a_path := ""

class ReferenceNode:
	extends Node3D

	var gaussian: Resource
	var source_kind := "tileset"
	var owner_identity := ""
	var selected := false
	var selection_generation := 1

	func get_active_gaussian() -> Resource:
		return gaussian

	func get_gaussian_reference_source() -> String:
		return source_kind

	func get_gaussian_owner_identity() -> String:
		return owner_identity

	func is_gaussian_selected_for_view(_view_identity: String) -> bool:
		return selected

	func get_gaussian_selection_generation(
		_view_identity: String
	) -> int:
		return selection_generation

var _registry = WorldRegistryScript.new()
var _cache = PagedCacheScript.new()
var _renderer = PagedRendererScript.new()
var _references: Array[ReferenceNode] = []
var _projection := Projection.create_perspective(60.0, 1.0, 0.1, 100.0)

var _stage := "warmup"
var _render_step_pending := false
var _started_usec := 0
var _last_sample_usec := 0
var _selection_generation := 1
var _cycle_count := 0
var _retirement_delay_configured := false
var _teardown_transition_drain_steps := 0
var _teardown_held_proof_observed := false
var _delayed_retirement_proof_observed := false
var _concurrent_transition_active := false
var _concurrent_transition_cycle_start := -1
var _concurrent_transition_overlap_observations := 0
var _concurrent_transition_reservation: Dictionary = {}
var _concurrent_transition_release: Dictionary = {}
var _last_render_result: Dictionary = {}
var _completion_lag_frames_max := 0
var _completion_lag_observations := 0
var _transition_category_peak: Dictionary = {}

var _samples: Array[Dictionary] = []
# Per-frame timings collected every frame, not every sample, so the
# percentiles describe the trace rather than the sampling cadence.
var _cpu_frame_msec: Array[float] = []
var _render_cpu_msec: Array[float] = []
var _render_gpu_msec: Array[float] = []
var _fixture_digests: Array[Dictionary] = []
# offset -> {generation, retired_at_cycle}. Reusing an offset while its previous
# occupant has not completed retirement is the "early offset reuse" failure.
var _offset_occupancy: Dictionary = {}
var _early_offset_reuse := 0
var _cap_exceedance_count := 0
var _violations: Array[Dictionary] = []
# Peak concurrent residency per page-size class, so the report can show which
# declared classes the trace actually exercised. A class that stays absent is
# a coverage fact worth reading, not an empty cell.
var _page_class_counts_seen := {}
var _terminal_requested := false

func _ready() -> void:
	for argument: String in OS.get_cmdline_user_args():
		if argument.begins_with("--duration="):
			duration_seconds = float(
				argument.substr("--duration=".length())
			)
		elif argument.begins_with("--row="):
			row_label = argument.substr("--row=".length())
		elif argument.begins_with("--page-a="):
			page_a_path = argument.substr("--page-a=".length())
	var harness_error := _validate_acceptance_helpers()
	if not harness_error.is_empty():
		_fail("acceptance_harness_self_check_failed", harness_error)
		return
	if _cache.set_workspace_budget_bytes(WORKSPACE_BUDGET_BYTES) != OK:
		_fail("workspace_budget_rejected", {})
		return
	var page_a_resource: Resource
	if not page_a_path.is_empty():
		var page_a_result := _load_page_a(page_a_path)
		if not page_a_result.get("ok", false):
			_fail(
				String(page_a_result.get("reason", "page_a_load_failed")),
				page_a_result
			)
			return
		page_a_resource = page_a_result["resource"]
	for index in TOTAL_OWNERS:
		_add_reference(
			"stress-owner-%d" % index,
			Vector3(
				float(index % 3) * 0.5 - 0.5,
				float(index / 3) * 0.4,
				-3.0 - float(index) * 0.35
			),
			Vector3(
				0.3 + float(index) * 0.1,
				0.9 - float(index) * 0.1,
				0.4
			),
			page_a_resource if index == 0 else null
		)
	# Render CPU/GPU timings are not recorded unless measurement is explicitly
	# enabled for the viewport; without this the percentiles come back as a
	# uniform 0.0, which would look like clean evidence rather than no evidence.
	var viewport := get_viewport()
	if viewport != null:
		var rid := viewport.get_viewport_rid()
		if rid.is_valid():
			RenderingServer.viewport_set_measure_render_time(rid, true)
	_started_usec = Time.get_ticks_usec()
	_last_sample_usec = _started_usec

func _process(_delta: float) -> void:
	if _terminal_requested:
		return
	# Hard wall-clock guard. Without it a stalled teardown runs forever and the
	# failure shows up as a harness timeout with no diagnostics at all.
	if _elapsed_seconds() > duration_seconds + GUARD_MARGIN_SECONDS:
		_fail("wall_clock_guard", {
			"stage": _stage,
			"elapsed_seconds": _elapsed_seconds(),
			"duration_seconds": duration_seconds,
			"cycles": _cycle_count,
			"residency": _cache.get_residency_snapshot()
		})
		return
	if _render_step_pending:
		return
	_render_step_pending = true
	RenderingServer.call_on_render_thread(_render_step)

func _render_step() -> void:
	var outcome := _advance_on_render_thread()
	call_deferred(&"_consume_render_step", outcome)

func _elapsed_seconds() -> float:
	return float(Time.get_ticks_usec() - _started_usec) / 1_000_000.0

func _advance_on_render_thread() -> Dictionary:
	match _stage:
		"warmup", "measure":
			return _advance_stress()
		"teardown":
			return _advance_teardown()
		"await_terminal":
			return _advance_await_terminal()
	return {}

func _native() -> Object:
	if not Engine.has_singleton(RUNTIME_SINGLETON):
		return null
	return Engine.get_singleton(RUNTIME_SINGLETON)

func _observe_delayed_retirement_proof(
	pumped: Dictionary
) -> void:
	_delayed_retirement_proof_observed = (
		_delayed_retirement_proof_observed
		or int(pumped.get("held_count", 0)) > 0
		or int(pumped.get("completed_count", 0)) > 0
	)

func _advance_stress() -> Dictionary:
	var elapsed := _elapsed_seconds()
	if _stage == "warmup" and elapsed >= WARMUP_SECONDS:
		_stage = "measure"
	if elapsed >= duration_seconds:
		# Enter teardown at a real post-switch boundary so every run exercises
		# the delayed-retirement drain path deterministically.
		var transition: Dictionary = _cache.get_transition_snapshot()
		var current: Dictionary = transition.get("current", {})
		if (
			bool(transition.get("active", false))
			and String(current.get("stage", "")) == "post_switch"
		):
			_stage = "teardown"
			return {}

	# Delayed completions: configure once the runtime exists, so retirement
	# genuinely lags behind the switch for the whole trace.
	if not _retirement_delay_configured:
		var native: Object = _native()
		if native != null and native.has_method(
			"configure_retirement_completion_delay_for_test"
		):
			var configured: Dictionary = native.call(
				&"configure_retirement_completion_delay_for_test",
				RETIREMENT_DELAY_FRAMES
			)
			if bool(configured.get("accepted", false)):
				_retirement_delay_configured = true

	_collect_frame_timings()
	_rotate_selection()
	_last_render_result = _renderer.render_for_compositor(
		_cache,
		_registry,
		TEXTURE_SIZE,
		Transform3D.IDENTITY,
		_projection,
		Vector3.ZERO,
		VIEW_ID,
		VIEW_GENERATION,
		0.5
	)
	_cache.poll_native_runtime()
	var native_runtime: Object = _native()
	var concurrent_error := _ensure_concurrent_transition(native_runtime)
	if not concurrent_error.is_empty():
		return concurrent_error
	_observe_concurrent_transition(native_runtime)
	if native_runtime != null and native_runtime.has_method(
		"pump_completion_delay_for_test"
	):
		var pumped: Dictionary = native_runtime.call(
			&"pump_completion_delay_for_test"
		)
		_observe_delayed_retirement_proof(pumped)

	var now := Time.get_ticks_usec()
	if (
		float(now - _last_sample_usec) / 1_000_000.0
		>= SAMPLE_INTERVAL_SECONDS
	):
		_last_sample_usec = now
		var sample_error := _sample(elapsed)
		if not sample_error.is_empty():
			return sample_error
	return {}

func _concurrent_transition_measurement() -> Dictionary:
	return {
		"retained_active_page": {
			"identity": "%s.outgoing-pages" % CONCURRENT_TRANSITION_ID,
			"bytes": 65_536
		},
		"other_non_transition_resident_pages": [],
		"outgoing_per_view_workspace": {
			"identity": "%s.outgoing-view" % CONCURRENT_TRANSITION_ID,
			"bytes": 32_768
		},
		"existing_per_view_workspaces": [],
		"replacement_per_view_workspaces": [{
			"identity": "%s.replacement-view" % CONCURRENT_TRANSITION_ID,
			"bytes": 32_768
		}],
		"incoming_replacement_page": {
			"identity": "%s.incoming-pages" % CONCURRENT_TRANSITION_ID,
			"bytes": 65_536
		},
		"incoming_replacement_aligned_bytes": 65_536,
		"upload_staging": {
			"identity": "%s.upload-staging" % CONCURRENT_TRANSITION_ID,
			"bytes": 16_384
		},
		"incremental_per_view_transition_workspaces": [],
		"transition_metadata": {
			"identity": "%s.metadata" % CONCURRENT_TRANSITION_ID,
			"bytes": 1_024
		},
		"category_membership": {
			"world": "dg5b-stress-world-b",
			"view": "dg5b-stress-view-b",
			"tileset": "dg5b-stress-tileset-b"
		}
	}

func _ensure_concurrent_transition(native_runtime: Object) -> Dictionary:
	if _concurrent_transition_active or native_runtime == null:
		return {}
	if not native_runtime.has_method("reserve_transition_budget"):
		return _error("concurrent_transition_api_missing", {})
	var reserved: Dictionary = native_runtime.call(
		&"reserve_transition_budget",
		CONCURRENT_TRANSITION_ID,
		_concurrent_transition_measurement()
	)
	var status := String(reserved.get("status", ""))
	# The cache configures the device on its first render. Until then there is
	# no runtime against which a second transition can be admitted.
	if status == "NOT_CONFIGURED":
		return {}
	if not bool(reserved.get("accepted", false)):
		return _error("concurrent_transition_reservation_failed", reserved)
	_concurrent_transition_active = true
	_concurrent_transition_cycle_start = _cycle_count
	_concurrent_transition_reservation = reserved.duplicate(true)
	return {}

func _observe_concurrent_transition(native_runtime: Object) -> void:
	if native_runtime == null:
		return
	var snapshot: Dictionary = native_runtime.call(&"snapshot")
	_observe_completion_lag(snapshot)
	if (
		_concurrent_transition_active
		and int(snapshot.get("active_transition_count", 0)) >= 2
	):
		_concurrent_transition_overlap_observations += 1

func _observe_completion_lag(native_snapshot: Dictionary) -> void:
	for entry_value: Variant in (
		native_snapshot.get("test_held_completion_entries", []) as Array
	):
		var entry: Dictionary = entry_value
		var callback_frame := int(entry.get("callback_frame", -1))
		var release_after_frame := int(
			entry.get("release_after_frame", -1)
		)
		if callback_frame < 0 or release_after_frame < callback_frame:
			continue
		_completion_lag_frames_max = maxi(
			_completion_lag_frames_max,
			release_after_frame - callback_frame
		)
		_completion_lag_observations += 1

func _release_concurrent_transition(native_runtime: Object) -> Dictionary:
	if not _concurrent_transition_active:
		return {}
	if native_runtime == null:
		return _error("concurrent_transition_runtime_missing", {})
	var released: Dictionary = native_runtime.call(
		&"cancel_transition_budget",
		CONCURRENT_TRANSITION_ID
	)
	if not bool(released.get("accepted", false)):
		return _error("concurrent_transition_release_failed", released)
	_concurrent_transition_release = released.duplicate(true)
	_concurrent_transition_active = false
	return {}

# Timings are only meaningful once the warm-up window has passed, so they are
# collected in the measured phase alone.
func _collect_frame_timings() -> void:
	if _stage != "measure":
		return
	_cpu_frame_msec.push_back(
		float(Performance.get_monitor(Performance.TIME_PROCESS)) * 1000.0
	)
	var viewport := get_viewport()
	if viewport == null:
		return
	var rid := viewport.get_viewport_rid()
	if not rid.is_valid():
		return
	_render_cpu_msec.push_back(
		RenderingServer.viewport_get_measured_render_time_cpu(rid)
	)
	_render_gpu_msec.push_back(
		RenderingServer.viewport_get_measured_render_time_gpu(rid)
	)

func _percentiles(values: Array[float]) -> Dictionary:
	if values.is_empty():
		return {
			"samples": 0,
			"p50_msec": -1.0,
			"p95_msec": -1.0,
			"p99_msec": -1.0,
			"max_msec": -1.0
		}
	var sorted := values.duplicate()
	sorted.sort()
	var pick := func(fraction: float) -> float:
		var index := int(floor(fraction * float(sorted.size() - 1)))
		return snappedf(sorted[clampi(index, 0, sorted.size() - 1)], 0.001)
	return {
		"samples": sorted.size(),
		"p50_msec": pick.call(0.50),
		"p95_msec": pick.call(0.95),
		"p99_msec": pick.call(0.99),
		"max_msec": snappedf(sorted[sorted.size() - 1], 0.001)
	}

func _has_monotonic_growth(
	records: Array[Dictionary],
	field: String
) -> bool:
	if records.size() < 2:
		return false
	var increases := 0
	for index in range(1, records.size()):
		var previous := int(records[index - 1].get(field, -1))
		var current := int(records[index].get(field, -1))
		if previous < 0 or current < 0 or current < previous:
			return false
		if current > previous:
			increases += 1
	# A single last-sample increase may be one normal page in flight. Two
	# independent rising edges establish the sustained stepwise shape that the
	# 30-minute gate is intended to reject.
	return increases >= 2

func _validate_acceptance_helpers() -> Dictionary:
	var stepwise: Array[Dictionary] = [
		{"value": 1},
		{"value": 1},
		{"value": 2},
		{"value": 2},
		{"value": 3}
	]
	var churn: Array[Dictionary] = [
		{"value": 1},
		{"value": 2},
		{"value": 1}
	]
	var constant: Array[Dictionary] = [
		{"value": 2},
		{"value": 2},
		{"value": 2}
	]
	if not _has_monotonic_growth(stepwise, "value"):
		return {"case": "stepwise_growth_was_not_detected"}
	if _has_monotonic_growth(churn, "value"):
		return {"case": "normal_churn_was_reported_as_growth"}
	if _has_monotonic_growth(constant, "value"):
		return {"case": "constant_series_was_reported_as_growth"}
	return {}

func _edition_composition_snapshot() -> Dictionary:
	if not ClassDB.class_exists("EditionSkeletonProbe"):
		return {}
	var probe: Object = ClassDB.instantiate("EditionSkeletonProbe")
	if probe == null or not probe.has_method("get_contract_snapshot"):
		return {}
	var snapshot := (
		probe.call(&"get_contract_snapshot") as Dictionary
	).duplicate(true)
	return snapshot

func _record_cap_check(
	failures: Array[Dictionary],
	name: String,
	observed: int,
	limit: int
) -> void:
	if observed < 0 or limit < 0 or observed > limit:
		failures.push_back({
			"name": name,
			"observed": observed,
			"limit": limit
		})

func _sample_cap_exceedances(sample: Dictionary) -> Array[Dictionary]:
	var failures: Array[Dictionary] = []
	_record_cap_check(
		failures,
		"resident_bytes",
		int(sample.get("resident_class_capacity_bytes", -1)),
		int(sample.get("configured_resident_bytes", -1))
	)
	_record_cap_check(
		failures,
		"staging_bytes",
		int(sample.get("staging_committed_bytes", -1)),
		int(sample.get("configured_staging_bytes", -1))
	)
	_record_cap_check(
		failures,
		"upload_bytes_per_frame",
		int(sample.get("upload_peak_frame_submitted_bytes", -1)),
		int(sample.get("configured_upload_bytes_per_frame", -1))
	)
	_record_cap_check(
		failures,
		"quarantined_bytes",
		int(sample.get("quarantined_bytes", -1)),
		int(sample.get("configured_quarantined_bytes", -1))
	)
	_record_cap_check(
		failures,
		"pending_completion_proofs",
		int(sample.get("pending_completion_proofs", -1)),
		int(sample.get("configured_maximum_pending_uploads", -1))
	)

	var view_workspace := sample.get("view_workspace", {}) as Dictionary
	var view_caps := view_workspace.get("configured_caps", {}) as Dictionary
	_record_cap_check(
		failures,
		"view_workspace_bytes",
		int(view_workspace.get("accounted_workspace_bytes", -1)),
		int(view_caps.get("sort_workspace_bytes_per_view", -1))
	)
	var pair_cap := int(view_caps.get("overlap_pairs_per_view", -1))
	var pair_counters := sample.get("pair_counters", {}) as Dictionary
	for pair_field: String in [
		"requested_pairs",
		"admitted_pairs",
		"emitted_pairs",
		"pair_capacity"
	]:
		_record_cap_check(
			failures,
			"pair_%s" % pair_field,
			int(pair_counters.get(pair_field, -1)),
			pair_cap
		)

	var total_budget := int(
		sample.get("configured_total_device_budget_bytes", -1)
	)
	var reserve_limit := int(
		sample.get("configured_transition_reserve_limit_bytes", -1)
	)
	var transition := (
		sample.get("selected_transition_categories", {}) as Dictionary
	)
	_record_cap_check(
		failures,
		"selected_transition_device_peak",
		int(transition.get("required_peak", -1)),
		total_budget
	)
	_record_cap_check(
		failures,
		"selected_transition_reserve",
		int(transition.get("transition_delta", -1)),
		reserve_limit
	)
	for aggregate_field: String in [
		"device_transition_aggregate",
		"device_transition_aggregate_peak"
	]:
		var aggregate := sample.get(aggregate_field, {}) as Dictionary
		_record_cap_check(
			failures,
			"%s.device_peak_bytes" % aggregate_field,
			int(aggregate.get("device_peak_bytes", -1)),
			total_budget
		)
		_record_cap_check(
			failures,
			"%s.transition_reserve_bytes" % aggregate_field,
			int(aggregate.get("transition_reserve_bytes", -1)),
			reserve_limit
		)

	_record_cap_check(
		failures,
		"external_fragmentation_ratio_scaled",
		int(sample.get("external_fragmentation_ratio_scaled", -1)),
		int(sample.get("external_fragmentation_ratio_limit_scaled", -1))
	)
	var maximum_page := int(
		sample.get("configured_maximum_page_bytes", -1)
	)
	var configured_classes := (
		sample.get("configured_page_size_classes_bytes", []) as Array
	)
	for class_key: Variant in (
		sample.get("resident_bytes_by_class_bytes", {}) as Dictionary
	).keys():
		var class_bytes := int(class_key)
		if (
			class_bytes <= 0
			or class_bytes > maximum_page
			or not configured_classes.has(class_bytes)
		):
			failures.push_back({
				"name": "resident_page_class",
				"observed": class_bytes,
				"limit": maximum_page
			})
	return failures

func _rotate_selection() -> void:
	if _cache.get_transition_snapshot().get("active", false):
		return
	_cycle_count += 1
	_selection_generation += 1
	var base := _cycle_count % TOTAL_OWNERS
	for index in _references.size():
		var chosen := false
		for offset in SELECTED_PER_CYCLE:
			if index == (base + offset) % TOTAL_OWNERS:
				chosen = true
		_references[index].selected = chosen
		_references[index].selection_generation = _selection_generation
	static_cast_ignore(
		_registry.mark_selection_dirty(_references[0])
	)

func _sample(elapsed: float) -> Dictionary:
	var residency: Dictionary = _cache.get_residency_snapshot()
	var native: Dictionary = residency.get("native_snapshot", {})
	var view_diagnostics := _view_diagnostics(residency)
	var transition_categories := _selected_transition_categories(
		residency
	)
	_update_transition_category_peak(transition_categories)

	# Early offset reuse is checked *within* one snapshot, not across samples.
	# Comparing consecutive samples cannot prove it: dozens of churn cycles pass
	# between them, so a legitimately released-and-reused offset looks identical
	# to a violation. The observable invariant is that an offset must not appear
	# in the live page table under one generation while a *different* generation
	# still occupies it in the retiring set.
	var quarantined := int(native.get("quarantined_pages", 0))
	var retiring_by_offset: Dictionary = {}
	for retiring_value: Variant in (
		residency.get("retiring_pages", []) as Array
	):
		var retiring: Dictionary = retiring_value
		retiring_by_offset[
			int(retiring.get("virtual_offset_bytes", -1))
		] = int(retiring.get("generation", -1))
	# Task 6.2 asks for category counters. The page-size classes are the
	# categories the frozen budget declares, so residency is histogrammed by
	# class_bytes rather than reported only as a total - a total cannot show
	# that a class was never exercised.
	var class_counts := {}
	var class_bytes_total := {}
	for entry_value: Variant in (native.get("page_table", []) as Array):
		var entry: Dictionary = entry_value
		var offset := int(entry.get("virtual_offset_bytes", -1))
		var generation := int(entry.get("generation", -1))
		var page_class := int(entry.get("class_bytes", 0))
		if page_class > 0:
			class_counts[page_class] = int(class_counts.get(page_class, 0)) + 1
			class_bytes_total[page_class] = (
				int(class_bytes_total.get(page_class, 0)) + page_class
			)
			_page_class_counts_seen[page_class] = max(
				int(_page_class_counts_seen.get(page_class, 0)),
				int(class_counts[page_class])
			)
		if (
			retiring_by_offset.has(offset)
			and int(retiring_by_offset[offset]) != generation
		):
			_early_offset_reuse += 1
			_violations.push_back({
				"kind": "early_offset_reuse",
				"elapsed": elapsed,
				"offset": offset,
				"retiring_generation": int(retiring_by_offset[offset]),
				"live_generation": generation
			})

	var sample := {
		"frame_id": Engine.get_frames_drawn(),
		"elapsed_seconds": snappedf(elapsed, 0.01),
		"phase": _stage,
		"cycles": _cycle_count,
		"view_identity": VIEW_ID,
		"view_generation": VIEW_GENERATION,
		"selection_generation": int(
			view_diagnostics.get("selection_generation", -1)
		),
		"page_count": int(residency.get("page_count", -1)),
		"resident_attribute_bytes": int(
			native.get("physical_resident_bytes", -1)
		),
		"resident_class_capacity_bytes": int(
			native.get("active_bytes", -1)
		),
		# This backend binds immutable per-page buffers directly through
		# descriptor sets. It has no materialized GPU page-table buffer, so
		# the byte count is explicitly zero rather than absent.
		"page_table_bytes": 0,
		"page_table_storage":
			"borrowed_page_buffers_via_descriptor_sets",
		"page_table_entry_count": int(
			(native.get("page_table", []) as Array).size()
		),
		"resident_page_count_by_class_bytes": class_counts.duplicate(),
		"resident_bytes_by_class_bytes": class_bytes_total.duplicate(),
		"physical_resident_page_count": int(
			native.get("physical_resident_page_count", -1)
		),
		# allocation_count is cumulative, so it grows by design and says nothing
		# about leaks. The criterion is about *live* pages and RIDs, which is
		# resident plus retiring: each of those still owns a buffer RID.
		"cumulative_allocation_count": int(
			native.get("allocation_count", -1)
		),
		"live_rid_count": (
			int(native.get("physical_resident_page_count", 0))
			+ int(native.get("physical_retiring_page_count", 0))
		),
		"physical_retiring_page_count": int(
			native.get("physical_retiring_page_count", -1)
		),
		"quarantined_pages": quarantined,
		"pending_completion_proofs": int(
			native.get("pending_completion_proofs", -1)
		),
		"completion_watermark": int(
			native.get("completion_watermark", -1)
		),
		"completion_lag": {
			"configured_frames": RETIREMENT_DELAY_FRAMES,
			"observed_max_frames": _completion_lag_frames_max,
			"observations": _completion_lag_observations
		},
		"stale_completion_callbacks": int(
			native.get("stale_completion_callbacks", -1)
		),
		"rejected_completion_proofs": int(
			native.get("rejected_completion_proofs", -1)
		),
		"budget_rejection_count": int(
			native.get("budget_rejection_count", -1)
		),
		"fragmented_rejection_count": int(
			native.get("fragmented_rejection_count", -1)
		),
		"fragmentation_threshold_breach_count": int(
			native.get("fragmentation_threshold_breach_count", -1)
		),
		"external_fragmentation_ratio_scaled": int(
			native.get("external_fragmentation_ratio_scaled", -1)
		),
		"largest_free_block_bytes": int(
			native.get("largest_free_block_bytes", -1)
		),
		"total_free_bytes": int(native.get("total_free_bytes", -1)),
		"free_block_count": int(native.get("free_block_count", -1)),
		"resident_capacity_bytes": int(
			native.get("resident_capacity_bytes", -1)
		),
		"active_bytes": int(native.get("active_bytes", -1)),
		"quarantined_bytes": int(native.get("quarantined_bytes", -1)),
		"staging_committed_bytes": int(
			native.get("staging_committed_bytes", -1)
		),
		"upload_bytes_per_frame_cap": int(
			native.get("upload_bytes_per_frame", -1)
		),
		"upload_last_frame_submitted_bytes": int(
			native.get("upload_last_frame_submitted_bytes", -1)
		),
		"upload_peak_frame_submitted_bytes": int(
			native.get("upload_peak_frame_submitted_bytes", -1)
		),
		"upload_frames_submitted": int(
			native.get("upload_frames_submitted", -1)
		),
		"view_workspace": view_diagnostics,
		"pair_counters": (
			view_diagnostics.get("pair_counters", {}) as Dictionary
		).duplicate(true),
		"selected_transition_categories":
			transition_categories.duplicate(true),
		"configured_total_device_budget_bytes": int(
			native.get("configured_total_device_budget_bytes", -1)
		),
		"configured_resident_bytes": int(
			native.get("configured_resident_bytes", -1)
		),
		"configured_staging_bytes": int(
			native.get("configured_staging_bytes", -1)
		),
		"configured_upload_bytes_per_frame": int(
			native.get("configured_upload_bytes_per_frame", -1)
		),
		"configured_quarantined_bytes": int(
			native.get("configured_quarantined_bytes", -1)
		),
		"configured_maximum_page_bytes": int(
			native.get("configured_maximum_page_bytes", -1)
		),
		"configured_maximum_pending_uploads": int(
			native.get("configured_maximum_pending_uploads", -1)
		),
		"configured_incremental_transition_workspace_bytes_per_view":
			int(
				native.get(
					"configured_incremental_transition_workspace_bytes_per_view",
					-1
				)
			),
		"configured_page_size_classes_bytes": (
			native.get(
				"configured_page_size_classes_bytes",
				[]
			) as Array
		).duplicate(),
		"configured_transition_reserve_limit_bytes": int(
			native.get(
				"configured_transition_reserve_limit_bytes",
				-1
			)
		),
		"transition_reserve_used_bytes": int(
			(
				native.get(
					"device_transition_aggregate",
					{}
				) as Dictionary
			).get("transition_reserve_bytes", -1)
		),
		"transition_reserve_peak_bytes": int(
			(
				native.get(
					"device_transition_aggregate_peak",
					{}
				) as Dictionary
			).get("transition_reserve_bytes", -1)
		),
		# One-byte reconciliation: active + quarantined + free must equal the
		# resident capacity exactly, with no slack anywhere.
		"reconciles_to_capacity": (
			int(native.get("active_bytes", -1))
			+ int(native.get("quarantined_bytes", -1))
			+ int(native.get("total_free_bytes", -1))
			== int(native.get("resident_capacity_bytes", -2))
		),
		"external_fragmentation_ratio_limit_scaled": int(
			native.get("external_fragmentation_ratio_limit_scaled", -1)
		),
		"device_transition_aggregate": (
			native.get("device_transition_aggregate", {}) as Dictionary
		).duplicate(true),
		# The instantaneous aggregate above reads zero in practically every
		# sample, because a transition lives far less than the two-second
		# sampling interval. The runtime's own high-water mark is what makes
		# the concurrent-transition numbers mean anything over a long trace.
		"device_transition_aggregate_peak": (
			native.get("device_transition_aggregate_peak", {}) as Dictionary
		).duplicate(true),
		"active_transition_count": int(
			native.get("active_transition_count", -1)
		),
		"device_fatal": bool(native.get("device_fatal", false)),
		"transition_admission_count": int(
			native.get("transition_admission_count", -1)
		),
		"transition_budget_rejection_count": int(
			native.get("transition_budget_rejection_count", -1)
		)
	}
	_samples.push_back(sample)
	var cap_exceedances := _sample_cap_exceedances(sample)
	if not cap_exceedances.is_empty():
		_cap_exceedance_count += cap_exceedances.size()
		_violations.push_back({
			"kind": "configured_cap_exceeded",
			"elapsed": elapsed,
			"failures": cap_exceedances
		})
		return _error("configured_cap_exceeded", cap_exceedances)
	if bool(sample["device_fatal"]):
		return _error("device_fatal_during_stress", sample)
	return {}

func _view_diagnostics(residency: Dictionary) -> Dictionary:
	var state = _cache.get_committed_view_state(VIEW_ID)
	if state == null:
		return {}
	var stream: Dictionary = _cache.collect_stream(state, 0)
	var accounting: Dictionary = state.workspace_accounting
	var layout: Dictionary = state.workspace_layout
	return {
		"view_identity": state.view_identity,
		"view_generation": int(state.view_generation),
		"selection_generation": int(state.selection_generation),
		"registry_revision": int(state.registry_revision),
		"active_reference_count": state.active_references.size(),
		"accounted_workspace_bytes": int(
			state.accounted_workspace_bytes
		),
		"workspace_layout_bytes": int(
			accounting.get("layout_bytes", -1)
		),
		"render_target_bytes": int(
			accounting.get("render_target_bytes", -1)
		),
		"render_target_format": String(
			accounting.get("render_target_format", "")
		),
		"storage_buffer_range_bytes": int(
			accounting.get("storage_buffer_range_bytes", -1)
		),
		"workspace_allocations": (
			layout.get("allocations", {}) as Dictionary
		).duplicate(true),
		"pair_counters": {
			"requested_pairs": int(
				stream.get("requested_pairs", -1)
			),
			"admitted_pairs": int(
				stream.get("admitted_pairs", -1)
			),
			"emitted_pairs": int(
				stream.get("emitted_pairs", -1)
			),
			"rejected_pairs": int(
				stream.get("dropped_pairs", -1)
			),
			"pair_capacity": int(
				stream.get("pair_capacity", -1)
			),
			"flags": int(stream.get("flags", -1))
		},
		"latest_render_admission": (
			_last_render_result.get("admission", {}) as Dictionary
		).duplicate(true),
		"configured_caps": (
			residency.get("configured_view_limits", {}) as Dictionary
		).duplicate(true)
	}

func _selected_transition_categories(
	residency: Dictionary
) -> Dictionary:
	var transition: Dictionary = residency.get("transition", {})
	var record: Dictionary
	if bool(transition.get("active", false)):
		record = transition.get("current", {})
	else:
		record = transition.get("last", {})
	if record.is_empty():
		return {}
	var stage_name := String(record.get("stage", ""))
	var plan_stage_name := stage_name
	if stage_name == "reserved":
		plan_stage_name = "baseline"
	var reservation: Dictionary = record.get("reservation", {})
	var stage: Dictionary = reservation.get(plan_stage_name, {})
	if stage.is_empty():
		return {}
	var result := stage.duplicate(true)
	result["transition_identity"] = String(
		record.get("identity", "")
	)
	result["selected_set_stage"] = stage_name
	result["plan_stage"] = plan_stage_name
	return result

func _update_transition_category_peak(categories: Dictionary) -> void:
	for field: String in [
		"retained_active_pages",
		"other_non_transition_resident_pages",
		"existing_per_view_workspace",
		"incoming_replacement_pages",
		"upload_staging_peak",
		"pending_retirement_bytes",
		"incremental_per_view_transition_workspace",
		"transition_alignment_and_metadata",
		"steady_committed",
		"transition_delta",
		"required_peak",
		"world_bytes",
		"view_bytes"
	]:
		if not categories.has(field):
			continue
		_transition_category_peak[field] = maxi(
			int(_transition_category_peak.get(field, 0)),
			int(categories[field])
		)
	if not categories.is_empty():
		_transition_category_peak["mutually_exclusive"] = bool(
			categories.get("mutually_exclusive", false)
		)

func _advance_teardown() -> Dictionary:
	var native: Object = _native()
	var pump := func() -> Dictionary:
		var pumped: Dictionary = {}
		_cache.poll_native_runtime()
		if native != null and native.has_method(
			"pump_completion_delay_for_test"
		):
			pumped = native.call(
				&"pump_completion_delay_for_test"
			)
		return pumped

	# Settle the in-flight transition FIRST. Rendering the now-empty selection
	# while one is still in post_switch is rejected with
	# GDGS_TRANSITION_RETIREMENT_PENDING, so the drain would never start and the
	# probe would spin until the wall-clock guard fired.
	var transition: Dictionary = _cache.get_transition_snapshot()
	if bool(transition.get("active", false)):
		var current: Dictionary = transition.get("current", {})
		if String(current.get("stage", "")) == "post_switch":
			_teardown_transition_drain_steps += 1
			var native_snapshot: Dictionary = (
				_cache.get_residency_snapshot().get(
					"native_snapshot",
					{}
				) as Dictionary
			)
			_teardown_held_proof_observed = (
				_teardown_held_proof_observed
				or int(
					native_snapshot.get(
						"test_held_completion_proofs",
						0
					)
				) > 0
			)
			_delayed_retirement_proof_observed = (
				_delayed_retirement_proof_observed
				or _teardown_held_proof_observed
			)
			# The retirement-delay hook releases a proof only after real drawn
			# frames. Keep the references registered until this transition
			# settles, but select none of them so the renderer refreshes the
			# already-committed view through its production fallback path.
			# Unregistering first leaves no render submission, freezes
			# Engine.frames_drawn, and strands the held proof forever.
			for reference: ReferenceNode in _references:
				reference.selected = false
			_renderer.render_for_compositor(
				_cache,
				_registry,
				TEXTURE_SIZE,
				Transform3D.IDENTITY,
				_projection,
				Vector3.ZERO,
				VIEW_ID,
				VIEW_GENERATION,
				0.5
			)
			var pumped: Dictionary = pump.call()
			_teardown_held_proof_observed = (
				_teardown_held_proof_observed
				or int(pumped.get("held_count", 0)) > 0
				or int(pumped.get("completed_count", 0)) > 0
			)
			_delayed_retirement_proof_observed = (
				_delayed_retirement_proof_observed
				or _teardown_held_proof_observed
			)
		else:
			static_cast_ignore(
				_cache.cancel_selected_set_transition("stress_teardown")
			)
		return {}

	var concurrent_release_error := _release_concurrent_transition(native)
	if not concurrent_release_error.is_empty():
		return concurrent_release_error

	if not _references.is_empty():
		for reference: ReferenceNode in _references:
			_registry.unregister_reference(reference)
		_references.clear()
	_renderer.render_for_compositor(
		_cache,
		_registry,
		TEXTURE_SIZE,
		Transform3D.IDENTITY,
		_projection,
		Vector3.ZERO,
		VIEW_ID,
		VIEW_GENERATION,
		0.5
	)
	pump.call()
	if int(
		_cache.get_residency_snapshot().get("page_count", -1)
	) != 0:
		return {}
	_cache.shutdown()
	_stage = "await_terminal"
	return {}

func _advance_await_terminal() -> Dictionary:
	_cache.poll_native_runtime()
	# The retirement delay hook is still holding proofs at this point. Polling
	# alone never releases them, so draining would never finish and the only
	# symptom would be the wall-clock guard.
	var native_runtime: Object = _native()
	if native_runtime != null and native_runtime.has_method(
		"pump_completion_delay_for_test"
	):
		static_cast_ignore(
			native_runtime.call(&"pump_completion_delay_for_test")
		)
		_cache.poll_native_runtime()
	var residency: Dictionary = _cache.get_residency_snapshot()
	var native: Dictionary = residency.get("native_snapshot", {})
	if String(native.get("phase", "")) != "destroyed":
		return {}
	return {"result": _build_report(native)}

func _build_report(final_native: Dictionary) -> Dictionary:
	var measured: Array[Dictionary] = []
	for sample: Dictionary in _samples:
		if String(sample["phase"]) == "measure":
			measured.push_back(sample)

	# "No monotonically growing live-page/RID count after warm-up": a
	# non-decreasing series with at least two independent increases is sustained
	# growth. Requiring every adjacent pair to increase would miss the usual leak
	# shape
	# 1,1,2,2,3,3 when allocation cadence is slower than sampling.
	var monotonic_pages := _has_monotonic_growth(
		measured,
		"physical_resident_page_count"
	)
	var monotonic_rids := _has_monotonic_growth(
		measured,
		"live_rid_count"
	)

	var max_pages := 0
	var min_pages := 1 << 30
	var max_live_rids := 0
	var max_cumulative_allocations := 0
	var stale_total := 0
	var rejected_total := 0
	var breaches := 0
	var budget_rejections := 0
	var fragmented_rejections := 0
	var max_ratio := 0
	for sample: Dictionary in measured:
		max_pages = maxi(
			max_pages, int(sample["physical_resident_page_count"])
		)
		min_pages = mini(
			min_pages, int(sample["physical_resident_page_count"])
		)
		max_live_rids = maxi(
			max_live_rids, int(sample["live_rid_count"])
		)
		max_cumulative_allocations = maxi(
			max_cumulative_allocations,
			int(sample["cumulative_allocation_count"])
		)
		stale_total = maxi(
			stale_total, int(sample["stale_completion_callbacks"])
		)
		rejected_total = maxi(
			rejected_total, int(sample["rejected_completion_proofs"])
		)
		breaches = maxi(
			breaches,
			int(sample["fragmentation_threshold_breach_count"])
		)
		budget_rejections = maxi(
			budget_rejections, int(sample["budget_rejection_count"])
		)
		fragmented_rejections = maxi(
			fragmented_rejections,
			int(sample["fragmented_rejection_count"])
		)
		max_ratio = maxi(
			max_ratio,
			int(sample["external_fragmentation_ratio_scaled"])
		)
	if min_pages == (1 << 30):
		min_pages = 0

	var reconciliation_failures := 0
	var min_free := -1
	var min_largest_block := -1
	for sample: Dictionary in measured:
		if not bool(sample.get("reconciles_to_capacity", false)):
			reconciliation_failures += 1
		var free_now := int(sample.get("total_free_bytes", -1))
		if min_free < 0 or free_now < min_free:
			min_free = free_now
		var block_now := int(sample.get("largest_free_block_bytes", -1))
		if min_largest_block < 0 or block_now < min_largest_block:
			min_largest_block = block_now

	return {
		"row": row_label,
		"schema": "gdspatial-gaussian-dg5b-target-report-v1",
		"target": {
			"os": OS.get_name(),
			"gpu_adapter": RenderingServer.get_video_adapter_name(),
			"gpu_vendor": RenderingServer.get_video_adapter_vendor(),
			"gpu_api_version":
				RenderingServer.get_video_adapter_api_version(),
			"gpu_driver_info": OS.get_video_adapter_driver_info(),
			"gpu_driver_identity": (
				", ".join(OS.get_video_adapter_driver_info())
				if not OS.get_video_adapter_driver_info().is_empty()
				else (
					"%s / Vulkan %s" % [
						RenderingServer.get_video_adapter_name(),
						RenderingServer
							.get_video_adapter_api_version()
					]
				)
			),
			"gpu_driver_identity_source": (
				"os_driver_info"
				if not OS.get_video_adapter_driver_info().is_empty()
				else "adapter_and_api_fallback"
			),
			"rendering_method": String(
				ProjectSettings.get_setting(
					"rendering/renderer/rendering_method",
					""
				)
			),
			"godot_version": "%s.%s.%s.%s" % [
				Engine.get_version_info()["major"],
				Engine.get_version_info()["minor"],
				Engine.get_version_info()["patch"],
				Engine.get_version_info()["status"]
			],
			"godot_build": Engine.get_version_info()["build"],
			"godot_hash": String(
				Engine.get_version_info()["hash"]
			).substr(0, 12),
			"debug_build": OS.is_debug_build()
		},
		"edition_composition": _edition_composition_snapshot(),
		"gaussian_runtime_singleton": {
			"name": "GDSpatialGaussianRuntimeInternal",
			"present": Engine.has_singleton(
				"GDSpatialGaussianRuntimeInternal"
			)
		},
		"resolution": [TEXTURE_SIZE.x, TEXTURE_SIZE.y],
		"camera_path": {
			"kind": "fixed",
			"transform_origin": [0.0, 0.0, 0.0],
			"basis": "identity",
			"projection": "perspective fov=60 aspect=1 near=0.1 far=100"
		},
		"fixtures": _fixture_digests,
		"timings": {
			"cpu_process": _percentiles(_cpu_frame_msec),
			"render_cpu": _percentiles(_render_cpu_msec),
			"render_gpu": _percentiles(_render_gpu_msec)
		},
		"one_byte_reconciliation": {
			"rule": "active_bytes + quarantined_bytes + total_free_bytes == resident_capacity_bytes",
			"failures": reconciliation_failures,
			"checked_samples": measured.size()
		},
		"free_space": {
			"minimum_total_free_bytes": min_free,
			"minimum_largest_free_block_bytes": min_largest_block
		},
		"completion_lag": {
			"configured_frames": RETIREMENT_DELAY_FRAMES,
			"observed_max_frames": _completion_lag_frames_max,
			"observations": _completion_lag_observations
		},
		"transition_category_peak":
			_transition_category_peak.duplicate(true),
		"diagnostic_contract": {
			"page_table_storage":
				"borrowed_page_buffers_via_descriptor_sets",
			"page_table_bytes": 0,
			"sample_fields_include_frame_and_view_identity": true,
			"sensitive_source_query_values_included": false
		},
		"duration_seconds": duration_seconds,
		"warmup_seconds": WARMUP_SECONDS,
		"sample_interval_seconds": SAMPLE_INTERVAL_SECONDS,
		"elapsed_seconds": snappedf(_elapsed_seconds(), 0.01),
		"cycles": _cycle_count,
		"samples_total": _samples.size(),
		"samples_measured": measured.size(),
		"retirement_delay_frames": (
			RETIREMENT_DELAY_FRAMES
			if _retirement_delay_configured
			else 0
		),
		"delayed_completions_configured": _retirement_delay_configured,
		"teardown_transition_drain_steps":
			_teardown_transition_drain_steps,
		"teardown_held_proof_observed":
			_teardown_held_proof_observed,
		"delayed_retirement_proof_observed":
			_delayed_retirement_proof_observed,
		# Category counters: peak concurrent residency per declared page-size
		# class over the whole trace.
		"peak_resident_pages_by_class_bytes": (
			_page_class_counts_seen.duplicate()
		),
		# Pair counters: the approved per-view ceilings the workspace is sized
		# against. These are capacity parameters rather than varying counts -
		# the workspace is allocated for the ceiling - so the ceiling is the
		# honest thing to report.
		"configured_view_limits": (
			(
				_cache.get_residency_snapshot().get(
					"configured_view_limits", {}
				) as Dictionary
			).duplicate(true)
		),
		# Task 6.2 requires concurrent-transition aggregate values in the
		# per-target report. Taken from the last sample, where the runtime's
		# high-water mark is at its largest over the whole trace.
		"concurrent_transition_aggregate_peak": (
			(
				_samples[-1].get(
					"device_transition_aggregate_peak", {}
				) as Dictionary
			).duplicate(true)
			if not _samples.is_empty()
			else {}
		),
		"concurrent_transition_overlap_observations":
			_concurrent_transition_overlap_observations,
		"cycles_with_concurrent_transition_reservation": (
			_cycle_count - _concurrent_transition_cycle_start
			if _concurrent_transition_cycle_start >= 0
			else 0
		),
		"concurrent_transition_reservation":
			_concurrent_transition_reservation.duplicate(true),
		"concurrent_transition_release":
			_concurrent_transition_release.duplicate(true),
		"stale_ready_events": stale_total,
		"rejected_completion_proofs": rejected_total,
		"fragmentation_threshold_breaches": breaches,
		"budget_rejections": budget_rejections,
		"fragmented_rejections": fragmented_rejections,
		"cap_exceedances": _cap_exceedance_count,
		"max_external_fragmentation_ratio_scaled": max_ratio,
		"early_offset_reuse": _early_offset_reuse,
		"live_page_count_min": min_pages,
		"live_page_count_max": max_pages,
		"live_rid_count_max": max_live_rids,
		"cumulative_allocation_count_max": max_cumulative_allocations,
		"live_page_count_monotonic_after_warmup": monotonic_pages,
		"live_rid_count_monotonic_after_warmup": monotonic_rids,
		"violations": _violations,
		"terminal": {
			"phase": String(final_native.get("phase", "")),
			"page_count": int(final_native.get("page_count", -1)),
			"physical_resident_page_count": int(
				final_native.get("physical_resident_page_count", -1)
			),
			"pending_completion_proofs": int(
				final_native.get("pending_completion_proofs", -1)
			),
			"terminal_zero": bool(
				final_native.get("terminal_zero", false)
			)
		},
		"samples": _samples
	}

func static_cast_ignore(_value: Variant) -> void:
	pass

func _add_reference(
	owner_identity: String,
	position: Vector3,
	color: Vector3,
	resource_override: Resource = null
) -> void:
	var node := ReferenceNode.new()
	node.owner_identity = owner_identity
	var positions: Array[Vector3] = []
	for index in POINTS_PER_PAGE:
		positions.push_back(
			position
			+ Vector3(
				float(index % 6) * 0.01,
				float(index / 6) * 0.01,
				0.0
			)
		)
	node.gaussian = (
		resource_override
		if resource_override != null
		else _make_resource(positions, color)
	)
	if resource_override != null:
		# Normalize the controlled Page A bounds into the same fixed-camera
		# acceptance volume without changing its immutable attribute bytes.
		var bounds: AABB = resource_override.get("aabb")
		var fixture_scale := 0.005
		node.scale = Vector3.ONE * fixture_scale
		node.position = (
			Vector3(0.0, 0.0, -3.0)
			- bounds.get_center() * fixture_scale
		)
	add_child(node)
	_references.push_back(node)
	_registry.register_reference(node)

func _load_page_a(source_path: String) -> Dictionary:
	if not FileAccess.file_exists(source_path):
		return _error("page_a_source_missing", {"path": source_path})
	var decode: Dictionary = GaussianSourceDecoder.decode(source_path)
	if not decode.get("ok", false):
		return _error("page_a_decode_failed", decode)
	var built: Dictionary = GaussianResourceBuilder.build(decode["canonical"])
	if not built.get("ok", false):
		return _error("page_a_build_failed", built)
	var source_bytes := FileAccess.get_file_as_bytes(source_path)
	var source_sha := FileAccess.get_sha256(source_path)
	var resource: Resource = built["resource"]
	_fixture_digests.push_back({
		"kind": "local_page_a",
		"uri": source_path.get_file(),
		"point_count": int(resource.get("point_count")),
		"bytes": source_bytes.size(),
		"sha256": source_sha,
		"decoded_attribute_bytes": (
			resource.get("point_data_byte") as PackedByteArray
		).size()
	})
	return {
		"ok": true,
		"resource": resource
	}

func _make_resource(
	positions: Array[Vector3],
	color: Vector3
) -> Resource:
	assert(not positions.is_empty())
	var values := PackedFloat32Array()
	values.resize(positions.size() * 60)
	for point_index in positions.size():
		var position := positions[point_index]
		var base := point_index * 60
		values[base] = position.x
		values[base + 1] = position.y
		values[base + 2] = position.z
		values[base + 3] = -100.0
		values[base + 4] = 0.004
		values[base + 7] = 0.004
		values[base + 9] = 0.004
		values[base + 10] = 0.95
		values[base + 12] = color.x
		values[base + 13] = color.y
		values[base + 14] = color.z
	var resource = GaussianResourceScript.new()
	resource.point_count = positions.size()
	var payload := values.to_byte_array()
	resource.point_data_byte = payload
	resource.aabb = AABB(positions[0], Vector3(0.05, 0.05, 0.05))
	# The fixture is generated rather than loaded, so its identity is the
	# digest of the exact bytes handed to the renderer.
	var hashing := HashingContext.new()
	if hashing.start(HashingContext.HASH_SHA256) == OK:
		hashing.update(payload)
		_fixture_digests.push_back({
			"kind": "generated_small",
			"point_count": positions.size(),
			"bytes": payload.size(),
			"sha256": hashing.finish().hex_encode()
		})
	return resource

func _consume_render_step(outcome: Dictionary) -> void:
	_render_step_pending = false
	if _terminal_requested:
		return
	if outcome.has("reason"):
		_fail(String(outcome["reason"]), outcome.get("detail", {}))
		return
	if outcome.has("result"):
		_terminal_requested = true
		print(MARKER, JSON.stringify(outcome["result"]))
		get_tree().quit(0)

func _error(reason: String, detail: Variant = {}) -> Dictionary:
	return {
		"reason": reason,
		"detail": detail
	}

func _fail(reason: String, detail: Variant) -> void:
	if _terminal_requested:
		return
	_terminal_requested = true
	push_error(
		"[gdspatial-gaussian-stress] FAIL %s %s" % [
			reason,
			JSON.stringify(detail)
		]
	)
	get_tree().quit(1)
