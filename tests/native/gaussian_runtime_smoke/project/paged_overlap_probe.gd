extends Node3D

const GaussianResourceScript := preload(
	"res://addons/gdgs/runtime/resources/gaussian_resource.gd"
)
const WorldRegistryScript := preload(
	"res://addons/gdgs/runtime/render/gaussian_world_registry.gd"
)
const PagedCacheScript := preload(
	"res://addons/gdgs/runtime/render/gaussian_paged_gpu_state_cache.gd"
)
const PagedRendererScript := preload(
	"res://addons/gdgs/runtime/render/gaussian_paged_renderer.gd"
)
const PagedCapacity := preload(
	"res://addons/gdgs/runtime/render/gaussian_paged_projection_capacity.gd"
)

const VIEW_ID := "dg5b-paged-overlap-view"
const VIEW_GENERATION := 1
const TEXTURE_SIZE := Vector2i(64, 64)
const ATOMIC_WORKSPACE_BUDGET_BYTES := 18_608
const ORACLE_CAPTURE_COUNT := 3
const EXPECTED_VIEW_DEPTHS := {
	"standalone-owner": 3.0,
	"tileset-a": 4.0,
	"tileset-b": 4.0
}

class ReferenceNode:
	extends Node3D

	var gaussian: Resource
	var source_kind := "standalone"
	var owner_identity := ""
	var selected := true
	var selection_generation := 0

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
var _projection := Projection.create_perspective(
	60.0,
	1.0,
	0.1,
	100.0
)
var _stage := "render"
var _render_step_pending := false
var _frame_count := 0
var _rendered_frames := 0
var _baseline_evidence: Dictionary = {}
var _overflow_evidence: Dictionary = {}
var _after_remove_evidence: Dictionary = {}
var _oracle_signatures: Array[String] = []
var _oracle_captures: Array[Dictionary] = []

func _ready() -> void:
	if (
		_cache.set_workspace_budget_bytes(
			ATOMIC_WORKSPACE_BUDGET_BYTES
		) != OK
	):
		_fail("workspace_budget_rejected", {})
		return
	_add_reference(
		"standalone",
		"standalone-owner",
		[
			Vector3(0.0, 0.0, -3.0),
			Vector3(0.0, 0.0, -3.0)
		],
		Vector3(1.0, 0.2, 0.1)
	)
	# Register B before A so active owner ordering and page-ID ordering
	# disagree. Equal-depth entries must therefore use the page-ID key,
	# not projection/input order, as the deterministic tie break.
	_add_reference(
		"tileset",
		"tileset-b",
		[Vector3(0.0, 0.0, -4.0)],
		Vector3(0.2, 0.1, 1.0)
	)
	_add_reference(
		"tileset",
		"tileset-a",
		[Vector3(0.0, 0.0, -4.0)],
		Vector3(0.1, 1.0, 0.2)
	)

