extends Node3D

# Task 5.7: exact-boundary device-budget admission.
#
# The real admission point is
#   required_device_peak > total || required_transition_reserve > reserve
#     -> BUDGET_EXCEEDED
# so the boundary is exactly where each becomes equal. This drives one and the
# same production transition under three budgets:
#
#   exact        total = required_device_peak,     reserve = required_reserve
#   total_minus  total = required_device_peak - 1, reserve = required_reserve
#   reserve_minus total = required_device_peak,    reserve = required_reserve - 1
#
# Only the two limits move. Every other budget field is fixed across phases,
# because if the profile moved the measured transition would move with it and
# the boundary would be meaningless.
#
# This is not Task 4.4's narrower independent-limit test: the peak and reserve
# here are measured from a real committed transition rather than supplied.

const WorldRegistryScript := preload("res://addons/gdgs/runtime/render/gaussian_world_registry.gd")
const PagedCacheScript := preload("res://addons/gdgs/runtime/render/gaussian_paged_gpu_state_cache.gd")
const PagedRendererScript := preload("res://addons/gdgs/runtime/render/gaussian_paged_renderer.gd")
const GaussianResourceScript := preload("res://addons/gdgs/runtime/resources/gaussian_resource.gd")

const MARKER := "[gdspatial-gaussian-budget-boundary] PASS "
const RUNTIME_SINGLETON := &"GDSpatialGaussianRuntimeInternal"
const DEVICE_IDENTITY := "GodotRenderingServer.main"

const VIEW_ID := "dg5b-budget-boundary-view"
const VIEW_GENERATION := 1
const TEXTURE_SIZE := Vector2i(32, 32)
const WORKSPACE_BUDGET_BYTES := 131_072

# Fixed across every phase. Only total and reserve vary.
# The pools are declared capacity; the measured peak is actual usage, and the
# validator requires resident + staging + views*workspace + quarantine <= total.
# So the transition has to be large enough that its peak exceeds the pool floor,
# which is why the fixture uses four pages rather than two.
# Measure-phase pools only need to be generous enough for the transition to
# run; tightness matters solely in the boundary phases, which use the measured
# per-category values instead of these.
const FIXED_RESIDENT_BYTES := 1_048_576
const FIXED_STAGING_BYTES := 262_144
const FIXED_QUARANTINED_BYTES := 262_144
const FIXED_SORT_WORKSPACE_BYTES := 262_144
const FIXED_MAXIMUM_ACTIVE_VIEWS := 1
# Generous limits for the measuring phase; the boundary phases replace these.
const MEASURE_TOTAL_BYTES := 67_108_864
const MEASURE_RESERVE_BYTES := 33_554_432

const OWNER_PARENT := "boundary-parent"
const OWNER_CHILD := "boundary-child"
const SELECTION_PARENT := 1
const SELECTION_CHILD := 2
# Must stay below the runner's --quit-after so this probe's own timeout fires
# first and reports where it stalled, instead of Godot exiting silently.
const FRAME_LIMIT := 900

@export_enum("measure", "exact", "total_minus", "reserve_minus") \
var scenario := "measure"

# Supplied by the runner once the measuring phase has published them, so the
# boundary phases assert against a measured peak rather than a guess.
@export var expected_device_peak := 0
@export var expected_transition_reserve := 0
# Pools measured by the `measure` phase and replayed verbatim by the boundary
# phases, so the profile is identical and only the two limits move.
@export var pool_resident_bytes := 0
@export var pool_staging_bytes := 0
@export var pool_quarantined_bytes := 0
@export var pool_workspace_bytes := 0

class ReferenceNode:
	extends Node3D

	var gaussian: Resource
	var source_kind := "tileset"
	var owner_identity := ""
	var selected := true
	var selection_generation := SELECTION_PARENT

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

var _stage := "configure"
var _render_step_pending := false
var _frame_count := 0
var _stable_frames := 0

