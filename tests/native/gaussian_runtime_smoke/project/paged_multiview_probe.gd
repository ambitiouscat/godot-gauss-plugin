extends Node3D

# Task 5.4: two simultaneous views with different cameras and different
# selected sets.
#
# Both views reference the same two immutable pages through *different*
# reference nodes. That is what makes the task's two requirements
# simultaneously satisfiable: physical resident page count/bytes must equal
# the one-view case (no new page is admitted when the second view appears),
# while each view still has distinct visible references, overlap stream,
# per-view workspace and selection generation.
#
# This fixture is the first thing in the repository that drives two views, so
# it is also the first execution of the multi-view branch of the mutually
# exclusive transition formula (`existing_per_view_workspaces`, built from
# `stable_view_workspaces` in the paged cache).

const WorldRegistryScript := preload("res://addons/gdgs/runtime/render/gaussian_world_registry.gd")
const PagedCacheScript := preload("res://addons/gdgs/runtime/render/gaussian_paged_gpu_state_cache.gd")
const PagedRendererScript := preload("res://addons/gdgs/runtime/render/gaussian_paged_renderer.gd")
const GaussianResourceScript := preload("res://addons/gdgs/runtime/resources/gaussian_resource.gd")

const MARKER := "[gdspatial-gaussian-multiview] PASS "

const VIEW_A_ID := "dg5b-paged-multiview-view-a"
const VIEW_B_ID := "dg5b-paged-multiview-view-b"
const VIEW_A_GENERATION := 1
const VIEW_B_GENERATION := 1
const SELECTION_GENERATION_A := 1
const SELECTION_GENERATION_B := 2
# View A shrinks its selected set at this generation while view B stays
# committed. That is the only way to reach the multi-view branch of the
# mutually exclusive transition formula: a first commit creates no transition.
const SELECTION_GENERATION_A_REPLACEMENT := 3

const TEXTURE_SIZE := Vector2i(64, 64)
const WORKSPACE_BUDGET_BYTES := 131_072
const REQUIRED_STABLE_FRAMES := 2
const FRAME_LIMIT := 1200

const OWNER_A_NEAR := "multiview-a-near"
const OWNER_A_FAR := "multiview-a-far"
const OWNER_B_NEAR := "multiview-b-near"
const OWNER_B_FAR := "multiview-b-far"

class ReferenceNode:
	extends Node3D

	var gaussian: Resource
	var source_kind := "tileset"
	var owner_identity := ""
	# Strict per-view selection: a node is visible only to the views listed
	# here. Unlike the headless helper this does not fall back to "selected
	# for every view" on an empty dictionary, because the whole point of this
	# fixture is that the two views see disjoint reference sets.
	var selected_views: Dictionary = {}
	var selection_generations: Dictionary = {}

	func get_active_gaussian() -> Resource:
		return gaussian

	func get_gaussian_reference_source() -> String:
		return source_kind

	func get_gaussian_owner_identity() -> String:
		return owner_identity

	func is_gaussian_selected_for_view(view_identity: String) -> bool:
		return bool(selected_views.get(view_identity, false))

	func get_gaussian_selection_generation(
		view_identity: String
	) -> int:
		return int(selection_generations.get(view_identity, 0))

var _registry = WorldRegistryScript.new()
var _cache = PagedCacheScript.new()
var _renderer = PagedRendererScript.new()
var _references: Array[ReferenceNode] = []

# Two distinct cameras. View B is translated and yawed so its projected bins
# and ordered depths cannot coincide with view A's by construction.
var _camera_a_transform := Transform3D.IDENTITY
var _camera_b_transform := Transform3D(
	Basis(Vector3.UP, deg_to_rad(25.0)),
	Vector3(1.5, 0.75, 0.0)
)
var _projection_a := Projection.create_perspective(
	60.0,
	1.0,
	0.1,
	100.0
)
var _projection_b := Projection.create_perspective(
	40.0,
	1.0,
	0.1,
	100.0
)

var _stage := "single_view"
var _render_step_pending := false
var _frame_count := 0
var _stable_frames := 0