func _process(_delta: float) -> void:
	_frame_count += 1
	if _frame_count > 900:
		_fail("timeout", _cache.get_residency_snapshot())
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
		"render":
			var rendered: Dictionary = _renderer.render_for_compositor(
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
			if rendered.is_empty():
				return {}
			var color_rid: RID = rendered.get(
				"color_alpha_texture",
				RID()
			)
			var depth_rid: RID = rendered.get(
				"depth_texture",
				RID()
			)
			if not color_rid.is_valid() or not depth_rid.is_valid():
				return _error("invalid_render_targets", rendered)
			_rendered_frames += 1
			if _rendered_frames >= 2:
				_stage = "collect"

		"collect":
			var active: Dictionary = (
				_registry.build_active_reference_list(
					VIEW_ID,
					VIEW_GENERATION
				)
			)
			var state = _cache.get_or_create_view_state(
				active,
				TEXTURE_SIZE
			)
			var stream: Dictionary = _cache.collect_stream(state)
			var ranges: Dictionary = (
				_cache.collect_projection_ranges(state)
			)
			var validation := _validate_stream(
				active,
				stream,
				ranges,
				3,
				3,
				2,
				4
			)
			if validation.has("reason"):
				return validation
			var oracle: Dictionary = validation.get("oracle", {})
			var signature := String(oracle.get("signature", ""))
			if signature.is_empty():
				return _error("empty_cpu_oracle_signature", oracle)
			if (
				not _oracle_signatures.is_empty()
				and signature != _oracle_signatures[0]
			):
				return _error(
					"nondeterministic_oracle_capture",
					{
						"first": _oracle_signatures[0],
						"current": signature,
						"capture_index": _oracle_signatures.size()
					}
				)
			_oracle_signatures.push_back(signature)
			_oracle_captures.push_back(
				oracle.get("summary", {}).duplicate(true)
			)
			if _oracle_signatures.size() < ORACLE_CAPTURE_COUNT:
				_stage = "render"
				return {"oracle_repeat": true}
			var residency: Dictionary = _cache.get_residency_snapshot()
			var residency_validation := _validate_residency(
				residency,
				3,
				3,
				960,
				960
			)
			if not residency_validation.is_empty():
				return residency_validation
			return {
				"add_overflow_reference": true,
				"baseline": {
					"active": active,
					"stream": stream,
					"projection_ranges": ranges,
					"oracle_captures": _oracle_captures,
					"oracle_signature": _oracle_signatures[0],
					"residency": residency
				}
			}

		"render_overflow":
			var rendered: Dictionary = _renderer.render_for_compositor(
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
			if rendered.is_empty():
				return {}
			var admission: Dictionary = rendered.get(
				"admission",
				{}
			)
			if (
				String(admission.get("error_id", ""))
					!= "GDGS_PAIR_CAPACITY_EXCEEDED"
			):
				return {}
			if (
				not bool(
					rendered.get(
						"retained_previous_submission",
						false
					)
				)
				or not bool(
					admission.get(
						"retained_previous_submission",
						false
					)
				)
				or int(admission.get("requested_pairs", -1)) != 20
				or int(admission.get("admitted_pairs", -1)) != 0
				or int(admission.get("emitted_pairs", -1)) != 0
				or int(admission.get("rejected_pairs", -1)) != 20
				or int(admission.get("pair_capacity", -1)) != 16
			):
				return _error(
					"atomic_overflow_contract",
					rendered
				)
			var committed = _cache.get_committed_view_state(VIEW_ID)
			var retained_stream: Dictionary = (
				_cache.collect_stream(committed)
			)
			if (
				int(retained_stream.get("requested_pairs", -1)) != 16
				or int(retained_stream.get("admitted_pairs", -1))
					!= 16
				or int(retained_stream.get("emitted_pairs", -1))
					!= 16
				or int(retained_stream.get("dropped_pairs", -1))
					!= 0
			):
				return _error(
					"prior_complete_stream_changed",
					retained_stream
				)
			var snapshot := _cache.get_residency_snapshot()
			if (
				int(snapshot.get("page_count", -1)) != 4
				or int(snapshot.get("view_count", -1)) != 1
				or int(snapshot.get("candidate_view_count", -1))
					!= 0
				or int(
					snapshot.get(
						"atomic_group_rejection_count",
						0
					)
				) < 1
			):
				return _error(
					"atomic_overflow_state",
					snapshot
				)
			return {
				"remove_overflow_reference": true,
				"overflow": {
					"rendered": rendered,
					"retained_stream": retained_stream,
					"residency": snapshot
				}
			}

		"render_recover":
			var rendered: Dictionary = _renderer.render_for_compositor(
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
			if (
				rendered.is_empty()
				or bool(
					rendered.get(
						"retained_previous_submission",
						true
					)
				)
				or not bool(
					(rendered.get("admission", {}) as Dictionary)
						.get("accepted", false)
				)
			):
				return {}
			var snapshot := _cache.get_residency_snapshot()
			var native: Dictionary = snapshot.get(
				"native_snapshot",
				{}
			)
			if (
				int(snapshot.get("retiring_page_count", -1)) == 0
				and int(
					native.get(
						"physical_retiring_page_count",
						-1
					)
				) == 0
				and int(snapshot.get("page_count", -1)) == 3
			):
				return {
					"remove_reference": true,
					"recovered": snapshot
				}

		"render_after_remove":
			var rendered: Dictionary = _renderer.render_for_compositor(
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
			if (
				rendered.is_empty()
				or bool(
					rendered.get(
						"retained_previous_submission",
						true
					)
				)
				or not bool(
					(rendered.get("admission", {}) as Dictionary)
						.get("accepted", false)
				)
			):
				return {}
			var snapshot: Dictionary = _cache.get_residency_snapshot()
			var native: Dictionary = snapshot.get(
				"native_snapshot",
				{}
			)
			if (
				int(snapshot.get("retiring_page_count", -1)) == 0
				and int(
					native.get(
						"physical_retiring_page_count",
						-1
					)
				) == 0
			):
				_stage = "collect_after_remove"

		"collect_after_remove":
			var active: Dictionary = (
				_registry.build_active_reference_list(
					VIEW_ID,
					VIEW_GENERATION
				)
			)
			var state = _cache.get_or_create_view_state(
				active,
				TEXTURE_SIZE
			)
			var stream: Dictionary = _cache.collect_stream(state)
			var ranges: Dictionary = (
				_cache.collect_projection_ranges(state)
			)
			var validation := _validate_stream(
				active,
				stream,
				ranges,
				2,
				2,
				1,
				3
			)
			if validation.has("reason"):
				return validation
			var residency: Dictionary = _cache.get_residency_snapshot()
			var residency_validation := _validate_residency(
				residency,
				2,
				4,
				720,
				1200
			)
			if not residency_validation.is_empty():
				return residency_validation
			_cache.shutdown()
			_stage = "shutdown"
			return {
				"progress": {
					"after_remove_active": active,
					"after_remove_stream": stream,
					"after_remove_projection_ranges": ranges,
					"after_remove_oracle": validation.get(
						"oracle",
						{}
					),
					"after_remove_residency": residency
				}
			}

		"shutdown":
			_cache.poll_native_runtime()
			var snapshot: Dictionary = _cache.get_residency_snapshot()
			var native: Dictionary = snapshot.get(
				"native_snapshot",
				{}
			)
			if String(native.get("phase", "")) != "destroyed":
				return {}
			if (
				not bool(native.get("terminal_zero", false))
				or int(native.get("active_pages", -1)) != 0
				or int(native.get("quarantined_pages", -1)) != 0
				or int(
					native.get(
						"physical_resident_page_count",
						-1
					)
				) != 0
				or int(
					native.get(
						"physical_retiring_page_count",
						-1
					)
				) != 0
			):
				return _error("terminal_not_zero", native)
			_stage = "done"
			return {"result": native}
	return {}

func _validate_stream(
	active: Dictionary,
	stream: Dictionary,
	projection_ranges: Dictionary,
	expected_reference_count: int,
	expected_page_count: int,
	expected_tileset_count: int,
	expected_splat_count: int
) -> Dictionary:
	if (
		int(active.get("active_reference_count", -1))
			!= expected_reference_count
		or int(active.get("active_page_count", -1))
			!= expected_page_count
		or int(active.get("standalone_reference_count", -1)) != 1
		or int(active.get("tileset_reference_count", -1))
			!= expected_tileset_count
		or int(active.get("logical_splat_count", -1))
			!= expected_splat_count
	):
		return _error("active_reference_shape", active)
	if (
		int(stream.get("layout_version", -1))
			!= PagedCapacity.WORKSPACE_LAYOUT_VERSION
		or int(stream.get("resident_splats", -1))
			!= expected_splat_count
		or int(stream.get("visible_splats", -1))
			!= expected_splat_count
		or int(stream.get("requested_pairs", 0)) <= 0
		or int(stream.get("emitted_pairs", 0))
			!= int(stream.get("requested_pairs", -1))
		or int(stream.get("dropped_pairs", -1)) != 0
		or int(stream.get("flags", -1)) != 0
	):
		return _error("stream_accounting", stream)
	var entries: Array = stream.get("entries", [])
	if entries.size() != int(stream.get("emitted_pairs", -1)):
		return _error("stream_readback_size", stream)

	var oracle := _build_cpu_oracle(
		active,
		projection_ranges,
		expected_page_count,
		expected_splat_count
	)
	if not bool(oracle.get("valid", false)):
		return _error("cpu_oracle_invalid", oracle)
	var expected_entries: Array = oracle.get("entries", [])
	if expected_entries.size() != entries.size():
		return _error(
			"cpu_oracle_entry_count",
			{
				"expected": expected_entries.size(),
				"actual": entries.size(),
				"oracle": oracle
			}
		)
	var fields := [
		"screen_bin_id",
		"ordered_depth",
		"page_id",
		"point_index",
		"logical_splat_id"
	]
	for index in entries.size():
		var expected: Dictionary = expected_entries[index]
		var actual: Dictionary = entries[index]
		for field: String in fields:
			if int(actual.get(field, -1)) != int(expected[field]):
				return _error(
					"cpu_oracle_entry_mismatch",
					{
						"entry_index": index,
						"field": field,
						"expected": expected,
						"actual": actual
					}
				)
	return {
		"valid": true,
		"oracle": {
			"signature": oracle["signature"],
			"summary": oracle["summary"]
		}
	}

func _build_cpu_oracle(
	active: Dictionary,
	projection_ranges: Dictionary,
	expected_page_count: int,
	expected_splat_count: int
) -> Dictionary:
	var ranges: Array = projection_ranges.get("ranges", [])
	if (
		int(projection_ranges.get("range_count", -1))
			!= expected_splat_count
		or int(projection_ranges.get("valid_count", -1))
			!= expected_splat_count
		or ranges.size() != expected_splat_count
	):
		return {
			"valid": false,
			"reason": "projection_range_shape",
			"projection_ranges": projection_ranges
		}
	var grid_result := PagedCapacity.checked_bin_grid(TEXTURE_SIZE)
	if not bool(grid_result.get("valid", false)):
		return {
			"valid": false,
			"reason": "invalid_oracle_grid",
			"grid": grid_result
		}
	var grid: Vector2i = grid_result["grid"]
	var references_by_splat: Dictionary = {}
	var expected_pages: Dictionary = {}
	var active_page_order := PackedInt64Array()
	for reference: Dictionary in active["active_references"]:
		var page_id := int(reference["page_id"])
		var output_base := int(reference["output_base"])
		var point_count := int(reference["point_count"])
		expected_pages[page_id] = true
		active_page_order.push_back(page_id)
		for point_index in point_count:
			references_by_splat[output_base + point_index] = {
				"reference": reference,
				"point_index": point_index
			}
	if (
		expected_pages.size() != expected_page_count
		or references_by_splat.size() != expected_splat_count
	):
		return {
			"valid": false,
			"reason": "oracle_reference_shape",
			"expected_pages": expected_pages,
			"references_by_splat": references_by_splat
		}

	var expected_entries: Array[Dictionary] = []
	var pages_by_bin: Dictionary = {}
	var depth_groups: Dictionary = {}
	var page_groups: Dictionary = {}
	for range_value: Variant in ranges:
		var range_data: Dictionary = range_value
		var logical_splat_id := int(
			range_data.get("logical_splat_id", -1)
		)
		if not references_by_splat.has(logical_splat_id):
			return {
				"valid": false,
				"reason": "unknown_logical_splat",
				"range": range_data
			}
		var reference_slot: Dictionary = (
			references_by_splat[logical_splat_id]
		)
		var reference: Dictionary = reference_slot["reference"]
		var owner_identity := String(reference["owner_identity"])
		if not EXPECTED_VIEW_DEPTHS.has(owner_identity):
			return {
				"valid": false,
				"reason": "unknown_oracle_owner",
				"owner_identity": owner_identity
			}
		var expected_depth_bits := _float32_bits(
			float(EXPECTED_VIEW_DEPTHS[owner_identity])
		)
		var page_id := int(reference["page_id"])
		var point_index := int(reference_slot["point_index"])
		if (
			(int(range_data.get("status", 0)) & 1) == 0
			or int(range_data.get("page_id", -1)) != page_id
			or int(range_data.get("point_index", -1))
				!= point_index
			or int(range_data.get("ordered_depth", -1))
				!= expected_depth_bits
		):
			return {
				"valid": false,
				"reason": "projection_range_identity_or_depth",
				"owner_identity": owner_identity,
				"expected_depth_bits": expected_depth_bits,
				"range": range_data
			}
		var bounds: PackedInt64Array = range_data.get(
			"bounds",
			PackedInt64Array()
		)
		if (
			bounds.size() != 4
			or bounds[0] < 0
			or bounds[1] < 0
			or bounds[2] > grid.x
			or bounds[3] > grid.y
			or bounds[2] <= bounds[0]
			or bounds[3] <= bounds[1]
		):
			return {
				"valid": false,
				"reason": "projection_range_bounds",
				"range": range_data,
				"grid": grid
			}
		var expected_requested := int(
			(bounds[2] - bounds[0])
			* (bounds[3] - bounds[1])
		)
		if int(range_data.get("requested_pairs", -1)) != expected_requested:
			return {
				"valid": false,
				"reason": "projection_range_pair_count",
				"expected_requested": expected_requested,
				"range": range_data
			}
		for y in range(int(bounds[1]), int(bounds[3])):
			for x in range(int(bounds[0]), int(bounds[2])):
				var bin_id := y * grid.x + x
				var entry := {
					"screen_bin_id": bin_id,
					"ordered_depth": expected_depth_bits,
					"page_id": page_id,
					"point_index": point_index,
					"logical_splat_id": logical_splat_id
				}
				expected_entries.push_back(entry)
				if not pages_by_bin.has(bin_id):
					pages_by_bin[bin_id] = {}
				pages_by_bin[bin_id][page_id] = true
				var depth_group := "%d:%d" % [
					bin_id,
					expected_depth_bits
				]
				if not depth_groups.has(depth_group):
					depth_groups[depth_group] = {
						"entry_count": 0,
						"pages": {}
					}
				depth_groups[depth_group]["entry_count"] += 1
				depth_groups[depth_group]["pages"][page_id] = true
				var page_group := "%s:%d" % [
					depth_group,
					page_id
				]
				if not page_groups.has(page_group):
					page_groups[page_group] = {}
				page_groups[page_group][point_index] = true

	for bin_id: Variant in pages_by_bin:
		if (
			(pages_by_bin[bin_id] as Dictionary).size()
				!= expected_page_count
		):
			return {
				"valid": false,
				"reason": "occupied_bin_not_common",
				"bin_id": bin_id,
				"pages": pages_by_bin[bin_id],
				"expected_pages": expected_pages
			}

	expected_entries.sort_custom(_oracle_entry_less)
	var signature_parts := PackedStringArray()
	for entry: Dictionary in expected_entries:
		signature_parts.push_back("%d:%d:%d:%d:%d" % [
			int(entry["screen_bin_id"]),
			int(entry["ordered_depth"]),
			int(entry["page_id"]),
			int(entry["point_index"]),
			int(entry["logical_splat_id"])
		])
	var depth_tie_group_count := 0
	for group_value: Variant in depth_groups.values():
		var group: Dictionary = group_value
		if (
			int(group["entry_count"]) > 1
			and (group["pages"] as Dictionary).size() > 1
		):
			depth_tie_group_count += 1
	var point_tie_group_count := 0
	for points_value: Variant in page_groups.values():
		if (points_value as Dictionary).size() > 1:
			point_tie_group_count += 1
	if (
		expected_page_count >= 3
		and (
			depth_tie_group_count == 0
			or point_tie_group_count == 0
			or _is_monotonic_page_order(active_page_order)
		)
	):
		return {
			"valid": false,
			"reason": "tie_break_fixture_not_exercised",
			"depth_tie_group_count": depth_tie_group_count,
			"point_tie_group_count": point_tie_group_count,
			"active_page_order": active_page_order
		}
	return {
		"valid": true,
		"entries": expected_entries,
		"signature": "|".join(signature_parts),
		"summary": {
			"compared_entry_count": expected_entries.size(),
			"occupied_bin_count": pages_by_bin.size(),
			"all_occupied_bins_common": true,
			"expected_page_count": expected_page_count,
			"depth_tie_group_count": depth_tie_group_count,
			"point_tie_group_count": point_tie_group_count,
			"active_page_order": active_page_order,
			"input_order_differs_from_page_order":
				not _is_monotonic_page_order(active_page_order)
		}
	}

func _oracle_entry_less(left: Dictionary, right: Dictionary) -> bool:
	return PagedCapacity.logical_key_less(
		PagedCapacity.logical_key(
			int(left["screen_bin_id"]),
			int(left["ordered_depth"]),
			int(left["page_id"]),
			int(left["point_index"])
		),
		PagedCapacity.logical_key(
			int(right["screen_bin_id"]),
			int(right["ordered_depth"]),
			int(right["page_id"]),
			int(right["point_index"])
		)
	)

func _float32_bits(value: float) -> int:
	return int(
		PackedFloat32Array([value]).to_byte_array().decode_u32(0)
	)

func _is_monotonic_page_order(page_order: PackedInt64Array) -> bool:
	for index in range(1, page_order.size()):
		if page_order[index] < page_order[index - 1]:
			return false
	return true

func _validate_residency(
	snapshot: Dictionary,
	expected_page_count: int,
	expected_upload_count: int,
	expected_resident_bytes: int,
	expected_uploaded_bytes: int
) -> Dictionary:
	var native: Dictionary = snapshot.get("native_snapshot", {})
	if (
		int(snapshot.get("page_count", -1))
			!= expected_page_count
		or int(snapshot.get("ready_page_count", -1))
			!= expected_page_count
		or int(snapshot.get("uploading_page_count", -1)) != 0
		or int(snapshot.get("resident_bytes", -1))
			!= expected_resident_bytes
		or int(snapshot.get("view_count", -1)) != 1
		or int(native.get("active_pages", -1))
			!= expected_page_count
		or int(native.get("physical_resident_page_count", -1))
			!= expected_page_count
		or int(native.get("physical_attribute_upload_count", -1))
			!= expected_upload_count
		or int(native.get("physical_attribute_upload_bytes", -1))
			!= expected_uploaded_bytes
	):
		return _error("residency_shape", snapshot)
	return {}

func _add_reference(
	source_kind: String,
	owner_identity: String,
	positions: Array[Vector3],
	color: Vector3
) -> void:
	var node := ReferenceNode.new()
	node.source_kind = source_kind
	node.owner_identity = owner_identity
	node.gaussian = _make_resource(positions, color)
	add_child(node)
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
	resource.aabb = AABB(
		positions[0],
		Vector3(0.01, 0.01, 0.01)
	)
	return resource

func _consume_render_step(outcome: Dictionary) -> void:
	_render_step_pending = false
	if outcome.has("reason"):
		_fail(
			String(outcome["reason"]),
			outcome.get("detail", {})
		)
		return
	if bool(outcome.get("add_overflow_reference", false)):
		_baseline_evidence = outcome.get("baseline", {})
		_add_reference(
			"tileset",
			"tileset-overflow",
			[Vector3(0.0, 0.0, -6.0)],
			Vector3(0.7, 0.4, 0.2)
		)
		_stage = "render_overflow"
		return
	if bool(outcome.get("remove_overflow_reference", false)):
		_overflow_evidence = outcome.get("overflow", {})
		_registry.unregister_reference(_references[3])
		_stage = "render_recover"
		return
	if bool(outcome.get("remove_reference", false)):
		_overflow_evidence["recovered"] = outcome.get(
			"recovered",
			{}
		)
		_registry.unregister_reference(_references[2])
		_stage = "render_after_remove"
		return
	if outcome.has("progress"):
		_after_remove_evidence = outcome["progress"]
		return
	if outcome.has("result"):
		print(
			"[gdspatial-gaussian-paged-overlap] PASS ",
			JSON.stringify({
				"baseline": _baseline_evidence,
				"atomic_overflow": _overflow_evidence,
				"after_remove": _after_remove_evidence,
				"final": outcome["result"]
			})
		)
		get_tree().quit(0)

func _error(
	reason: String,
	detail: Variant = {}
) -> Dictionary:
	return {
		"reason": reason,
		"detail": detail
	}

func _fail(reason: String, detail: Variant) -> void:
	push_error(
		"[gdspatial-gaussian-paged-overlap] FAIL %s %s" % [
			reason,
			JSON.stringify(detail)
		]
	)
	get_tree().quit(1)