var _configure_evidence: Dictionary = {}
var _baseline_snapshot: Dictionary = {}
var _measured: Dictionary = {}
var _outcome: Dictionary = {}
var _teardown_evidence: Dictionary = {}
var _observed_device_peak := 0
var _observed_transition_reserve := 0
var _last_live_ledger: Dictionary = {}
# Per-category maxima. Setting the pools to these makes the pool sum fit under
# the measured peak by construction: expanding both sides leaves
# peak - pool_sum = incremental_per_view_workspace + alignment, which is >= 0.
# Guessing the pools instead is what kept the exact boundary unconfigurable.
var _peak_world_bytes := 0
var _peak_view_bytes := 0
var _peak_pending_retirement := 0
var _peak_staging_bytes := 0
var _peak_page_class_bytes := 0

func _ready() -> void:
	# The boundary phases need the peak measured by the `measure` phase, which
	# a static scene export cannot carry. The runner passes it after `--`.
	for argument: String in OS.get_cmdline_user_args():
		if argument.begins_with("--peak="):
			expected_device_peak = int(
				argument.substr("--peak=".length())
			)
		elif argument.begins_with("--reserve="):
			expected_transition_reserve = int(
				argument.substr("--reserve=".length())
			)
		elif argument.begins_with("--resident="):
			pool_resident_bytes = int(
				argument.substr("--resident=".length())
			)
		elif argument.begins_with("--staging="):
			pool_staging_bytes = int(
				argument.substr("--staging=".length())
			)
		elif argument.begins_with("--quarantine="):
			pool_quarantined_bytes = int(
				argument.substr("--quarantine=".length())
			)
		elif argument.begins_with("--workspace="):
			pool_workspace_bytes = int(
				argument.substr("--workspace=".length())
			)
	if _cache.set_workspace_budget_bytes(WORKSPACE_BUDGET_BYTES) != OK:
		_fail("workspace_budget_rejected", {})
		return
	_add_reference(
		OWNER_PARENT,
		[Vector3(0.0, 0.0, -4.0)],
		Vector3(0.3, 0.8, 0.3),
		SELECTION_PARENT,
		true,
		POINTS_PER_PARENT_PAGE
	)
	_add_reference(
		OWNER_PARENT + "-b",
		[Vector3(0.4, 0.0, -4.2)],
		Vector3(0.3, 0.7, 0.5),
		SELECTION_PARENT,
		true,
		POINTS_PER_PARENT_PAGE
	)
	_add_reference(
		OWNER_CHILD,
		[Vector3(0.0, 0.0, -2.5)],
		Vector3(0.9, 0.3, 0.2),
		SELECTION_PARENT,
		false,
		POINTS_PER_CHILD_PAGE
	)
	_add_reference(
		OWNER_CHILD + "-b",
		[Vector3(-0.4, 0.0, -2.7)],
		Vector3(0.8, 0.4, 0.3),
		SELECTION_PARENT,
		false,
		POINTS_PER_CHILD_PAGE
	)

