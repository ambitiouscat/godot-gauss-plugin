extends RefCounted

const MACRO_SIZE := 16
const RECORD_STRIDE_BYTES := 16
const MAX_VIEW_DIMENSION := 32768
const MAX_TARGET_COUNT := 8
const MAX_RECORD_STRIDE_BYTES := 4096
const MAX_BUDGET_CEILING_BYTES := 1 << 40

const OCCLUDED := "OCCLUDED"
const INVALID_POLICY := "INVALID_POLICY"
const INVALID_SOURCE := "INVALID_SOURCE"
const UNSUPPORTED_BOUND := "UNSUPPORTED_BOUND"
const INVALID_QUERY := "INVALID_QUERY"
const OUTSIDE_VIEWPORT := "OUTSIDE_VIEWPORT"
const NEAR_PLANE := "NEAR_PLANE"
const PARTIAL_EDGE_CELL := "PARTIAL_EDGE_CELL"
const UNCOVERED_CELL := "UNCOVERED_CELL"
const UNCOVERED_PIXEL := "UNCOVERED_PIXEL"
const INSUFFICIENT_DEPTH_MARGIN := "INSUFFICIENT_DEPTH_MARGIN"


static func assertions() -> Array[Dictionary]:
	var checks: Array[Dictionary] = []
	var layout := checked_layout(
		Vector2i(1920, 1080),
		3,
		RECORD_STRIDE_BYTES,
		1024 * 1024
	)
	_append(
		checks,
		bool(layout.get("accepted", false))
			and layout.get("grid_size", Vector2i.ZERO) == Vector2i(120, 68)
			and int(layout.get("cell_count_per_target", 0)) == 8160
			and int(layout.get("total_bytes", 0)) == 391680,
		"16x16 coverage-depth grid has the frozen 1920x1080 three-target byte bound"
	)
	var denied_layout := checked_layout(
		Vector2i(1920, 1080),
		3,
		RECORD_STRIDE_BYTES,
		391679
	)
	_append(
		checks,
		not bool(denied_layout.get("accepted", true))
			and String(denied_layout.get("reason", "")) == "BUDGET_EXCEEDED",
		"coverage-depth allocation fails closed before exceeding its checked budget"
	)
	var invalid_layout := checked_layout(
		Vector2i(1920, 1080),
		3,
		MAX_RECORD_STRIDE_BYTES + 1,
		1024 * 1024
	)
	_append(
		checks,
		not bool(invalid_layout.get("accepted", true))
			and String(invalid_layout.get("reason", "")) == "INVALID_LAYOUT",
		"coverage-depth layout rejects strides outside its checked multiplication domain"
	)

	var policy := _policy()
	var fixtures := _fixtures(policy)
	var required_categories := {
		"opaque": false,
		"transparent": false,
		"partial_cover": false,
		"interpenetrating": false,
		"near_plane": false,
		"numerical_boundary": false,
	}
	for fixture_value: Variant in fixtures:
		var fixture: Dictionary = fixture_value
		var category := String(fixture["category"])
		if required_categories.has(category):
			required_categories[category] = true
		var source: Dictionary = fixture["source"]
		var grid := build_grid(
			source["size"],
			source["alpha"],
			source["threshold_depth"],
			policy
		)
		var candidate := classify_grid(grid, fixture["query"], policy)
		var oracle := classify_pixel_oracle(
			source["size"],
			source["alpha"],
			source["threshold_depth"],
			fixture["query"],
			policy
		)
		var expected := bool(fixture["occluded"])
		_append(
			checks,
			bool(candidate.get("occluded", false)) == expected
				and bool(oracle.get("occluded", false)) == expected
				and (
					not bool(candidate.get("occluded", false))
					or bool(oracle.get("occluded", false))
				)
				and (
					expected
					or String(candidate.get("reason", ""))
						== String(fixture["candidate_reason"])
				),
			"coverage-depth candidate matches the pixel oracle for %s" % String(
				fixture["id"]
			)
		)
	_append(
		checks,
		not required_categories.values().has(false),
		"occlusion oracle covers opaque, transparent, partial, interpenetrating, near-plane and numerical fixtures"
	)
	return checks