var _single_view_evidence: Dictionary = {}
var _two_view_evidence: Dictionary = {}
var _comparison_evidence: Dictionary = {}
var _replacement_evidence: Dictionary = {}
var _replacement_requested := false
var _replacement_measurement: Dictionary = {}
var _teardown_evidence: Dictionary = {}

func _ready() -> void:
	if (
		_cache.set_workspace_budget_bytes(WORKSPACE_BUDGET_BYTES)
		!= OK
	):
		_fail("workspace_budget_rejected", {})
		return

	# One resource per page. Both views reference both resources through
	# different nodes, so the page set is identical while the reference set
	# is not.
	var near_resource := _make_resource(
		[Vector3(0.0, 0.0, -3.0)],
		Vector3(1.0, 0.2, 0.1)
	)
	var far_resource := _make_resource(
		[Vector3(0.0, 0.0, -5.0)],
		Vector3(0.1, 0.3, 1.0)
	)

	# View A's nodes sit at the origin; view B's nodes are offset so the two
	# views differ in model transform as well as camera. The page identity is
	# derived from resource content, not node transform, so this does not
	# create additional pages.
	_add_reference(
		OWNER_A_NEAR,
		near_resource,
		Transform3D.IDENTITY,
		VIEW_A_ID,
		SELECTION_GENERATION_A
	)
	_add_reference(
		OWNER_A_FAR,
		far_resource,
		Transform3D.IDENTITY,
		VIEW_A_ID,
		SELECTION_GENERATION_A
	)
	_add_reference(
		OWNER_B_NEAR,
		near_resource,
		Transform3D(Basis.IDENTITY, Vector3(0.6, -0.2, 0.0)),
		VIEW_B_ID,
		SELECTION_GENERATION_B
	)
	_add_reference(
		OWNER_B_FAR,
		far_resource,
		Transform3D(Basis.IDENTITY, Vector3(-0.4, 0.3, 0.0)),
		VIEW_B_ID,
		SELECTION_GENERATION_B
	)