func _process(_delta: float) -> void:
	_frame_count += 1
	if _frame_count > FRAME_LIMIT:
		_fail("timeout", {
			"stage": _stage,
			"scenario": scenario,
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

func _advance_on_render_thread() -> Dictionary:
	match _stage:
		"configure":
			return _advance_configure()
		"baseline":
			return _advance_baseline()
		"transition":
			return _advance_transition()
		"teardown":
			return _advance_teardown()
		"await_terminal":
			return _advance_await_terminal()
	return {}

func _native_runtime() -> Object:
	if not Engine.has_singleton(RUNTIME_SINGLETON):
		return null
	return Engine.get_singleton(RUNTIME_SINGLETON)

func _render() -> Dictionary:
	return _renderer.render_for_compositor(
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

func _phase_limits() -> Array:
	match scenario:
		"exact":
			return [expected_device_peak, expected_transition_reserve]
		"total_minus":
			return [
				expected_device_peak - 1,
				expected_transition_reserve
			]
		"reserve_minus":
			return [
				expected_device_peak,
				expected_transition_reserve - 1
			]
	return [MEASURE_TOTAL_BYTES, MEASURE_RESERVE_BYTES]

func _advance_configure() -> Dictionary:
	var native: Object = _native_runtime()
	if native == null:
		return _error("native_runtime_missing", {})
	if scenario != "measure" and (
		expected_device_peak <= 0
		or expected_transition_reserve <= 0
	):
		return _error("boundary_inputs_missing", {
			"scenario": scenario,
			"expected_device_peak": expected_device_peak,
			"expected_transition_reserve": expected_transition_reserve
		})
	var limits := _phase_limits()
	# The measure phase uses generous pools to discover the real usage; the
	# boundary phases replay the measured pools verbatim.
	var resident := (
		FIXED_RESIDENT_BYTES
		if scenario == "measure"
		else pool_resident_bytes
	)
	var staging := (
		FIXED_STAGING_BYTES
		if scenario == "measure"
		else pool_staging_bytes
	)
	var quarantined := (
		FIXED_QUARANTINED_BYTES
		if scenario == "measure"
		else pool_quarantined_bytes
	)
	var workspace := (
		FIXED_SORT_WORKSPACE_BYTES
		if scenario == "measure"
		else pool_workspace_bytes
	)
	if scenario != "measure" and (
		resident <= 0
		or staging <= 0
		or quarantined <= 0
		or workspace <= 0
	):
		return _error("boundary_pools_missing", {
			"resident": resident,
			"staging": staging,
			"quarantined": quarantined,
			"workspace": workspace
		})
	var configured: Dictionary = native.call(
		&"configure_budget_boundary_for_test",
		DEVICE_IDENTITY,
		int(limits[0]),
		int(limits[1]),
		resident,
		staging,
		quarantined,
		workspace,
		FIXED_MAXIMUM_ACTIVE_VIEWS
	)
	if not bool(configured.get("accepted", false)):
		return _error("budget_boundary_configuration_failed", configured)
	_configure_evidence = {
		"scenario": scenario,
		"total_device_budget_bytes": int(limits[0]),
		"transition_reserve_limit_bytes": int(limits[1]),
		"fixed_resident_bytes": FIXED_RESIDENT_BYTES,
		"fixed_staging_bytes": FIXED_STAGING_BYTES,
		"fixed_quarantined_bytes": FIXED_QUARANTINED_BYTES,
		"fixed_sort_workspace_bytes_per_view":
			FIXED_SORT_WORKSPACE_BYTES,
		"fixed_maximum_active_views": FIXED_MAXIMUM_ACTIVE_VIEWS,
		"applied_maximum_page_bytes": int(
			configured.get("maximum_page_bytes", -1)
		),
		"applied_upload_bytes_per_frame": int(
			configured.get("upload_bytes_per_frame", -1)
		)
	}
	_stage = "baseline"
	return {}

func _advance_baseline() -> Dictionary:
	_render()
	var state = _cache.get_committed_view_state(VIEW_ID)
	if state == null:
		return {}
	if bool(_cache.get_transition_snapshot().get("active", false)):
		return {}
	# A released transition can still have one upload completion proof and its
	# staging slice in flight for another frame. The one-byte rejection is
	# compared against this snapshot byte-for-byte, so establish the baseline
	# only after those normal completion callbacks have drained.
	_cache.poll_native_runtime()
	var native: Dictionary = (
		_cache.get_residency_snapshot().get("native_snapshot", {})
	)
	if (
		int(native.get("pending_completion_proofs", -1)) != 0
		or int(native.get("staging_committed_bytes", -1)) != 0
		or int(native.get("pending_upload_slice_count", -1)) != 0
		or int(native.get("queued_publications", -1)) != 0
		or int(native.get("pending_readiness", -1)) != 0
	):
		_stable_frames = 0
		return {}
	_stable_frames += 1
	if _stable_frames < 2:
		return {}
	_baseline_snapshot = _reconcilable_snapshot()
	_stable_frames = 0
	_stage = "transition"
	return {}

func _advance_transition() -> Dictionary:
	# A true replacement, not an addition: the parents leave the selected set as
	# the children enter. Only a replacement produces pending_retirement_bytes,
	# which is the delta category that makes the quarantine pool part of the
	# measured peak.
	if _references[2].selected == false:
		_references[0].selected = false
		_references[1].selected = false
		_references[2].selected = true
		_references[3].selected = true
		for reference: ReferenceNode in _references:
			reference.selection_generation = SELECTION_CHILD
		var dirty: Dictionary = _registry.mark_selection_dirty(
			_references[0]
		)
		if not bool(dirty.get("changed", false)):
			return _error("transition_selection_dirty_rejected", dirty)
		return {}

	_render()
	# Retirement only advances when native completions are polled; without this
	# the transition stays in post_switch forever.
	_cache.poll_native_runtime()
	var residency_now := _cache.get_residency_snapshot()
	# The profile field is a per-view ceiling. The transition ledger's
	# view_committed_bytes includes the outgoing and replacement workspaces
	# together, so replaying that aggregate as one view would count the overlap
	# twice. Measure every physically allocated view state instead; the
	# simultaneous old-plus-new delta remains represented by the transition
	# peak and reserve.
	for view_key: String in ["committed_views", "candidate_views"]:
		for view_value: Variant in (
			residency_now.get(view_key, []) as Array
		):
			if view_value is Dictionary:
				_peak_view_bytes = maxi(
					_peak_view_bytes,
					int(
						Dictionary(view_value).get(
							"accounted_workspace_bytes",
							0
						)
					)
				)
	# The ledger object only exists while a transition is in flight, so the
	# peaks are accumulated every tick rather than read after it settles.
	var live_ledger := _ledger()
	if not live_ledger.is_empty():
		var live_peak := int(live_ledger.get("peak_device_bytes", 0))
		var live_reserve := int(
			live_ledger.get("peak_transition_delta_bytes", 0)
		)
		if live_peak > _observed_device_peak:
			_observed_device_peak = live_peak
		if live_reserve > _observed_transition_reserve:
			_observed_transition_reserve = live_reserve
		var world_total := (
			int(live_ledger.get("world_committed_bytes", 0))
			+ int(live_ledger.get("world_pending_retirement_bytes", 0))
		)
		if world_total > _peak_world_bytes:
			_peak_world_bytes = world_total
		var retiring := int(
			live_ledger.get("pending_retirement_bytes", 0)
		)
		if retiring > _peak_pending_retirement:
			_peak_pending_retirement = retiring
		_last_live_ledger = live_ledger.duplicate(true)
	var native_now: Dictionary = residency_now.get("native_snapshot", {})
	var staging_now := int(
		native_now.get("staging_committed_bytes", 0)
	)
	if staging_now > _peak_staging_bytes:
		_peak_staging_bytes = staging_now
	# The staging pool must be at least the largest page class actually used,
	# because the validator requires maximum_page_bytes <= staging_bytes. Using
	# the measure phase's configured cap instead would carry its generous
	# 262,144 class into the boundary pools and blow the pool sum past the peak.
	for entry_value: Variant in (
		native_now.get("page_table", []) as Array
	):
		var entry: Dictionary = entry_value
		var class_bytes := int(entry.get("class_bytes", 0))
		if class_bytes > _peak_page_class_bytes:
			_peak_page_class_bytes = class_bytes
	var ledger := _last_live_ledger
	var last_error: Dictionary = _cache.get_last_error()

	if scenario == "measure":
		var state = _cache.get_committed_view_state(VIEW_ID)
		if (
			state == null
			or state.selection_generation != SELECTION_CHILD
		):
			return {}
		if bool(_cache.get_transition_snapshot().get("active", false)):
			return {}
		var peak := _observed_device_peak
		var reserve_peak := _observed_transition_reserve
		if peak <= 0 or reserve_peak <= 0:
			return _error("measurement_incomplete", {
				"observed_device_peak": peak,
				"observed_transition_reserve": reserve_peak,
				"last_live_ledger": ledger
			})
		# Pools sized to what the transition actually used. The staging pool is
		# floored at the largest page class because the validator requires
		# maximum_page_bytes <= staging_bytes.
		# Production admission is paced to at most one uploading page. Sampling
		# `staging_committed_bytes` is not enough on its own because a small
		# upload can complete inside the same frame and never be observed
		# non-zero, so retain one largest physical page as the minimum.
		var staging_pool := maxi(
			_peak_staging_bytes,
			_peak_page_class_bytes
		)
		# Teardown retires the final child set after the measured parent
		# replacement. Quarantine therefore has to fit at least one largest
		# physical page even when the transition itself only retired a smaller
		# fallback page.
		var quarantine_pool := maxi(
			maxi(_peak_pending_retirement, _peak_page_class_bytes),
			256
		)
		_measured = {
			"required_device_peak": peak,
			"required_transition_reserve": reserve_peak,
			"pool_resident_bytes": _peak_world_bytes,
			"pool_staging_bytes": staging_pool,
			"pool_quarantined_bytes": quarantine_pool,
			"pool_workspace_bytes": _peak_view_bytes,
			"pool_sum": (
				_peak_world_bytes
				+ staging_pool
				+ quarantine_pool
				+ _peak_view_bytes
			),
			"committed_bytes": int(ledger.get("committed_bytes", -1)),
			"configured_total_device_budget": int(
				ledger.get("configured_total_device_budget", -1)
			),
			"configured_transition_reserve_limit": int(
				ledger.get("configured_transition_reserve_limit", -1)
			)
		}
		_outcome = {
			"decision": "measured",
			"admitted": true
		}
		_stage = "teardown"
		return {}

	if scenario == "exact":
		var state_exact = _cache.get_committed_view_state(VIEW_ID)
		if (
			state_exact == null
			or state_exact.selection_generation != SELECTION_CHILD
		):
			return {}
		if bool(_cache.get_transition_snapshot().get("active", false)):
			return {}
		var peak_exact := _observed_device_peak
		if peak_exact != expected_device_peak:
			return _error("exact_phase_peak_drifted", {
				"expected": expected_device_peak,
				"observed": peak_exact,
				"ledger": ledger
			})
		_outcome = {
			"decision": "admitted_at_exact_boundary",
			"admitted": true,
			"observed_device_peak": peak_exact,
			"observed_transition_reserve":
				_observed_transition_reserve,
			"total_headroom_bytes": 0,
			"reserve_headroom_bytes": 0
		}
		_stage = "teardown"
		return {}

	# Both failure phases: the transition must be refused pre-allocation with
	# the stable selected-set failure envelope carrying the native
	# BUDGET_EXCEEDED cause, and nothing may have moved.
	var stable_error_id := String(last_error.get("error_id", ""))
	if stable_error_id == "":
		return {}
	var admission_detail: Dictionary = last_error.get("detail", {})
	var budget_error_id := String(admission_detail.get("error_id", ""))
	if (
		stable_error_id != "GDGS_SELECTED_SET_ADMISSION_FAILED"
		or String(last_error.get("failure_class", "")) != "budget"
		or budget_error_id != "BUDGET_EXCEEDED"
	):
		return _error("unexpected_rejection_error_id", last_error)
	var state_failed = _cache.get_committed_view_state(VIEW_ID)
	if (
		state_failed != null
		and state_failed.selection_generation == SELECTION_CHILD
	):
		return _error("rejected_transition_was_committed", {
			"scenario": scenario
		})
	_stable_frames += 1
	if _stable_frames < 3:
		return {}
	var after := _reconcilable_snapshot()
	if JSON.stringify(after) != JSON.stringify(_baseline_snapshot):
		return _error("counters_not_reconciled_to_pre_request", {
			"before": _baseline_snapshot,
			"after": after
		})
	_outcome = {
		"decision": "rejected_one_byte_below_boundary",
		"admitted": false,
		"error_id": budget_error_id,
		"stable_error_id": stable_error_id,
		"stable_rejection_frames": _stable_frames,
		"prior_usable_set_retained": true,
		"counters_reconciled_to_pre_request": true,
		"reduced_limit": (
			"total_device_budget_bytes"
			if scenario == "total_minus"
			else "transition_reserve_limit_bytes"
		)
	}
	_stage = "teardown"
	return {}

# Everything a transition could temporarily move. Compared byte-for-byte
# against the pre-request snapshot on the failure phases.
func _reconcilable_snapshot() -> Dictionary:
	var residency: Dictionary = _cache.get_residency_snapshot()
	var native: Dictionary = residency.get("native_snapshot", {})
	var ledger := _ledger()
	var state = _cache.get_committed_view_state(VIEW_ID)
	var pages: Array = []
	for entry_value: Variant in (native.get("page_table", []) as Array):
		var entry: Dictionary = entry_value
		pages.push_back({
			"content_identity": String(
				entry.get("content_identity", "")
			),
			"generation": int(entry.get("generation", -1)),
			"class_bytes": int(entry.get("class_bytes", -1)),
			"virtual_offset_bytes": int(
				entry.get("virtual_offset_bytes", -1)
			)
		})
	pages.sort_custom(_page_identity_less)
	return {
		"page_count": int(residency.get("page_count", -1)),
		"physical_resident_page_count": int(
			native.get("physical_resident_page_count", -1)
		),
		"physical_resident_bytes": int(
			native.get("physical_resident_bytes", -1)
		),
		"allocation_count": int(native.get("allocation_count", -1)),
		"quarantined_bytes": int(native.get("quarantined_bytes", -1)),
		"staging_committed_bytes": int(
			native.get("staging_committed_bytes", -1)
		),
		"pending_completion_proofs": int(
			native.get("pending_completion_proofs", -1)
		),
		"queued_publications": int(
			native.get("queued_publications", -1)
		),
		"page_table": pages,
		"selection_generation": (
			-1 if state == null else int(state.selection_generation)
		),
		"ledger_committed_bytes": int(
			ledger.get("committed_bytes", -1)
		),
		"ledger_reserved_bytes": int(ledger.get("reserved_bytes", -1)),
		"ledger_active_transitions": int(
			ledger.get("active_transitions", -1)
		),
		"ledger_current_transition_delta": int(
			ledger.get("current_transition_delta", -1)
		)
	}

func _ledger() -> Dictionary:
	var native: Dictionary = (
		_cache.get_residency_snapshot().get("native_snapshot", {})
	)
	return native.get("transition_ledger", {})

func _page_identity_less(
	left: Dictionary,
	right: Dictionary
) -> bool:
	return (
		String(left["content_identity"])
		< String(right["content_identity"])
	)

func _advance_teardown() -> Dictionary:
	if not _references.is_empty():
		for reference: ReferenceNode in _references:
			_registry.unregister_reference(reference)
		_references.clear()
	# Page retirement needs completion proofs across frames, so drain first.
	# Calling shutdown() with a live page returns LIVE_PAGE_RETIREMENT_REQUIRED
	# and the runtime would never reach destroyed.
	_render()
	_cache.poll_native_runtime()
	var residency: Dictionary = _cache.get_residency_snapshot()
	if int(residency.get("page_count", -1)) != 0:
		return {}
	_cache.shutdown()
	_stage = "await_terminal"
	return {}

func _advance_await_terminal() -> Dictionary:
	_cache.poll_native_runtime()
	var residency: Dictionary = _cache.get_residency_snapshot()
	var native: Dictionary = residency.get("native_snapshot", {})
	if String(native.get("phase", "")) != "destroyed":
		return {}
	_teardown_evidence = {
		"phase": String(native.get("phase", "")),
		"page_count": int(residency.get("page_count", -1)),
		"physical_resident_page_count": int(
			native.get("physical_resident_page_count", -1)
		),
		"pending_completion_proofs": int(
			native.get("pending_completion_proofs", -1)
		),
		"terminal_zero": bool(native.get("terminal_zero", false))
	}
	if (
		_teardown_evidence["page_count"] != 0
		or _teardown_evidence["physical_resident_page_count"] != 0
		or _teardown_evidence["pending_completion_proofs"] != 0
		or not bool(_teardown_evidence["terminal_zero"])
	):
		return _error("teardown_not_terminal_zero", _teardown_evidence)
	return {"result": _teardown_evidence}

func _add_reference(
	owner_identity: String,
	positions: Array[Vector3],
	color: Vector3,
	selection_generation: int,
	selected: bool,
	point_count: int
) -> void:
	var node := ReferenceNode.new()
	node.owner_identity = owner_identity
	node.gaussian = _make_resource(positions, color, point_count)
	node.selection_generation = selection_generation
	node.selected = selected
	add_child(node)
	_references.push_back(node)
	_registry.register_reference(node)

# The replacement pages intentionally carry more detail than the fallback
# pages. Besides matching a real parent-to-child LOD transition, this ensures
# that the measured replacement (where the parent must remain usable) is the
# reserve boundary under test. Equal page sizes made the initial two-page
# baseline reservation larger than paced replacement and caused reserve-minus
# to reject before there was a prior usable set to retain.
const POINTS_PER_PARENT_PAGE := 12
# The registry makes all four immutable pages available as resident candidates
# before the selection changes. At replacement time the incremental reserve is
# therefore dominated by the child view workspace, not by another page upload.
# This fixture size keeps that workspace above the initial fallback transition
# so both minus-one cases exercise replacement while a usable parent exists.
const POINTS_PER_CHILD_PAGE := 128

func _make_resource(
	seed_positions: Array[Vector3],
	color: Vector3,
	point_count: int
) -> Resource:
	assert(not seed_positions.is_empty())
	assert(point_count > 0)
	var origin := seed_positions[0]
	var positions: Array[Vector3] = []
	for index in point_count:
		positions.push_back(
			origin
			+ Vector3(
				float(index % 30) * 0.002,
				float((index / 30) % 30) * 0.002,
				float(index % 7) * 0.001
			)
		)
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
	resource.point_data_byte = values.to_byte_array()
	resource.aabb = AABB(positions[0], Vector3(0.01, 0.01, 0.01))
	return resource

func _consume_render_step(outcome: Dictionary) -> void:
	_render_step_pending = false
	if outcome.has("reason"):
		_fail(String(outcome["reason"]), outcome.get("detail", {}))
		return
	if outcome.has("result"):
		print(
			MARKER,
			JSON.stringify({
				"scenario": scenario,
				"configuration": _configure_evidence,
				"measured": _measured,
				"outcome": _outcome,
				"baseline": _baseline_snapshot,
				"terminal": outcome["result"]
			})
		)
		get_tree().quit(0)

func _error(reason: String, detail: Variant = {}) -> Dictionary:
	return {
		"reason": reason,
		"detail": detail
	}

func _fail(reason: String, detail: Variant) -> void:
	push_error(
		"[gdspatial-gaussian-budget-boundary] FAIL %s %s" % [
			reason,
			JSON.stringify(detail)
		]
	)
	get_tree().quit(1)