static func checked_layout(
	view_size: Vector2i,
	target_count: int,
	record_stride_bytes: int,
	budget_ceiling_bytes: int
) -> Dictionary:
	if (
		view_size.x <= 0
		or view_size.y <= 0
		or view_size.x > MAX_VIEW_DIMENSION
		or view_size.y > MAX_VIEW_DIMENSION
		or target_count <= 0
		or target_count > MAX_TARGET_COUNT
		or record_stride_bytes <= 0
		or record_stride_bytes > MAX_RECORD_STRIDE_BYTES
		or budget_ceiling_bytes < 0
		or budget_ceiling_bytes > MAX_BUDGET_CEILING_BYTES
	):
		return {"accepted": false, "reason": "INVALID_LAYOUT"}
	var grid_size := Vector2i(
		ceili(float(view_size.x) / float(MACRO_SIZE)),
		ceili(float(view_size.y) / float(MACRO_SIZE))
	)
	var cell_count := grid_size.x * grid_size.y
	var total_bytes := cell_count * target_count * record_stride_bytes
	if total_bytes > budget_ceiling_bytes:
		return {
			"accepted": false,
			"reason": "BUDGET_EXCEEDED",
			"required_bytes": total_bytes,
			"available_bytes": budget_ceiling_bytes,
		}
	return {
		"accepted": true,
		"grid_size": grid_size,
		"cell_count_per_target": cell_count,
		"total_bytes": total_bytes,
	}


static func build_grid(
	view_size: Vector2i,
	alpha: PackedFloat32Array,
	threshold_depth: PackedFloat32Array,
	policy: Dictionary
) -> Dictionary:
	var policy_error := _validate_policy(policy)
	if not policy_error.is_empty():
		return {"accepted": false, "reason": INVALID_POLICY}
	var source_error := _validate_source(
		view_size,
		alpha,
		threshold_depth
	)
	if not source_error.is_empty():
		return {"accepted": false, "reason": INVALID_SOURCE}
	var macro_size := int(policy["macro_size"])
	var grid_size := Vector2i(
		ceili(float(view_size.x) / float(macro_size)),
		ceili(float(view_size.y) / float(macro_size))
	)
	var cells: Array[Dictionary] = []
	cells.resize(grid_size.x * grid_size.y)
	for cell_y: int in range(grid_size.y):
		for cell_x: int in range(grid_size.x):
			var x0 := cell_x * macro_size
			var y0 := cell_y * macro_size
			var x1 := x0 + macro_size
			var y1 := y0 + macro_size
			var valid := x1 <= view_size.x and y1 <= view_size.y
			var maximum_depth := -INF
			if valid:
				for y: int in range(y0, y1):
					for x: int in range(x0, x1):
						var index := y * view_size.x + x
						var pixel_alpha := float(alpha[index])
						var pixel_depth := float(threshold_depth[index])
						if not _pixel_is_occluding(
							pixel_alpha,
							pixel_depth,
							policy
						):
							valid = false
							break
						maximum_depth = maxf(maximum_depth, pixel_depth)
					if not valid:
						break
			var cell_index := cell_y * grid_size.x + cell_x
			cells[cell_index] = {
				"valid": valid,
				"maximum_depth": maximum_depth if valid else INF,
			}
	return {
		"accepted": true,
		"view_size": view_size,
		"macro_size": macro_size,
		"grid_size": grid_size,
		"cells": cells,
	}


static func classify_grid(
	grid: Dictionary,
	query: Dictionary,
	policy: Dictionary
) -> Dictionary:
	if not bool(grid.get("accepted", false)):
		return _visible(INVALID_SOURCE)
	var extent := _query_extent(
		grid.get("view_size", Vector2i.ZERO),
		query,
		policy
	)
	if not bool(extent.get("accepted", false)):
		return _visible(String(extent.get("reason", INVALID_QUERY)))
	var grid_size: Vector2i = grid["grid_size"]
	var cells: Array = grid["cells"]
	var maximum_depth := -INF
	for cell_y: int in range(int(extent["cell_y0"]), int(extent["cell_y1"])):
		for cell_x: int in range(int(extent["cell_x0"]), int(extent["cell_x1"])):
			var cell: Dictionary = cells[cell_y * grid_size.x + cell_x]
			if not bool(cell.get("valid", false)):
				return _visible(UNCOVERED_CELL)
			maximum_depth = maxf(
				maximum_depth,
				float(cell.get("maximum_depth", INF))
			)
	return _depth_verdict(
		float(query["nearest_depth"]),
		maximum_depth,
		policy
	)