func _process(_delta: float) -> void:
	_frame_count += 1
	if _frame_count > FRAME_LIMIT:
		_fail("timeout", {
			"stage": _stage,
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
		"single_view":
			return _advance_single_view()
		"two_view":
			return _advance_two_view()
		"compare":
			return _advance_compare()
		"replacement":
			return _advance_replacement()
		"teardown":
			return _advance_teardown()
		"await_terminal":
			return _advance_await_terminal()
	return {}

func _render_view(
	view_identity: String,
	view_generation: int
) -> Dictionary:
	var camera_transform := (
		_camera_a_transform
		if view_identity == VIEW_A_ID
		else _camera_b_transform
	)
	var projection := (
		_projection_a
		if view_identity == VIEW_A_ID
		else _projection_b
	)
	return _renderer.render_for_compositor(
		_cache,
		_registry,
		TEXTURE_SIZE,
		camera_transform,
		projection,
		camera_transform.origin,
		view_identity,
		view_generation,
		0.5
	)

# --- stage: one view only -------------------------------------------------

func _advance_single_view() -> Dictionary:
	var rendered := _render_view(VIEW_A_ID, VIEW_A_GENERATION)
	if rendered.is_empty():
		return {}
	var validation := _validate_render_targets(rendered, VIEW_A_ID)
	if not validation.is_empty():
		return validation
	var committed = _cache.get_committed_view_state(VIEW_A_ID)
	if (
		committed == null
		or committed.selection_generation != SELECTION_GENERATION_A
	):
		return {}
	_stable_frames += 1
	if _stable_frames < REQUIRED_STABLE_FRAMES:
		return {}
	# View B must not exist yet, otherwise the "one-view case" baseline is
	# not a one-view case.
	if _cache.get_committed_view_state(VIEW_B_ID) != null:
		return _error(
			"unexpected_second_view_in_baseline",
			_cache.get_residency_snapshot()
		)
	var capture := _capture_view(VIEW_A_ID, VIEW_A_GENERATION)
	if capture.has("reason"):
		return capture
	var residency: Dictionary = _cache.get_residency_snapshot()
	var native: Dictionary = residency.get("native_snapshot", {})
	_single_view_evidence = {
		"view": capture,
		"physical_resident_page_count": int(
			native.get("physical_resident_page_count", -1)
		),
		"physical_resident_bytes": int(
			native.get("physical_resident_bytes", -1)
		),
		"page_count": int(residency.get("page_count", -1)),
		"page_table": _page_identity_table(native),
		"committed_view_count": 1
	}
	if (
		_single_view_evidence["physical_resident_page_count"] != 2
		or _single_view_evidence["page_count"] != 2
	):
		return _error(
			"baseline_page_count_unexpected",
			_single_view_evidence
		)
	_stable_frames = 0
	_stage = "two_view"
	return {}

# --- stage: both views ----------------------------------------------------

func _advance_two_view() -> Dictionary:
	# Render A first, then B. There is exactly one transition object in the
	# cache, so the two views necessarily sequence their transitions across
	# ticks; this stage waits until both are committed rather than assuming a
	# single tick commits both.
	var rendered_a := _render_view(VIEW_A_ID, VIEW_A_GENERATION)
	if not rendered_a.is_empty():
		var validation_a := _validate_render_targets(
			rendered_a,
			VIEW_A_ID
		)
		if not validation_a.is_empty():
			return validation_a
	var rendered_b := _render_view(VIEW_B_ID, VIEW_B_GENERATION)
	if not rendered_b.is_empty():
		var validation_b := _validate_render_targets(
			rendered_b,
			VIEW_B_ID
		)
		if not validation_b.is_empty():
			return validation_b
	var committed_a = _cache.get_committed_view_state(VIEW_A_ID)
	var committed_b = _cache.get_committed_view_state(VIEW_B_ID)
	if (
		committed_a == null
		or committed_b == null
		or committed_a.selection_generation != SELECTION_GENERATION_A
		or committed_b.selection_generation != SELECTION_GENERATION_B
	):
		return {}
	_stable_frames += 1
	if _stable_frames < REQUIRED_STABLE_FRAMES:
		return {}
	# A view's *first* commit creates no transition at all: the paged cache
	# returns `transition_stage: "none"` when `committed == null`. So adding a
	# second view cannot exercise the multi-view branch of the budget formula
	# on its own - that needs an already-committed view to replace its set
	# while another committed view exists, which the `replacement` stage does.
	# Here we only require that no transition is left in flight, because
	# `shutdown()` refuses to run while one is in `post_switch`.
	var transition: Dictionary = _cache.get_transition_snapshot()
	if bool(transition.get("active", false)):
		_stable_frames = REQUIRED_STABLE_FRAMES
		return {}
	var capture_a := _capture_view(VIEW_A_ID, VIEW_A_GENERATION)
	if capture_a.has("reason"):
		return capture_a
	var capture_b := _capture_view(VIEW_B_ID, VIEW_B_GENERATION)
	if capture_b.has("reason"):
		return capture_b
	var residency: Dictionary = _cache.get_residency_snapshot()
	var native: Dictionary = residency.get("native_snapshot", {})
	_two_view_evidence = {
		"view_a": capture_a,
		"view_b": capture_b,
		"physical_resident_page_count": int(
			native.get("physical_resident_page_count", -1)
		),
		"physical_resident_bytes": int(
			native.get("physical_resident_bytes", -1)
		),
		"page_count": int(residency.get("page_count", -1)),
		"page_table": _page_identity_table(native),
		"committed_view_count": 2,
		"transition_active_after_both_commits": bool(
			transition.get("active", false)
		),
		"first_commit_creates_no_transition": (
			(transition.get("last", {}) as Dictionary).is_empty()
		)
	}
	_stable_frames = 0
	_stage = "compare"
	return {}

# --- stage: the actual Task 5.4 assertions --------------------------------

func _advance_compare() -> Dictionary:
	var one: Dictionary = _single_view_evidence
	var two: Dictionary = _two_view_evidence
	var view_a: Dictionary = two["view_a"]
	var view_b: Dictionary = two["view_b"]

	# 1. Resident attribute page count/bytes must equal the one-view case.
	if (
		int(two["physical_resident_page_count"])
		!= int(one["physical_resident_page_count"])
		or int(two["physical_resident_bytes"])
		!= int(one["physical_resident_bytes"])
		or int(two["page_count"]) != int(one["page_count"])
	):
		return _error("resident_bytes_changed_with_second_view", {
			"one_view": one,
			"two_view": two
		})

	# 2. Each shared immutable page is counted once: the page identity table
	#    is byte-for-byte the same set, with no duplicated content identity.
	if (
		JSON.stringify(one["page_table"])
		!= JSON.stringify(two["page_table"])
	):
		return _error("page_identity_table_changed", {
			"one_view": one["page_table"],
			"two_view": two["page_table"]
		})
	var content_identities: Dictionary = {}
	for entry: Dictionary in two["page_table"]:
		var identity := String(entry.get("content_identity", ""))
		if identity.is_empty() or content_identities.has(identity):
			return _error("duplicate_or_missing_page_identity", {
				"page_table": two["page_table"]
			})
		content_identities[identity] = true

	# 3. Distinct visible references per view.
	var owners_a: Array = view_a["owner_identities"]
	var owners_b: Array = view_b["owner_identities"]
	if (
		owners_a != [OWNER_A_FAR, OWNER_A_NEAR]
		and owners_a != [OWNER_A_NEAR, OWNER_A_FAR]
	):
		return _error("view_a_owners_unexpected", view_a)
	if (
		owners_b != [OWNER_B_FAR, OWNER_B_NEAR]
		and owners_b != [OWNER_B_NEAR, OWNER_B_FAR]
	):
		return _error("view_b_owners_unexpected", view_b)
	for reference_id: Variant in view_a["reference_ids"]:
		if view_b["reference_ids"].has(reference_id):
			return _error("views_share_a_reference", {
				"view_a": view_a["reference_ids"],
				"view_b": view_b["reference_ids"]
			})

	# 4. Both views still resolve to the same page set — that is what makes
	#    requirement 1 meaningful rather than trivially true.
	if (
		view_a["page_ids"] != view_b["page_ids"]
		or view_a["page_ids"].size() != 2
	):
		return _error("views_do_not_share_the_page_set", {
			"view_a": view_a["page_ids"],
			"view_b": view_b["page_ids"]
		})

	# 5. Distinct overlap streams.
	if view_a["stream_signature"] == view_b["stream_signature"]:
		return _error("views_produced_identical_streams", {
			"view_a": view_a["stream"],
			"view_b": view_b["stream"]
		})
	for view: Dictionary in [view_a, view_b]:
		var stream: Dictionary = view["stream"]
		if (
			int(stream.get("requested_pairs", 0)) <= 0
			or int(stream.get("admitted_pairs", -1))
			!= int(stream.get("requested_pairs", -2))
			or int(stream.get("emitted_pairs", -1))
			!= int(stream.get("admitted_pairs", -2))
			or int(stream.get("dropped_pairs", -1)) != 0
			or int(stream.get("flags", -1)) != 0
		):
			return _error("view_stream_not_whole", view)

	# 6. Separate per-view workspaces, and the multi-view branch of the
	#    transition formula actually ran and accounted for the other view.
	if (
		int(view_a["accounted_workspace_bytes"]) <= 0
		or int(view_b["accounted_workspace_bytes"]) <= 0
	):
		return _error("view_workspace_accounting_missing", {
			"view_a": view_a,
			"view_b": view_b
		})
	# The multi-view branch of the transition formula is proven in the
	# `replacement` stage, because a first commit creates no transition.

	# 7. Separate generations.
	if (
		int(view_a["selection_generation"])
		== int(view_b["selection_generation"])
	):
		return _error("views_share_a_selection_generation", {
			"view_a": view_a,
			"view_b": view_b
		})

	_comparison_evidence = {
		"resident_page_count_equal_to_one_view": true,
		"resident_bytes_equal_to_one_view": true,
		"page_identity_table_identical": true,
		"shared_pages_counted_once": content_identities.size(),
		"views_share_page_set": true,
		"views_have_disjoint_references": true,
		"views_have_distinct_streams": true,
		"views_have_distinct_generations": true,
		"view_a_workspace_bytes": int(
			view_a["accounted_workspace_bytes"]
		),
		"view_b_workspace_bytes": int(
			view_b["accounted_workspace_bytes"]
		)
	}
	_stage = "replacement"
	return {}

# --- stage: teardown ------------------------------------------------------

# --- stage: prove the multi-view branch of the budget formula -------------

func _advance_replacement() -> Dictionary:
	if not _replacement_requested:
		# Shrink view A to its near reference only. No page is admitted or
		# freed: the far page stays resident because view B still references
		# it, which is exactly the shared-immutable-page semantics.
		var near_node: ReferenceNode = _references[0]
		var far_node: ReferenceNode = _references[1]
		far_node.selected_views[VIEW_A_ID] = false
		far_node.selection_generations[VIEW_A_ID] = (
			SELECTION_GENERATION_A_REPLACEMENT
		)
		near_node.selection_generations[VIEW_A_ID] = (
			SELECTION_GENERATION_A_REPLACEMENT
		)
		var dirty: Dictionary = _registry.mark_selection_dirty(near_node)
		if not bool(dirty.get("changed", false)):
			return _error("replacement_selection_dirty_rejected", dirty)
		_replacement_requested = true
		return {}

	var rendered := _render_view(VIEW_A_ID, VIEW_A_GENERATION)
	if not rendered.is_empty():
		var validation := _validate_render_targets(rendered, VIEW_A_ID)
		if not validation.is_empty():
			return validation
	# Keep view B alive across view A's transition so it stays a committed
	# steady view for the formula.
	_render_view(VIEW_B_ID, VIEW_B_GENERATION)

	var transition: Dictionary = _cache.get_transition_snapshot()
	if bool(transition.get("active", false)):
		return {}
	# The measurement is read from the settled transition. Sampling the active
	# one is unreliable: this replacement admits no new page, so it can reserve,
	# switch and settle entirely between two probe ticks.
	var last_transition: Dictionary = transition.get("last", {})
	if String(last_transition.get("view_identity", "")) != VIEW_A_ID:
		return {}
	if String(last_transition.get("stage", "")) != "settled":
		return {}
	_replacement_measurement = (
		last_transition.get("measurement", {}) as Dictionary
	).duplicate(true)
	if _replacement_measurement.is_empty():
		return _error(
			"replacement_transition_measurement_missing",
			last_transition
		)

	var committed_a = _cache.get_committed_view_state(VIEW_A_ID)
	var committed_b = _cache.get_committed_view_state(VIEW_B_ID)
	if (
		committed_a == null
		or committed_b == null
		or committed_a.selection_generation
			!= SELECTION_GENERATION_A_REPLACEMENT
		or committed_b.selection_generation != SELECTION_GENERATION_B
	):
		return {}

	var existing: Array = _replacement_measurement.get(
		"existing_per_view_workspaces",
		[]
	)
	if existing.size() != 1:
		return _error(
			"existing_per_view_workspace_branch_not_exercised",
			_replacement_measurement
		)
	var existing_entry: Dictionary = existing[0]
	var view_b_workspace := int(
		_comparison_evidence.get("view_b_workspace_bytes", -1)
	)
	# Both views carry the same workspace byte count here, so bytes alone would
	# not distinguish view B from view A's outgoing workspace. The identity is
	# what makes the assertion unambiguous.
	var expected_identity := "steady-view-%s-g%d" % [
		VIEW_B_ID.sha256_text(),
		VIEW_B_GENERATION
	]
	if String(existing_entry.get("identity", "")) != expected_identity:
		return _error("existing_per_view_workspace_identity_mismatch", {
			"existing": existing_entry,
			"expected_identity": expected_identity
		})
	if int(existing_entry.get("bytes", 0)) != view_b_workspace:
		return _error("existing_per_view_workspace_bytes_mismatch", {
			"existing": existing_entry,
			"expected_view_b_workspace_bytes": view_b_workspace
		})

	var capture_b := _capture_view(VIEW_B_ID, VIEW_B_GENERATION)
	if capture_b.has("reason"):
		return capture_b
	_replacement_evidence = {
		"view_a_selection_generation": int(
			committed_a.selection_generation
		),
		"view_b_selection_generation_unchanged": int(
			committed_b.selection_generation
		),
		"existing_per_view_workspace_entries": existing.size(),
		"existing_per_view_workspace_bytes": int(
			existing_entry.get("bytes", 0)
		),
		"existing_per_view_workspace_identity": String(
			existing_entry.get("identity", "")
		),
		"matches_view_b_workspace_bytes": true,
		"outgoing_per_view_workspace_bytes": int(
			(
				_replacement_measurement.get(
					"outgoing_per_view_workspace",
					{}
				) as Dictionary
			).get("bytes", -1)
		),
		"replacement_per_view_workspace_bytes": int(
			(
				(
					_replacement_measurement.get(
						"replacement_per_view_workspaces",
						[]
					) as Array
				)[0] as Dictionary
			).get("bytes", -1)
		),
		"view_b_stream_after_replacement": capture_b["stream"],
		"transition_settled_stage": String(
			(transition.get("last", {}) as Dictionary).get("stage", "")
		)
	}
	_stage = "teardown"
	return {}

func _advance_teardown() -> Dictionary:
	for reference: ReferenceNode in _references:
		_registry.unregister_reference(reference)
	_references.clear()
	# Drain both views through the production path before shutdown so the
	# empty-selection commit happens for each view rather than being skipped.
	_render_view(VIEW_A_ID, VIEW_A_GENERATION)
	_render_view(VIEW_B_ID, VIEW_B_GENERATION)
	_cache.shutdown()
	_stage = "await_terminal"
	return {}

# Shutdown drains real asynchronous retirement completions, so terminal zero
# cannot be asserted in the same tick that requested it. Poll until the native
# runtime reports `destroyed`, exactly like the existing lifecycle probes.
func _advance_await_terminal() -> Dictionary:
	_cache.poll_native_runtime()
	var residency: Dictionary = _cache.get_residency_snapshot()
	var native: Dictionary = residency.get("native_snapshot", {})
	if String(native.get("phase", "")) != "destroyed":
		return {}
	_teardown_evidence = {
		"phase": String(native.get("phase", "")),
		"page_count": int(residency.get("page_count", -1)),
		"committed_view_a": (
			_cache.get_committed_view_state(VIEW_A_ID) != null
		),
		"committed_view_b": (
			_cache.get_committed_view_state(VIEW_B_ID) != null
		),
		"native_page_count": int(native.get("page_count", -1)),
		"physical_resident_page_count": int(
			native.get("physical_resident_page_count", -1)
		),
		"physical_retiring_page_count": int(
			native.get("physical_retiring_page_count", -1)
		),
		"pending_completion_proofs": int(
			native.get("pending_completion_proofs", -1)
		),
		"terminal_zero": bool(native.get("terminal_zero", false))
	}
	if (
		_teardown_evidence["page_count"] != 0
		or bool(_teardown_evidence["committed_view_a"])
		or bool(_teardown_evidence["committed_view_b"])
		or _teardown_evidence["physical_resident_page_count"] != 0
		or _teardown_evidence["physical_retiring_page_count"] != 0
		or _teardown_evidence["pending_completion_proofs"] != 0
		or not bool(_teardown_evidence["terminal_zero"])
	):
		return _error("teardown_not_terminal_zero", _teardown_evidence)
	return {"result": _teardown_evidence}

# --- helpers --------------------------------------------------------------

func _validate_render_targets(
	rendered: Dictionary,
	view_identity: String
) -> Dictionary:
	var color_rid: RID = rendered.get("color_alpha_texture", RID())
	var depth_rid: RID = rendered.get("depth_texture", RID())
	if not color_rid.is_valid() or not depth_rid.is_valid():
		return _error("invalid_render_targets", {
			"view_identity": view_identity,
			"rendered": rendered
		})
	return {}

func _capture_view(
	view_identity: String,
	view_generation: int
) -> Dictionary:
	var active: Dictionary = _registry.build_active_reference_list(
		view_identity,
		view_generation
	)
	if not bool(active.get("accepted", false)):
		return _error("active_list_rejected", {
			"view_identity": view_identity,
			"active": active
		})
	var state = _cache.get_committed_view_state(view_identity)
	if state == null:
		return _error("committed_view_state_missing", {
			"view_identity": view_identity
		})
	var stream: Dictionary = _cache.collect_stream(state)
	var owner_identities: Array = []
	var reference_ids: Array = []
	var page_ids: Dictionary = {}
	for reference_value: Variant in active.get("active_references", []):
		var reference: Dictionary = reference_value
		owner_identities.push_back(String(reference["owner_identity"]))
		reference_ids.push_back(int(reference["reference_id"]))
		page_ids[int(reference["page_id"])] = true
	owner_identities.sort()
	reference_ids.sort()
	var sorted_page_ids: Array = page_ids.keys()
	sorted_page_ids.sort()
	return {
		"view_identity": view_identity,
		"view_generation": view_generation,
		"selection_generation": int(state.selection_generation),
		"owner_identities": owner_identities,
		"reference_ids": reference_ids,
		"page_ids": sorted_page_ids,
		"accounted_workspace_bytes": int(
			state.accounted_workspace_bytes
		),
		"workspace_accounting": state.workspace_accounting.duplicate(
			true
		),
		"stream": _stream_summary(stream),
		"stream_signature": _stream_signature(stream)
	}

func _stream_summary(stream: Dictionary) -> Dictionary:
	return {
		"requested_pairs": int(stream.get("requested_pairs", -1)),
		"admitted_pairs": int(stream.get("admitted_pairs", -1)),
		"emitted_pairs": int(stream.get("emitted_pairs", -1)),
		"dropped_pairs": int(stream.get("dropped_pairs", -1)),
		"flags": int(stream.get("flags", -1)),
		"visible_splats": int(stream.get("visible_splats", -1)),
		"pair_capacity": int(stream.get("pair_capacity", -1)),
		"entry_count": (stream.get("entries", []) as Array).size()
	}

func _stream_signature(stream: Dictionary) -> String:
	# The signature covers the ordered
	# (screen_bin_id, ordered_depth, page_id, point_index) tuples, so two
	# views that differ only by camera still produce different values.
	var parts: Array = []
	for entry_value: Variant in (stream.get("entries", []) as Array):
		var entry: Dictionary = entry_value
		parts.push_back("%d:%d:%d:%d:%d" % [
			int(entry.get("screen_bin_id", -1)),
			int(entry.get("ordered_depth", -1)),
			int(entry.get("page_id", -1)),
			int(entry.get("point_index", -1)),
			int(entry.get("logical_splat_id", -1))
		])
	return "\n".join(parts).sha256_text()

func _page_identity_table(native: Dictionary) -> Array:
	var table: Array = []
	for entry_value: Variant in (native.get("page_table", []) as Array):
		var entry: Dictionary = entry_value
		table.push_back({
			"content_identity": String(
				entry.get("content_identity", "")
			),
			"content_hash": String(entry.get("content_hash", "")),
			"generation": int(entry.get("generation", -1)),
			"class_bytes": int(entry.get("class_bytes", -1)),
			"physical_bytes": int(entry.get("physical_bytes", -1)),
			"virtual_offset_bytes": int(
				entry.get("virtual_offset_bytes", -1)
			)
		})
	table.sort_custom(_page_identity_less)
	return table

func _page_identity_less(
	left: Dictionary,
	right: Dictionary
) -> bool:
	return (
		String(left["content_identity"])
		< String(right["content_identity"])
	)

func _add_reference(
	owner_identity: String,
	resource: Resource,
	node_transform: Transform3D,
	view_identity: String,
	selection_generation: int
) -> void:
	var node := ReferenceNode.new()
	node.owner_identity = owner_identity
	node.gaussian = resource
	node.selected_views = {view_identity: true}
	node.selection_generations = {
		view_identity: selection_generation
	}
	add_child(node)
	node.transform = node_transform
	_references.push_back(node)
	_registry.register_reference(node)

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
				"single_view": _single_view_evidence,
				"two_view": _two_view_evidence,
				"comparison": _comparison_evidence,
				"replacement": _replacement_evidence,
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
		"[gdspatial-gaussian-multiview] FAIL %s %s" % [
			reason,
			JSON.stringify(detail)
		]
	)
	get_tree().quit(1)