static func classify_pixel_oracle(
	view_size: Vector2i,
	alpha: PackedFloat32Array,
	threshold_depth: PackedFloat32Array,
	query: Dictionary,
	policy: Dictionary
) -> Dictionary:
	if not _validate_policy(policy).is_empty():
		return _visible(INVALID_POLICY)
	if not _validate_source(view_size, alpha, threshold_depth).is_empty():
		return _visible(INVALID_SOURCE)
	var extent := _query_extent(view_size, query, policy)
	if not bool(extent.get("accepted", false)):
		return _visible(String(extent.get("reason", INVALID_QUERY)))
	var maximum_depth := -INF
	for y: int in range(int(extent["pixel_y0"]), int(extent["pixel_y1"])):
		for x: int in range(int(extent["pixel_x0"]), int(extent["pixel_x1"])):
			var index := y * view_size.x + x
			var pixel_alpha := float(alpha[index])
			var pixel_depth := float(threshold_depth[index])
			if not _pixel_is_occluding(pixel_alpha, pixel_depth, policy):
				return _visible(UNCOVERED_PIXEL)
			maximum_depth = maxf(maximum_depth, pixel_depth)
	return _depth_verdict(
		float(query["nearest_depth"]),
		maximum_depth,
		policy
	)


static func _query_extent(
	view_size: Vector2i,
	query: Dictionary,
	policy: Dictionary
) -> Dictionary:
	if not _validate_policy(policy).is_empty():
		return {"accepted": false, "reason": INVALID_POLICY}
	if not bool(query.get("supported", false)):
		return {"accepted": false, "reason": UNSUPPORTED_BOUND}
	if bool(query.get("near_plane_crossing", false)):
		return {"accepted": false, "reason": NEAR_PLANE}
	var rect_value: Variant = query.get("screen_rect", null)
	if not rect_value is Rect2:
		return {"accepted": false, "reason": INVALID_QUERY}
	var rect: Rect2 = rect_value
	var x0 := rect.position.x
	var y0 := rect.position.y
	var x1 := rect.end.x
	var y1 := rect.end.y
	var nearest_depth := float(query.get("nearest_depth", NAN))
	if (
		not is_finite(x0)
		or not is_finite(y0)
		or not is_finite(x1)
		or not is_finite(y1)
		or not is_finite(nearest_depth)
		or x1 <= x0
		or y1 <= y0
	):
		return {"accepted": false, "reason": INVALID_QUERY}
	if x0 < 0.0 or y0 < 0.0 or x1 > view_size.x or y1 > view_size.y:
		return {"accepted": false, "reason": OUTSIDE_VIEWPORT}
	if nearest_depth <= float(policy["near_plane"]) + float(policy["epsilon"]):
		return {"accepted": false, "reason": NEAR_PLANE}
	var macro_size := int(policy["macro_size"])
	var pixel_x0 := floori(x0 / float(macro_size)) * macro_size
	var pixel_y0 := floori(y0 / float(macro_size)) * macro_size
	var pixel_x1 := ceili(x1 / float(macro_size)) * macro_size
	var pixel_y1 := ceili(y1 / float(macro_size)) * macro_size
	if pixel_x1 > view_size.x or pixel_y1 > view_size.y:
		return {"accepted": false, "reason": PARTIAL_EDGE_CELL}
	return {
		"accepted": true,
		"pixel_x0": pixel_x0,
		"pixel_y0": pixel_y0,
		"pixel_x1": pixel_x1,
		"pixel_y1": pixel_y1,
		"cell_x0": pixel_x0 / macro_size,
		"cell_y0": pixel_y0 / macro_size,
		"cell_x1": pixel_x1 / macro_size,
		"cell_y1": pixel_y1 / macro_size,
	}


static func _depth_verdict(
	nearest_depth: float,
	maximum_occluder_depth: float,
	policy: Dictionary
) -> Dictionary:
	if not is_finite(maximum_occluder_depth):
		return _visible(UNCOVERED_CELL)
	var required_depth := (
		maximum_occluder_depth
		+ float(policy["depth_bias"])
		+ float(policy["epsilon"])
	)
	if nearest_depth <= required_depth:
		return _visible(INSUFFICIENT_DEPTH_MARGIN)
	return {
		"occluded": true,
		"reason": OCCLUDED,
		"maximum_occluder_depth": maximum_occluder_depth,
		"nearest_depth": nearest_depth,
	}


static func _pixel_is_occluding(
	alpha: float,
	depth: float,
	policy: Dictionary
) -> bool:
	return (
		is_finite(alpha)
		and is_finite(depth)
		and alpha >= float(policy["opaque_threshold"])
		and depth > float(policy["near_plane"]) + float(policy["epsilon"])
	)


static func _validate_policy(policy: Dictionary) -> String:
	var macro_size := int(policy.get("macro_size", 0))
	var threshold := float(policy.get("opaque_threshold", NAN))
	var depth_bias := float(policy.get("depth_bias", NAN))
	var epsilon := float(policy.get("epsilon", NAN))
	var near_plane := float(policy.get("near_plane", NAN))
	if (
		macro_size <= 0
		or macro_size > 256
		or not is_finite(threshold)
		or threshold <= 0.0
		or threshold > 1.0
		or not is_finite(depth_bias)
		or depth_bias < 0.0
		or not is_finite(epsilon)
		or epsilon < 0.0
		or not is_finite(near_plane)
		or near_plane <= 0.0
	):
		return INVALID_POLICY
	return ""


static func _validate_source(
	view_size: Vector2i,
	alpha: PackedFloat32Array,
	threshold_depth: PackedFloat32Array
) -> String:
	if (
		view_size.x <= 0
		or view_size.y <= 0
		or view_size.x > MAX_VIEW_DIMENSION
		or view_size.y > MAX_VIEW_DIMENSION
		or alpha.size() != view_size.x * view_size.y
		or threshold_depth.size() != alpha.size()
	):
		return INVALID_SOURCE
	return ""


static func _fixtures(policy: Dictionary) -> Array[Dictionary]:
	var fixtures: Array[Dictionary] = []
	var base := _source(Vector2i(32, 16), 1.0, 10.0)
	for y: int in range(16):
		for x: int in range(16, 32):
			base["threshold_depth"][y * 32 + x] = 11.0
	fixtures.push_back(_fixture(
		"opaque_two_cells",
		"opaque",
		base,
		_query(Rect2(0.0, 0.0, 32.0, 16.0), 12.0),
		true,
		OCCLUDED
	))

	var transparent := _source(Vector2i(16, 16), 0.8, 10.0)
	fixtures.push_back(_fixture(
		"transparent_cover",
		"transparent",
		transparent,
		_query(Rect2(0.0, 0.0, 16.0, 16.0), 12.0),
		false,
		UNCOVERED_CELL
	))
	var alpha_boundary := _source(
		Vector2i(16, 16),
		float(policy["opaque_threshold"]),
		10.0
	)
	fixtures.push_back(_fixture(
		"alpha_exact_threshold",
		"opaque",
		alpha_boundary,
		_query(Rect2(0.0, 0.0, 16.0, 16.0), 12.0),
		true,
		OCCLUDED
	))

	var partial := _source(Vector2i(16, 16), 1.0, 10.0)
	partial["alpha"][15 * 16 + 15] = 0.0
	fixtures.push_back(_fixture(
		"one_pixel_hole",
		"partial_cover",
		partial,
		_query(Rect2(1.0, 1.0, 1.0, 1.0), 12.0),
		false,
		UNCOVERED_CELL
	))

	var interpenetrating := _source(Vector2i(16, 16), 1.0, 10.0)
	interpenetrating["threshold_depth"][7 * 16 + 7] = 12.1
	fixtures.push_back(_fixture(
		"interpenetrating_depth",
		"interpenetrating",
		interpenetrating,
		_query(Rect2(0.0, 0.0, 16.0, 16.0), 12.0),
		false,
		INSUFFICIENT_DEPTH_MARGIN
	))

	var near_crossing_query := _query(
		Rect2(0.0, 0.0, 16.0, 16.0),
		12.0
	)
	near_crossing_query["near_plane_crossing"] = true
	fixtures.push_back(_fixture(
		"near_plane_crossing",
		"near_plane",
		_source(Vector2i(16, 16), 1.0, 10.0),
		near_crossing_query,
		false,
		NEAR_PLANE
	))
	fixtures.push_back(_fixture(
		"nearest_depth_on_near_plane",
		"near_plane",
		_source(Vector2i(16, 16), 1.0, 10.0),
		_query(
			Rect2(0.0, 0.0, 16.0, 16.0),
			float(policy["near_plane"]) + float(policy["epsilon"])
		),
		false,
		NEAR_PLANE
	))

	fixtures.push_back(_fixture(
		"depth_exact_bias_and_epsilon",
		"numerical_boundary",
		_source(Vector2i(16, 16), 1.0, 10.0),
		_query(
			Rect2(0.0, 0.0, 16.0, 16.0),
			10.0 + float(policy["depth_bias"]) + float(policy["epsilon"])
		),
		false,
		INSUFFICIENT_DEPTH_MARGIN
	))
	fixtures.push_back(_fixture(
		"depth_beyond_bias_and_epsilon",
		"numerical_boundary",
		_source(Vector2i(16, 16), 1.0, 10.0),
		_query(
			Rect2(0.0, 0.0, 16.0, 16.0),
			10.0
				+ float(policy["depth_bias"])
				+ float(policy["epsilon"])
				+ 1.0e-3
		),
		true,
		OCCLUDED
	))
	var non_finite_source := _source(Vector2i(16, 16), 1.0, 10.0)
	non_finite_source["threshold_depth"][0] = NAN
	fixtures.push_back(_fixture(
		"non_finite_occluder_depth",
		"numerical_boundary",
		non_finite_source,
		_query(Rect2(0.0, 0.0, 16.0, 16.0), 12.0),
		false,
		UNCOVERED_CELL
	))
	fixtures.push_back(_fixture(
		"non_finite_bound_depth",
		"numerical_boundary",
		_source(Vector2i(16, 16), 1.0, 10.0),
		_query(Rect2(0.0, 0.0, 16.0, 16.0), NAN),
		false,
		INVALID_QUERY
	))

	var unsupported := _query(Rect2(0.0, 0.0, 16.0, 16.0), 12.0)
	unsupported["supported"] = false
	fixtures.push_back(_fixture(
		"unsupported_bound",
		"numerical_boundary",
		_source(Vector2i(16, 16), 1.0, 10.0),
		unsupported,
		false,
		UNSUPPORTED_BOUND
	))
	fixtures.push_back(_fixture(
		"out_of_viewport_projection",
		"partial_cover",
		_source(Vector2i(16, 16), 1.0, 10.0),
		_query(Rect2(-1.0, 0.0, 16.0, 16.0), 12.0),
		false,
		OUTSIDE_VIEWPORT
	))
	fixtures.push_back(_fixture(
		"partial_viewport_edge_cell",
		"partial_cover",
		_source(Vector2i(20, 16), 1.0, 10.0),
		_query(Rect2(16.0, 0.0, 4.0, 16.0), 12.0),
		false,
		PARTIAL_EDGE_CELL
	))
	return fixtures


static func _policy() -> Dictionary:
	return {
		"macro_size": MACRO_SIZE,
		"opaque_threshold": 0.99,
		"depth_bias": 0.1,
		"epsilon": 1.0e-5,
		"near_plane": 0.1,
	}


static func _source(
	size: Vector2i,
	alpha_value: float,
	depth_value: float
) -> Dictionary:
	var alpha := PackedFloat32Array()
	alpha.resize(size.x * size.y)
	alpha.fill(alpha_value)
	var depth := PackedFloat32Array()
	depth.resize(size.x * size.y)
	depth.fill(depth_value)
	return {
		"size": size,
		"alpha": alpha,
		"threshold_depth": depth,
	}


static func _query(rect: Rect2, nearest_depth: float) -> Dictionary:
	return {
		"supported": true,
		"near_plane_crossing": false,
		"screen_rect": rect,
		"nearest_depth": nearest_depth,
	}


static func _fixture(
	id: String,
	category: String,
	source: Dictionary,
	query: Dictionary,
	occluded: bool,
	candidate_reason: String
) -> Dictionary:
	return {
		"id": id,
		"category": category,
		"source": source,
		"query": query,
		"occluded": occluded,
		"candidate_reason": candidate_reason,
	}


static func _visible(reason: String) -> Dictionary:
	return {"occluded": false, "reason": reason}


static func _append(
	checks: Array[Dictionary],
	condition: bool,
	message: String
) -> void:
	checks.push_back({"condition": condition, "message": message})
