extends SceneTree

const FixtureFactory = preload("res://tests/headless/fixture_factory.gd")
const GaussianSourceDecoder = preload("res://addons/gdgs/importers/gaussian_source_decoder.gd")
const GaussianResourceBuilder = preload("res://addons/gdgs/importers/builders/gaussian_resource_builder.gd")
const GaussianDiagnostics = preload("res://addons/gdgs/runtime/diagnostics/gaussian_diagnostics.gd")
const GaussianResourceScript = preload("res://addons/gdgs/runtime/resources/gaussian_resource.gd")
const CollisionSplatSource = preload("res://addons/gdgs/collision/pipeline/splat_source.gd")
const GaussianAssetLoaderScript = preload("res://addons/gdgs/runtime/loading/gaussian_asset_loader.gd")
const GaussianLoadContract = preload("res://addons/gdgs/runtime/loading/gaussian_load_contract.gd")
const GaussianSplatNodeScript = preload("res://addons/gdgs/runtime/nodes/gaussian_splat_node.gd")
const GaussianCompositorEffectScript = preload("res://addons/gdgs/runtime/compositor/gaussian_compositor_effect.gd")
const GaussianRenderManagerScript = preload("res://addons/gdgs/runtime/render/gaussian_render_manager.gd")
const GaussianProjectionCapacity = preload("res://addons/gdgs/runtime/render/gaussian_projection_capacity.gd")
const GaussianPagedProjectionCapacity = preload("res://addons/gdgs/runtime/render/gaussian_paged_projection_capacity.gd")
const GaussianPagedGpuStateCacheScript = preload("res://addons/gdgs/runtime/render/gaussian_paged_gpu_state_cache.gd")
const GaussianPagedRendererScript = preload("res://addons/gdgs/runtime/render/gaussian_paged_renderer.gd")
const GaussianGpuStateCacheScript = preload("res://addons/gdgs/runtime/render/gaussian_gpu_state_cache.gd")
const GaussianGpuTiming = preload("res://addons/gdgs/runtime/render/gaussian_gpu_timing.gd")
const GaussianWorldRegistryScript = preload("res://addons/gdgs/runtime/render/gaussian_world_registry.gd")
const GaussianLegacyBuilder = preload("res://addons/gdgs/editor/workflows/gaussian_legacy_builder.gd")
const GaussianLegacyMigration = preload("res://addons/gdgs/editor/workflows/gaussian_legacy_migration.gd")
const GaussianProjectFiles = preload("res://addons/gdgs/editor/workflows/gaussian_project_files.gd")
const CesiumFrontierUploadContract = preload(
	"res://tests/headless/cesium_frontier_upload_contract.gd"
)
const ConservativeOcclusionMacroGridContract = preload(
	"res://tests/headless/conservative_occlusion_macro_grid_contract.gd"
)

var _failures: Array[String] = []
var _assertion_count := 0

class WorldRegistryNode:
	extends Node3D

	var active_gaussian: Resource
	var source_kind := "standalone"
	var owner_identity := ""
	var selected_views: Dictionary = {}
	var selection_generation := 0

	func get_active_gaussian() -> Resource:
		return active_gaussian

	func get_gaussian_reference_source() -> String:
		return source_kind

	func get_gaussian_owner_identity() -> String:
		return owner_identity

	func is_gaussian_selected_for_view(view_identity: String) -> bool:
		return (
			selected_views.is_empty()
			or bool(selected_views.get(view_identity, false))
		)

	func get_gaussian_selection_generation(
		_view_identity: String
	) -> int:
		return selection_generation

class GroupReadbackDevice:
	extends RefCounted

	var request_result: Error = OK

	func buffer_get_data_async(
		_rid,
		_callback: Callable,
		_offset: int,
		_size: int
	) -> Error:
		return request_result

class GroupReadbackContext:
	extends RefCounted

	var device = GroupReadbackDevice.new()

func _initialize() -> void:
	call_deferred("_run")

func _run() -> void:
	GaussianDiagnostics.configure_for_tests(true)
	GaussianDiagnostics.reset("headless-regression")

	var generated := FixtureFactory.generate_all("res://tests/.artifacts/runtime-fixtures")
	_expect(bool(generated.get("ok", false)), "fixture generation succeeds")
	if not generated.get("ok", false):
		_finish(generated)
		return

	var fixtures: Dictionary = generated["fixtures"]
	_expect(fixtures.size() == 9, "nine deterministic fixtures are generated")
	_verify_fixture_manifest(fixtures)

	var valid_result: Dictionary = GaussianSourceDecoder.decode(fixtures["valid_standard_3"]["path"])
	_expect(bool(valid_result.get("ok", false)), "valid standard PLY decodes")
	if valid_result.get("ok", false):
		var payload_result: Dictionary = GaussianResourceBuilder.build_payload(valid_result["canonical"])
		_expect(bool(payload_result.get("ok", false)), "worker-safe canonical payload builds")
		if payload_result.get("ok", false):
			var payload: Dictionary = payload_result["payload"]
			_expect(payload["point_data_byte"].size() == 3 * 240, "payload contains exactly one v1 full-size array")
			var publish_result: Dictionary = GaussianResourceBuilder.publish(payload)
			_expect(bool(publish_result.get("ok", false)), "canonical payload publishes on the main thread")
			var resource = publish_result["resource"]
			_expect(resource.point_count == 3, "valid fixture keeps its point count")
			_expect(resource.point_data_byte.size() == 3 * 240, "valid fixture creates the v1 byte layout")
			_expect(resource.point_data_float.is_empty(), "new resource does not retain a full float duplicate")
			_expect(resource.xyz.is_empty(), "new resource does not retain a full xyz duplicate")
			_expect(resource.aabb.is_equal_approx(AABB(Vector3(-2.0, -1.0, -3.0), Vector3(4.0, 3.0, 5.0))), "valid fixture produces the expected AABB")
			var extracted_positions: PackedVector3Array = resource.extract_positions()
			_expect(extracted_positions == PackedVector3Array(FixtureFactory.VALID_POSITIONS), "positions are extracted from canonical bytes")

			var collision_snapshot: Dictionary = CollisionSplatSource.snapshot(resource)
			_expect(bool(collision_snapshot.get("ok", false)), "collision snapshot accepts canonical bytes")
			if collision_snapshot.get("ok", false):
				_expect(not collision_snapshot["snapshot"].has("point_data_float"), "collision snapshot does not recreate a float duplicate")
				var prepared: Dictionary = CollisionSplatSource.prepare(collision_snapshot["snapshot"])
				_expect(bool(prepared.get("ok", false)), "collision preparation derives values from canonical bytes")
				if prepared.get("ok", false):
					_expect(int(prepared["source"]["valid_splats"]) == 3, "collision preparation keeps all valid fixture splats")

			var legacy = GaussianResourceScript.new()
			legacy.point_count = resource.point_count
			legacy.point_data_float = resource.point_data_byte.to_float32_array()
			legacy.aabb = resource.aabb
			_expect(legacy.get_canonical_point_bytes() == resource.point_data_byte, "legacy float-only resource remains readable")
			_expect(legacy.extract_positions() == extracted_positions, "legacy position extraction remains compatible")

	var missing_result: Dictionary = GaussianSourceDecoder.decode(fixtures["malformed_missing_opacity"]["path"])
	_expect(not bool(missing_result.get("ok", false)), "missing required property is rejected")

	var truncated_result: Dictionary = GaussianSourceDecoder.decode(fixtures["malformed_truncated"]["path"])
	_expect(not bool(truncated_result.get("ok", false)), "truncated binary payload is rejected")
	var oversized_declared_result: Dictionary = GaussianSourceDecoder.decode(fixtures["malformed_declared_oversized"]["path"])
	_expect(String(oversized_declared_result.get("error_id", "")) == GaussianLoadContract.ERROR_DECODE_LIMIT, "checked record arithmetic rejects oversized declarations before allocation")
	var cooperative_state := {"cancel": false}
	var cooperative_result: Dictionary = GaussianSourceDecoder.decode(
		fixtures["cancellation_65536"]["path"],
		func(value: float) -> void:
			if value >= 0.05:
				cooperative_state["cancel"] = true,
		func() -> bool:
			return bool(cooperative_state["cancel"]),
		{"io_chunk_bytes": 4096, "check_interval": 32}
	)
	_expect(bool(cooperative_result.get("cancelled", false)), "decoder observes cooperative cancellation between bounded chunks")
	var synchronous_diagnostics := GaussianDiagnostics.snapshot()
	_expect(int(synchronous_diagnostics.get("decoder_invocations", -1)) == 5, "decoder diagnostics count synchronous invocations")
	_expect(int(synchronous_diagnostics.get("builder_invocations", -1)) == 1, "builder diagnostics count synchronous invocations")

	_run_projection_capacity_tests()
	_run_paged_projection_capacity_tests()
	_run_paged_scratch_capacity_tests()
	_run_paged_publication_pipeline_tests()
	_run_paged_v4_group_serial_continuity_tests()
	_run_paged_candidate_motion_liveness_tests()
	_run_paged_cross_size_retention_tests()
	_run_paged_initial_frontier_interleave_tests()
	_run_cesium_frontier_upload_contract_tests()
	_run_conservative_occlusion_macro_grid_contract_tests()
	_run_occlusion_query_lifecycle_source_contract_tests()
	_run_occlusion_render_owner_generation_source_contract_tests()
	_run_occlusion_profile_gate_tests()
	_run_paged_render_target_tests()
	_run_paged_reference_visibility_tests()
	_run_world_registry_tests()
	_run_gpu_timing_tests()
	await _run_loader_tests()
	await _run_node_lifecycle_tests()
	_run_editor_workflow_core_tests()

	var diagnostics := GaussianDiagnostics.snapshot()
	_expect(int(diagnostics.get("active_jobs", -1)) == 0, "active-job gauge starts at zero")
	_expect(int(diagnostics.get("cache_leases", -1)) == 0, "cache-lease gauge starts at zero")

	_finish({
		"fixtures": fixtures,
		"diagnostics": diagnostics
	})

func _expect(condition: bool, message: String) -> void:
	_assertion_count += 1
	if condition:
		print("[PASS] %s" % message)
		return
	_failures.push_back(message)
	push_error("[FAIL] %s" % message)

func _verify_fixture_manifest(fixtures: Dictionary) -> void:
	var manifest_text := FileAccess.get_file_as_string("res://tests/fixtures/gaussian/manifest.json")
	var manifest: Variant = JSON.parse_string(manifest_text)
	_expect(manifest is Dictionary, "fixture provenance manifest parses")
	if not manifest is Dictionary:
		return
	var expected_fixtures: Dictionary = manifest.get("fixtures", {})
	for fixture: Dictionary in fixtures.values():
		var filename := String(fixture["path"]).get_file()
		var expected: Dictionary = expected_fixtures.get(filename, {})
		_expect(not expected.is_empty(), "%s is declared in the fixture manifest" % filename)
		if expected.is_empty():
			continue
		_expect(int(expected.get("bytes", -1)) == int(fixture["bytes"]), "%s byte size matches the manifest" % filename)
		_expect(String(expected.get("sha256", "")) == String(fixture["sha256"]), "%s SHA-256 matches the manifest" % filename)

func _run_projection_capacity_tests() -> void:
	var render_shader_source := FileAccess.get_file_as_string("res://addons/gdgs/runtime/render/shaders/compute/gsplat_render.glsl")
	var invalid_push_constant_qualifiers := RegEx.create_from_string("layout\\s*\\([^)]*push_constant[^)]*\\)[^{;\\n]*(readonly|writeonly|restrict)[^{;\\n]*\\{")
	_expect(
		invalid_push_constant_qualifiers.search(render_shader_source) == null,
		"Gaussian push constants avoid access qualifiers that produce invalid SPIR-V NonWritable decorations"
	)
	var paged_spine_source := FileAccess.get_file_as_string("res://addons/gdgs/runtime/render/shaders/compute/radix_sort_paged_spine.glsl")
	var paged_downsweep_source := FileAccess.get_file_as_string("res://addons/gdgs/runtime/render/shaders/compute/radix_sort_paged_downsweep.glsl")
	var page_upsweep_source := FileAccess.get_file_as_string("res://addons/gdgs/runtime/render/shaders/compute/radix_sort_page_upsweep.glsl")
	var page_downsweep_source := FileAccess.get_file_as_string("res://addons/gdgs/runtime/render/shaders/compute/radix_sort_page_downsweep.glsl")
	_expect(
		"uvec2 keys[]" in page_upsweep_source
			and "uvec2 keys[]" in page_downsweep_source
			and GaussianPagedProjectionCapacity.PAGE_KEY_WORDS_PER_PAIR == 2
			and "uvec4 keys[]" in paged_downsweep_source
			and GaussianPagedProjectionCapacity.KEY_WORDS_PER_PAIR == 4,
		"v3-only compact page radix uses uvec2/two-word keys while legacy paged radix retains uvec4/four-word keys"
	)
	_expect(
		"gl_SubgroupSize < SUBGROUP_SIZE" in paged_spine_source
			and "gl_LocalInvocationIndex == 0u" in paged_spine_source,
		"paged radix spine retains its bounded fallback for subgroup sizes below 32"
	)
	_expect(
		"gl_SubgroupSize < 32u" in paged_downsweep_source
			and "local_histogram_sum[radix]++" in paged_downsweep_source,
		"paged radix downsweep retains its stable bounded fallback for subgroup sizes below 32"
	)
	var extreme_rect := GaussianProjectionCapacity.checked_rect_count(
		Vector2(640.0, 360.0),
		96.0,
		Vector2i(1280, 720)
	)
	_expect(bool(extreme_rect.get("valid", false)), "extreme-covariance probe produces a valid bounded rectangle")
	_expect(int(extreme_rect.get("pair_count", 0)) > 10, "one large projected splat can request more than ten screen bins")

	var invalid_nan := GaussianProjectionCapacity.checked_rect_count(Vector2(NAN, 0.0), 1.0, Vector2i(1280, 720))
	var invalid_inf := GaussianProjectionCapacity.checked_rect_count(Vector2.ZERO, INF, Vector2i(1280, 720))
	var invalid_viewport := GaussianProjectionCapacity.checked_rect_count(Vector2.ZERO, 1.0, Vector2i.ZERO)
	var offscreen_rect := GaussianProjectionCapacity.checked_rect_count(Vector2(-1000.0, -1000.0), 1.0, Vector2i(1280, 720))
	var unsupported_viewport := GaussianProjectionCapacity.checked_bin_grid(GaussianProjectionCapacity.MAX_SUPPORTED_VIEWPORT_SIZE + Vector2i.ONE)
	_expect(not bool(invalid_nan.get("valid", true)), "non-finite projected positions are rejected")
	_expect(not bool(invalid_inf.get("valid", true)), "non-finite projected radii are rejected")
	_expect(not bool(invalid_viewport.get("valid", true)), "zero-sized viewports are rejected")
	_expect(bool(offscreen_rect.get("valid", false)) and int(offscreen_rect.get("pair_count", -1)) == 0, "fully offscreen projections clamp to an empty checked rectangle")
	_expect(String(unsupported_viewport.get("error_id", "")) == "GDGS_UNSUPPORTED_VIEWPORT", "unsupported viewport dimensions produce a stable renderer error")

	var grid_8k := GaussianProjectionCapacity.checked_bin_grid(Vector2i(7680, 4320))
	var grid_ultrawide := GaussianProjectionCapacity.checked_bin_grid(GaussianProjectionCapacity.SUPPORTED_ULTRAWIDE_SIZE)
	_expect(bool(grid_8k.get("valid", false)) and int(grid_8k.get("bin_count", 0)) == 129_600, "8K UHD exposes 129,600 unique 16x16 bins")
	_expect(bool(grid_ultrawide.get("valid", false)), "documented ultrawide viewport has a representable bin grid")
	_expect(
		GaussianProjectionCapacity.legacy_packed_key(0, 7) == GaussianProjectionCapacity.legacy_packed_key(65_536, 7),
		"legacy 16-bit packed bin field demonstrably aliases bin 0 and 65,536"
	)
	_expect(
		GaussianProjectionCapacity.logical_key(65_535, 7) != GaussianProjectionCapacity.logical_key(65_536, 7),
		"two-word logical keys preserve the 65,535/65,536 boundary"
	)
	var grid_8k_last := int(grid_8k.get("last_bin_id", -1))
	var grid_ultrawide_last := int(grid_ultrawide.get("last_bin_id", -1))
	_expect(grid_8k_last == 129_599 and GaussianProjectionCapacity.logical_key(0, 0) != GaussianProjectionCapacity.logical_key(grid_8k_last, 0), "8K first and last logical bin IDs remain distinct")
	_expect(grid_ultrawide_last == 97_199 and GaussianProjectionCapacity.logical_key(0, 0) != GaussianProjectionCapacity.logical_key(grid_ultrawide_last, 0), "ultrawide first and last logical bin IDs remain distinct")
	var ordering_probe: Array[Vector2i] = [
		GaussianProjectionCapacity.logical_key(grid_8k_last, 1),
		GaussianProjectionCapacity.logical_key(65_536, 9),
		GaussianProjectionCapacity.logical_key(0, 7),
		GaussianProjectionCapacity.logical_key(65_535, 4),
		GaussianProjectionCapacity.logical_key(65_536, 2)
	]
	ordering_probe.sort_custom(GaussianProjectionCapacity.logical_key_less)
	_expect(ordering_probe == [
		GaussianProjectionCapacity.logical_key(0, 7),
		GaussianProjectionCapacity.logical_key(65_535, 4),
		GaussianProjectionCapacity.logical_key(65_536, 2),
		GaussianProjectionCapacity.logical_key(65_536, 9),
		GaussianProjectionCapacity.logical_key(grid_8k_last, 1)
	], "CPU key oracle preserves lexicographic bin/depth order across the 65,535 boundary")

	var admission_a := GaussianProjectionCapacity.admit_whole_splats(PackedInt32Array([8, 12, 3]), 15)
	var admission_b := GaussianProjectionCapacity.admit_whole_splats(PackedInt32Array([8, 12, 3]), 15)
	_expect(admission_a == admission_b, "whole-splat admission is deterministic for identical input and budget")
	_expect(admission_a.get("offsets", PackedInt64Array()) == PackedInt64Array([0, -1, -1]), "capacity exhaustion admits only the deterministic whole-splat prefix")
	_expect(int(admission_a.get("requested", -1)) == 23, "admission reports exact requested pairs")
	_expect(int(admission_a.get("admitted", -1)) == 8 and int(admission_a.get("dropped", -1)) == 15, "admission reports exact admitted and dropped pairs")
	_expect(bool(admission_a.get("overflow", false)), "whole-splat rejection sets overflow telemetry")

	var workspace := GaussianProjectionCapacity.compute_workspace_layout(
		100_000,
		Vector2i(7680, 4320),
		GaussianProjectionCapacity.DEFAULT_WORKSPACE_BUDGET_BYTES
	)
	_expect(bool(workspace.get("valid", false)), "8K projection workspace fits the configured checked budget")
	_expect(int(workspace.get("total_bytes", 0)) <= GaussianProjectionCapacity.DEFAULT_WORKSPACE_BUDGET_BYTES, "workspace byte accounting never exceeds its hard ceiling")
	_expect(int(workspace.get("pair_capacity", 0)) > 0, "checked workspace leaves a positive pair capacity")
	_expect(int(workspace.get("layout_version", 0)) == GaussianProjectionCapacity.WORKSPACE_LAYOUT_VERSION, "workspace carries the shader/layout compatibility version")

	var constrained_workspace := GaussianProjectionCapacity.compute_workspace_layout(
		50_952,
		Vector2i(3840, 2066),
		8 * 1024 * 1024
	)
	_expect(bool(constrained_workspace.get("valid", false)), "a deliberately constrained workspace still produces a bounded usable layout")
	_expect(int(constrained_workspace.get("pair_capacity", 0)) < 509_520, "the constrained GPU layout is small enough to exercise deterministic exhaustion with the recorded PLY view")
	_expect(int(constrained_workspace.get("total_bytes", 0)) <= 8 * 1024 * 1024, "constrained workspace accounting remains within its hard ceiling")

	var state_cache = GaussianGpuStateCacheScript.new()
	_expect(state_cache.set_workspace_budget_bytes(8 * 1024 * 1024) == OK, "projection workspace budget can be configured explicitly")
	_expect(state_cache.get_workspace_budget_bytes() == 8 * 1024 * 1024, "configured projection workspace budget is queryable")
	_expect(state_cache.set_workspace_budget_bytes(0) == ERR_INVALID_PARAMETER, "invalid projection workspace budgets are rejected without changing state")
	_expect(state_cache.get_workspace_budget_bytes() == 8 * 1024 * 1024, "invalid budget requests preserve the last valid configuration")

func _run_paged_projection_capacity_tests() -> void:
	var zero_grid: Dictionary = (
		GaussianPagedProjectionCapacity.checked_bin_grid(Vector2i.ZERO)
	)
	_expect(
		not bool(zero_grid.get("valid", true))
			and String(zero_grid.get("error_id", ""))
				== "GDGS_INVALID_VIEWPORT",
		"paged projection rejects a zero-sized viewport before allocation"
	)
	var grid_8k: Dictionary = (
		GaussianPagedProjectionCapacity.checked_bin_grid(
			Vector2i(7680, 4320)
		)
	)
	_expect(
		bool(grid_8k.get("valid", false))
			and int(grid_8k.get("bin_count", 0)) == 129_600
			and int(grid_8k.get("last_bin_id", -1)) == 129_599,
		"paged tuple layout preserves every 8K screen-bin ID"
	)
	var grid_ultrawide: Dictionary = (
		GaussianPagedProjectionCapacity.checked_bin_grid(
			Vector2i(11_520, 2160)
		)
	)
	_expect(
		bool(grid_ultrawide.get("valid", false))
			and int(grid_ultrawide.get("bin_count", 0)) == 97_200
			and int(grid_ultrawide.get("last_bin_id", -1)) == 97_199,
		"paged tuple layout preserves every approved ultrawide screen-bin ID"
	)
	var keys: Array[PackedInt64Array] = [
		GaussianPagedProjectionCapacity.logical_key(1, 8, 2, 3),
		GaussianPagedProjectionCapacity.logical_key(0, 9, 9, 9),
		GaussianPagedProjectionCapacity.logical_key(1, 8, 1, 7),
		GaussianPagedProjectionCapacity.logical_key(1, 8, 1, 2),
		GaussianPagedProjectionCapacity.logical_key(1, 2, 8, 8)
	]
	keys.sort_custom(
		GaussianPagedProjectionCapacity.logical_key_less
	)
	_expect(
		keys == [
			GaussianPagedProjectionCapacity.logical_key(0, 9, 9, 9),
			GaussianPagedProjectionCapacity.logical_key(1, 2, 8, 8),
			GaussianPagedProjectionCapacity.logical_key(1, 8, 1, 2),
			GaussianPagedProjectionCapacity.logical_key(1, 8, 1, 7),
			GaussianPagedProjectionCapacity.logical_key(1, 8, 2, 3)
		],
		"paged CPU oracle orders bin/depth/page/point lexicographically"
	)
	var radix_words := PackedInt32Array()
	for pass_index in GaussianPagedProjectionCapacity.RADIX_PASSES:
		radix_words.push_back(
			GaussianPagedProjectionCapacity.radix_word_for_pass(
				pass_index
			)
		)
	_expect(
		radix_words == PackedInt32Array([
			3, 3, 3, 3,
			2, 2, 2, 2,
			1, 1, 1, 1,
			0, 0, 0, 0
		]),
		"paged radix passes process point/page/depth/bin from least to most significant"
	)
	_expect(
		GaussianPagedProjectionCapacity.PAIR_BYTES == 40
			and GaussianPagedProjectionCapacity.KEY_BYTES_PER_PAIR == 32,
		"paged workspace accounts for double-buffered four-word keys and values"
	)
	var workspace: Dictionary = (
		GaussianPagedProjectionCapacity.compute_workspace_layout(
			100_000,
			Vector2i(7680, 4320),
			GaussianPagedProjectionCapacity.DEFAULT_WORKSPACE_BUDGET_BYTES
		)
	)
	_expect(
		bool(workspace.get("valid", false))
			and int(workspace.get("layout_version", 0)) == 3
			and int(workspace.get("pair_capacity", 0)) > 0
			and int(workspace.get("total_bytes", 0))
				<= GaussianPagedProjectionCapacity.DEFAULT_WORKSPACE_BUDGET_BYTES,
		"paged 8K workspace stays within its checked byte ceiling"
	)
	var page_workspace: Dictionary = (
		GaussianPagedProjectionCapacity.compute_workspace_layout(
			384_949,
			Vector2i(1920, 1080),
			512 * 1024 * 1024,
			8_388_608,
			22
		)
	)
	var page_allocations: Dictionary = page_workspace.get(
		"allocations",
		{}
	)
	_expect(
		bool(page_workspace.get("valid", false))
			and int(page_workspace.get("layout_version", 0))
				== GaussianPagedProjectionCapacity
					.PAGE_COMPOSITOR_WORKSPACE_LAYOUT_VERSION
			and int(page_workspace.get("page_stream_count", 0)) == 22
			and int(page_allocations.get("page_pairs", 0))
				== int(page_workspace.get("pair_capacity", 0))
					* GaussianPagedProjectionCapacity
						.PAGE_PAIR_BYTES_PER_PAIR
			and int(page_allocations.get("page_tile_ranges", 0))
				== int(page_workspace.get("bin_count", 0)) * 22
					* GaussianPagedProjectionCapacity.PAGE_TILE_RANGE_BYTES
			and int(page_workspace.get("total_bytes", 0))
				<= 512 * 1024 * 1024,
		"v3 page compositor workspace accounts compact pairs and page-tile ranges"
	)
	_expect(
		GaussianPagedProjectionCapacity.PAGE_KEY_WORDS_PER_PAIR == 2
			and GaussianPagedProjectionCapacity.PAGE_KEY_BYTES_PER_PAIR == 16
			and GaussianPagedProjectionCapacity.PAGE_SORT_PAIR_BYTES == 24
			and GaussianPagedProjectionCapacity.PAGE_COMPOSITOR_PAIR_BYTES == 32,
		"v3-only page compositor defines the compact camera-sort pair byte layout"
	)
	_expect(
		int(page_allocations.get("key_records", -1))
			== int(page_workspace.get("pair_capacity", 0))
				* GaussianPagedProjectionCapacity.PAGE_KEY_BYTES_PER_PAIR
			and int(page_workspace.get("sort_pair_bytes", -1))
				== int(page_workspace.get("pair_capacity", 0))
					* GaussianPagedProjectionCapacity.PAGE_SORT_PAIR_BYTES
			and int(page_workspace.get("pair_bytes", -1))
				== int(page_workspace.get("pair_capacity", 0))
					* GaussianPagedProjectionCapacity.PAGE_COMPOSITOR_PAIR_BYTES,
		"v3-only page compositor workspace accounts compact camera-sort and output pairs"
	)
	var compact_camera_sort_workspace: Dictionary = (
		GaussianPagedProjectionCapacity.compute_workspace_layout(
			1_540_000,
			Vector2i(2048, 1088),
			250 * 1024 * 1024,
			8_388_608,
			6
		)
	)
	_expect(
		bool(compact_camera_sort_workspace.get("valid", false))
			and int(compact_camera_sort_workspace.get("pair_capacity", 0))
				>= 4_024_555,
		"v3-only compact camera-sort workspace admits the 4,024,555-pair regression case"
	)
	var too_many_page_streams: Dictionary = (
		GaussianPagedProjectionCapacity.compute_workspace_layout(
			1,
			Vector2i(16, 16),
			1024 * 1024,
			1024,
			33
		)
	)
	_expect(
		not bool(too_many_page_streams.get("valid", true))
			and String(too_many_page_streams.get("error_id", ""))
				== "GDGS_PAGE_COMPOSITOR_STREAM_LIMIT",
		"v3 page compositor rejects more than 32 streams before allocation"
	)
	var portable_workspace: Dictionary = (
		GaussianPagedProjectionCapacity.compute_workspace_layout(
			2,
			Vector2i(11_520, 2160),
			GaussianPagedProjectionCapacity.MAX_WORKSPACE_BUDGET_BYTES,
			8_388_608
		)
	)
	var portable_allocations: Dictionary = portable_workspace.get(
		"allocations",
		{}
	)
	var portable_allocations_fit := true
	for allocation_bytes: Variant in portable_allocations.values():
		if (
			int(allocation_bytes)
			> GaussianPagedProjectionCapacity
				.PORTABLE_STORAGE_BUFFER_RANGE_BYTES
		):
			portable_allocations_fit = false
	_expect(
		bool(portable_workspace.get("valid", false))
			and int(
				portable_workspace.get("pair_capacity", -1)
			) == 4_194_304
			and int(
				portable_allocations.get("key_records", -1)
			) == GaussianPagedProjectionCapacity
				.PORTABLE_STORAGE_BUFFER_RANGE_BYTES
			and portable_allocations_fit,
		"paged workspace caps every storage buffer at the portable Vulkan range"
	)
	var v3_portable_workspace: Dictionary = (
		GaussianPagedProjectionCapacity.compute_workspace_layout(
			2,
			Vector2i(11_520, 2160),
			GaussianPagedProjectionCapacity.MAX_WORKSPACE_BUDGET_BYTES,
			8_388_608,
			6
		)
	)
	var v3_portable_allocations: Dictionary = v3_portable_workspace.get(
		"allocations",
		{}
	)
	var v3_portable_allocations_fit := true
	for allocation_bytes: Variant in v3_portable_allocations.values():
		if (
			int(allocation_bytes)
			> GaussianPagedProjectionCapacity
				.PORTABLE_STORAGE_BUFFER_RANGE_BYTES
		):
			v3_portable_allocations_fit = false
	_expect(
		bool(v3_portable_workspace.get("valid", false))
			and int(v3_portable_workspace.get("pair_capacity", -1))
				== 8_388_608
			and v3_portable_allocations_fit
			and int(v3_portable_allocations.get("key_records", -1))
				>= 0
			and int(v3_portable_allocations.get("key_records", -1))
				<= GaussianPagedProjectionCapacity
					.PORTABLE_STORAGE_BUFFER_RANGE_BYTES
			and int(v3_portable_allocations.get("values", -1))
				>= 0
			and int(v3_portable_allocations.get("values", -1))
				<= GaussianPagedProjectionCapacity
					.PORTABLE_STORAGE_BUFFER_RANGE_BYTES
			and int(v3_portable_allocations.get("page_pairs", -1))
				>= 0
			and int(v3_portable_allocations.get("page_pairs", -1))
				<= GaussianPagedProjectionCapacity
					.PORTABLE_STORAGE_BUFFER_RANGE_BYTES
			and int(v3_portable_allocations.get("histogram", -1))
				>= 0
			and int(v3_portable_allocations.get("histogram", -1))
				<= GaussianPagedProjectionCapacity
					.PORTABLE_STORAGE_BUFFER_RANGE_BYTES,
		"v3-only page compositor portable ceiling and every allocation stay within the portable Vulkan range"
	)
	var oversized_projection: Dictionary = (
		GaussianPagedProjectionCapacity.compute_workspace_layout(
			2_796_203,
			Vector2i(64, 64),
			GaussianPagedProjectionCapacity.MAX_WORKSPACE_BUDGET_BYTES
		)
	)
	_expect(
		not bool(oversized_projection.get("valid", true))
			and String(
				oversized_projection.get("error_id", "")
			) == "GDGS_STORAGE_BUFFER_RANGE_EXCEEDED"
			and String(
				oversized_projection.get("allocation", "")
			) == "projection_ranges",
		"paged workspace rejects a fixed storage buffer above the portable range"
	)
	_expect(
		GaussianPagedProjectionCapacity.radix_word_for_pass(-1) == -1
			and GaussianPagedProjectionCapacity.radix_word_for_pass(16) == -1,
		"paged radix mapping rejects passes outside the frozen 16-pass layout"
	)

func _run_paged_scratch_capacity_tests() -> void:
	var cache = GaussianPagedGpuStateCacheScript.new()
	var references: Array[Dictionary] = []
	for page_index in 4:
		references.push_back({
			"page_id": page_index + 1,
			"point_count": 500_000
		})
	cache._configured_overlap_pairs_per_view = 8_388_608
	cache._configured_sort_workspace_bytes_per_view = (
		512 * 1024 * 1024
	)
	cache._workspace_budget_bytes = 512 * 1024 * 1024
	var capacity_1080p := cache._view_scratch_point_capacity(
		references,
		2_000_000,
		Vector2i(1920, 1080)
	)
	var capacity_8k := cache._view_scratch_point_capacity(
		references,
		2_000_000,
		Vector2i(7680, 4320)
	)
	_expect(
		capacity_1080p == 2_000_000
			and capacity_8k >= 500_000
			and capacity_8k < capacity_1080p,
		"paged scratch capacity is derived from viewport workspace instead of a fixed point count"
	)
	cache._configured_sort_workspace_bytes_per_view = (
		128 * 1024 * 1024
	)
	cache._workspace_budget_bytes = 128 * 1024 * 1024
	var constrained_1080p := cache._view_scratch_point_capacity(
		references,
		2_000_000,
		Vector2i(1920, 1080)
	)
	_expect(
		constrained_1080p >= 500_000
			and constrained_1080p < capacity_1080p,
		"explicitly smaller per-view workspace produces smaller batches"
	)
	var single_page_references: Array[Dictionary] = [{
		"page_id": 1,
		"point_count": 500_000
	}]
	var single_page_accounting: Dictionary = (
		cache._compute_view_workspace_accounting(
			500_000,
			1,
			Vector2i(1920, 1080)
		)
	)
	_expect(
		bool(single_page_accounting.get("valid", false)),
		"largest physical page fits at its measured workspace boundary"
	)
	if bool(single_page_accounting.get("valid", false)):
		var low_workspace_bytes := 1
		var high_workspace_bytes := 128 * 1024 * 1024
		while low_workspace_bytes < high_workspace_bytes:
			var candidate_workspace_bytes := (
				low_workspace_bytes
				+ int(
					(
						high_workspace_bytes
						- low_workspace_bytes
					) / 2
				)
			)
			cache._configured_sort_workspace_bytes_per_view = (
				candidate_workspace_bytes
			)
			cache._workspace_budget_bytes = candidate_workspace_bytes
			if (
				cache._view_scratch_point_capacity(
					single_page_references,
					500_000,
					Vector2i(1920, 1080)
				) >= 500_000
			):
				high_workspace_bytes = candidate_workspace_bytes
			else:
				low_workspace_bytes = candidate_workspace_bytes + 1
		var minimum_page_workspace_bytes := low_workspace_bytes
		cache._configured_sort_workspace_bytes_per_view = (
			minimum_page_workspace_bytes
		)
		cache._workspace_budget_bytes = minimum_page_workspace_bytes
		var exact_capacity := (
			cache._view_scratch_point_capacity(
				single_page_references,
				500_000,
				Vector2i(1920, 1080)
			)
		)
		cache._configured_sort_workspace_bytes_per_view = (
			minimum_page_workspace_bytes - 1
		)
		cache._workspace_budget_bytes = (
			minimum_page_workspace_bytes - 1
		)
		var one_below_capacity := (
			cache._view_scratch_point_capacity(
				single_page_references,
				500_000,
				Vector2i(1920, 1080)
			)
		)
		print(
			"[gdgs-paged-scratch-capacity] ",
			JSON.stringify({
				"minimum_page_workspace_bytes":
					minimum_page_workspace_bytes,
				"exact_capacity": exact_capacity,
				"observed_capacity": one_below_capacity
			})
		)
		_expect(
			exact_capacity == 500_000
				and one_below_capacity == 0,
			"one byte below the largest indivisible page fails closed"
		)

func _run_paged_publication_pipeline_tests() -> void:
	var cache = GaussianPagedGpuStateCacheScript.new()
	cache._configured_overlap_pairs_per_view = 8_388_608
	cache._configured_sort_workspace_bytes_per_view = (
		512 * 1024 * 1024
	)
	cache._workspace_budget_bytes = 512 * 1024 * 1024
	var accounting: Dictionary = (
		cache._compute_view_workspace_accounting(
			2_097_152,
			22,
			Vector2i(2560, 1440)
		)
	)
	var target_bytes := (
		2560
		* 1440
		* GaussianPagedGpuStateCacheScript.RENDER_TARGET_BYTES_PER_PIXEL
	)
	_expect(
		bool(accounting.get("valid", false))
			and int(accounting.get("render_target_count", 0)) == 3,
		"close 1440p workspace admits one visible and two in-flight targets"
	)
	_expect(
		int(accounting.get("render_target_bytes_each", 0))
				== target_bytes
			and int(accounting.get("accounted_workspace_bytes", 0))
				<= 512 * 1024 * 1024,
		"all publication targets remain inside the approved per-view ceiling"
	)

	var state = GaussianPagedGpuStateCacheScript.ViewState.new()
	state.view_identity = "headless-publication-pipeline"
	state.view_generation = 7
	state.registry_revision = 11
	state.committed = true
	state.speculative_render_target_enabled = true
	state.render_target_count = 3
	state.visible_render_target_index = 0
	state.workspace_layout = {"pair_capacity": 1024}
	_expect(
		cache._find_free_render_target(state) == 1,
		"publication pipeline first acquires a non-visible target"
	)
	state.group_readbacks[1] = _publication_metadata(7, 1, 1, 701)
	cache._refresh_group_readback_compatibility(state)
	_expect(
		cache._find_free_render_target(state) == 2
			and not cache.is_group_submission_blocked(state),
		"one unresolved readback leaves the second in-flight target available"
	)
	state.group_readbacks[2] = _publication_metadata(8, 1, 2, 702)
	cache._refresh_group_readback_compatibility(state)
	_expect(
		cache._find_free_render_target(state) == -1
			and cache.is_group_submission_blocked(state)
			and state.group_readbacks.size() == 2,
		"publication pipeline bounds unresolved work at two target owners"
	)

	# Resolve the newer frame first. It becomes visible; the late older frame
	# must release ownership without rolling the image backwards.
	cache._on_group_admission_readback(
		_accepted_group_telemetry(2, 8, 1),
		state,
		2
	)
	_expect(
		state.visible_render_target_index == 2
			and state.last_published_group_serial == 2
			and state.view_generation == 8
			and state.last_published_camera_frame == 702
			and state.speculative_publication_count == 1,
		"newer out-of-order callback publishes its target, camera generation, and frame"
	)
	cache._on_group_admission_readback(
		_accepted_group_telemetry(1, 7, 1),
		state,
		1
	)
	_expect(
		state.visible_render_target_index == 2
			and state.last_published_group_serial == 2
			and state.view_generation == 8
			and state.last_published_camera_frame == 702
			and state.speculative_publication_count == 1
			and state.group_readbacks.is_empty(),
		"late older callback cannot roll visible output or camera frame backwards"
	)
	_expect(
		int(state.last_group_completion_result.get(
			"submission_serial",
			0
		)) == 2,
		"late older callback cannot roll persistent completion diagnostics backwards"
	)
	_expect(
		not state.group_readback_pending
			and cache._find_free_render_target(state) == 0,
		"resolved pipeline releases both old targets for bounded reuse"
	)

	var rejected_state = (
		GaussianPagedGpuStateCacheScript.ViewState.new()
	)
	rejected_state.view_identity = "headless-publication-reject"
	rejected_state.view_generation = 9
	rejected_state.committed = true
	rejected_state.speculative_render_target_enabled = true
	rejected_state.render_target_count = 3
	rejected_state.visible_render_target_index = 0
	rejected_state.workspace_layout = {"pair_capacity": 1024}
	rejected_state.group_readbacks[3] = _publication_metadata(
		9,
		1,
		1
	)
	cache._refresh_group_readback_compatibility(rejected_state)
	cache._on_group_admission_readback(
		_rejected_group_telemetry(3, 9, 1),
		rejected_state,
		3
	)
	_expect(
		rejected_state.visible_render_target_index == 0
			and rejected_state.speculative_rejection_count == 1
			and rejected_state.group_readbacks.is_empty(),
		"rejected pipelined submission preserves the previous complete target"
	)
	cache.clear_group_admission_result(rejected_state)
	rejected_state.occlusion_summary_enabled = true
	rejected_state.last_published_gpu_completion_token = 17
	cache._views[rejected_state.view_identity] = rejected_state
	var rejected_snapshot: Dictionary = cache.get_residency_snapshot()
	var rejected_committed: Dictionary = (
		rejected_snapshot.get("committed_views", []) as Array
	)[0]
	var last_group_completion: Dictionary = Dictionary(
		rejected_committed.get("last_group_completion_result", {})
	)
	_expect(
		String(last_group_completion.get("error_id", ""))
				== "GDGS_PAIR_CAPACITY_EXCEEDED"
			and int(last_group_completion.get("submission_serial", 0))
				== 3
			and int(last_group_completion.get("flags", 0)) != 0,
		"committed diagnostics retain the latest rejected group completion after its consumable result is cleared"
	)
	_expect(
		bool(rejected_committed.get("occlusion_summary_enabled", false))
			and int(
				rejected_committed.get(
					"last_published_gpu_completion_token",
					0
				)
			) == 17,
		"committed diagnostics expose whether exact occlusion evidence can be published"
	)
	rejected_state.group_readbacks[4] = _publication_metadata(
		10,
		1,
		1,
		1001
	)
	cache._refresh_group_readback_compatibility(rejected_state)
	cache._on_group_admission_readback(
		_accepted_group_telemetry(4, 10, 1),
		rejected_state,
		4
	)
	_expect(
		rejected_state.visible_render_target_index == 1
			and rejected_state.last_published_group_serial == 4
			and rejected_state.view_generation == 10
			and rejected_state.last_published_camera_frame == 1001
			and rejected_state.speculative_publication_count == 1
			and rejected_state.speculative_rejection_count == 1
			and rejected_state.group_readbacks.is_empty(),
		"a current-camera publication can recover immediately after an over-capacity speculative rejection"
	)
	var readback_state = GaussianPagedGpuStateCacheScript.ViewState.new()
	readback_state.view_identity = "headless-speculative-accounting"
	readback_state.context = GroupReadbackContext.new()
	readback_state.descriptors["telemetry"] = {"rid": RID()}
	readback_state.group_active_serial = 41
	readback_state.group_active_view_generation = 13
	readback_state.group_expected_batch_count = 1
	readback_state.render_target_count = 2
	readback_state.visible_render_target_index = 0
	readback_state.last_published_group_serial = 37
	var scheduled_speculative: Dictionary = (
		cache.request_group_admission_readback(
			readback_state,
			41,
			1
		)
	)
	_expect(
		bool(scheduled_speculative.get("accepted", false))
			and bool(scheduled_speculative.get("scheduled", false))
			and readback_state.speculative_submission_count == 1
			and readback_state.last_speculative_submission_serial == 41
			and readback_state.maximum_publication_serial_lag == 4,
		"successful speculative readback scheduling records count, serial, and lag"
	)
	var already_pending: Dictionary = (
		cache.request_group_admission_readback(
			readback_state,
			41,
			1
		)
	)
	_expect(
		bool(already_pending.get("accepted", false))
			and bool(already_pending.get("already_pending", false))
			and readback_state.speculative_submission_count == 1
			and readback_state.last_speculative_submission_serial == 41
			and readback_state.maximum_publication_serial_lag == 4,
		"already-pending speculative readback does not double-count or advance diagnostics"
	)
	readback_state.group_active_serial = 42
	var initial_target: Dictionary = (
		cache.request_group_admission_readback(
			readback_state,
			42,
			-1
		)
	)
	_expect(
		bool(initial_target.get("accepted", false))
			and bool(initial_target.get("scheduled", false))
			and readback_state.speculative_submission_count == 1
			and readback_state.last_speculative_submission_serial == 41
			and readback_state.maximum_publication_serial_lag == 4,
		"visible-target readback scheduling does not count as speculative"
	)
	(readback_state.context.device as GroupReadbackDevice).request_result = (
		ERR_UNAVAILABLE
	)
	readback_state.group_active_serial = 43
	var failed_request: Dictionary = (
		cache.request_group_admission_readback(
			readback_state,
			43,
			1
		)
	)
	_expect(
		not bool(failed_request.get("accepted", false))
			and String(failed_request.get("error_id", ""))
			== "GDGS_GROUP_READBACK_REQUEST_FAILED"
			and readback_state.speculative_submission_count == 1
			and readback_state.last_speculative_submission_serial == 41
			and readback_state.maximum_publication_serial_lag == 4,
		"failed speculative readback request does not count or advance diagnostics"
	)
	var initial_state = (
		GaussianPagedGpuStateCacheScript.ViewState.new()
	)
	initial_state.view_identity = "headless-initial-publication"
	initial_state.view_generation = 12
	initial_state.workspace_layout = {"pair_capacity": 1024}
	initial_state.group_readbacks[1] = _publication_metadata(
		12,
		1,
		-1,
		1201
	)
	cache._refresh_group_readback_compatibility(initial_state)
	cache._on_group_admission_readback(
		_accepted_group_telemetry(1, 12, 1),
		initial_state,
		1
	)
	_expect(
		initial_state.last_published_group_serial == 1
			and initial_state.last_published_camera_frame == 1201
			and initial_state.speculative_publication_count == 0,
		"initial target establishes serial and camera-frame baselines without a speculative swap"
	)

func _run_paged_v4_group_serial_continuity_tests() -> void:
	_expect(
		GaussianPagedGpuStateCacheScript.next_group_serial_after_committed(
			null
		) == 1,
		"v4 serial continuity starts at one when no committed view exists"
	)
	var committed := GaussianPagedGpuStateCacheScript.ViewState.new()
	committed.group_next_serial = 7
	committed.group_active_serial = 13
	committed.last_published_group_serial = 17
	committed.last_speculative_submission_serial = 19
	committed.last_group_completion_result = {
		"submission_serial": 23
	}
	var expected_after_completion := (
		GaussianPagedGpuStateCacheScript.next_group_serial_after_committed(
			committed
		)
	)
	_expect(
		expected_after_completion == 24,
		"v4 candidate serial follows the maximum committed active/published/speculative/completion serial"
	)
	committed.group_next_serial = 41
	_expect(
		GaussianPagedGpuStateCacheScript.next_group_serial_after_committed(
			committed
		) == 41,
		"v4 serial continuity preserves an already-advanced committed next serial"
	)

func _run_paged_candidate_motion_liveness_tests() -> void:
	var renderer = GaussianPagedRendererScript.new()
	var candidate = GaussianPagedGpuStateCacheScript.ViewState.new()
	candidate.candidate_build_phase = "count"
	candidate.candidate_build_camera_view = Projection(
		Transform3D.IDENTITY
	)
	candidate.candidate_build_camera_projection = Projection()
	candidate.candidate_build_camera_world_position = Vector3.ZERO
	candidate.candidate_build_depth_capture_alpha = 0.5
	candidate.candidate_build_view_generation = 3
	candidate.candidate_build_registry_revision = 5
	candidate.candidate_build_selection_generation = 7
	candidate.candidate_build_selection_signature = "stable-selection"
	var moving_input := {
		"camera_view": Projection(
			Transform3D(Basis.IDENTITY, Vector3(1.0, 0.0, 0.0))
		),
		"camera_projection": Projection(),
		"camera_world_position": Vector3(1.0, 0.0, 0.0),
		"depth_capture_alpha": 0.5,
		"view_generation": 3,
		"registry_revision": 50,
		"selection_generation": 70,
		"selection_signature": "stable-selection"
	}
	_expect(
		not renderer._candidate_build_matches_input(
			candidate,
			moving_input,
			false
		),
		"v1 candidate identity remains exact-camera atomic"
	)
	_expect(
		renderer._candidate_build_matches_input(
			candidate,
			moving_input,
			true
		),
		"hole-tolerant v2 candidate survives camera motion while its selection stays stable"
	)
	var newer_camera_generation := moving_input.duplicate(true)
	newer_camera_generation["view_generation"] = 4
	_expect(
		not renderer._candidate_build_matches_input(
			candidate,
			newer_camera_generation,
			true,
			false
		),
		"v2 candidate identity retains exact camera generation semantics"
	)
	_expect(
		renderer._candidate_build_matches_input(
			candidate,
			newer_camera_generation,
			true,
			true
		),
		"v3 candidate survives camera-generation drift for bounded completion"
	)
	var changed_selection := moving_input.duplicate(true)
	changed_selection["selection_signature"] = "new-selection"
	_expect(
		not renderer._candidate_build_matches_input(
			candidate,
			changed_selection,
			true
		),
		"hole-tolerant candidate still restarts when selected content changes"
	)
	candidate.candidate_build_frontier_payload_epoch = 3
	var same_frontier_epoch := moving_input.duplicate(true)
	same_frontier_epoch["frontier_payload_epoch"] = 3
	var changed_frontier_epoch := same_frontier_epoch.duplicate(true)
	changed_frontier_epoch["frontier_payload_epoch"] = 4
	_expect(
		renderer._candidate_build_matches_input(
			candidate,
			same_frontier_epoch,
			true,
			true
		)
			and not renderer._candidate_build_matches_input(
				candidate,
				changed_frontier_epoch,
				true,
				true
			),
		"v3 candidate survives heartbeat drift but restarts when the frontier payload epoch changes"
	)
	var completed = GaussianPagedGpuStateCacheScript.ViewState.new()
	completed.last_complete_camera_valid = true
	completed.last_complete_camera_view = moving_input["camera_view"]
	completed.last_complete_camera_projection = moving_input[
		"camera_projection"
	]
	completed.last_complete_camera_world_position = moving_input[
		"camera_world_position"
	]
	completed.last_complete_depth_capture_alpha = float(
		moving_input["depth_capture_alpha"]
	)
	completed.last_complete_frontier_payload_epoch = 3
	var legacy_completed_input := moving_input.duplicate(true)
	var current_completed_input := moving_input.duplicate(true)
	current_completed_input["frontier_payload_epoch"] = 3
	var invalidated_completed_input := moving_input.duplicate(true)
	invalidated_completed_input["frontier_payload_epoch"] = 4
	_expect(
		renderer._complete_camera_matches(
			completed,
			legacy_completed_input
		)
			and renderer._complete_camera_matches(
				completed,
				current_completed_input
			)
			and not renderer._complete_camera_matches(
				completed,
				invalidated_completed_input
			),
		"frontier payload changes invalidate a static completed v3 texture without changing legacy camera reuse"
	)

	var v1_cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		v1_cache.set_streaming_profile({
			"profile_identity":
				"gdspatial.gaussian.streaming_profile.v1"
		}) == OK
			and not v1_cache.is_hole_tolerant_candidate_progress_enabled()
			and not v1_cache.is_page_ready_frontier_enabled(),
		"v1 profile does not enable moving candidate progress"
	)
	var v2_cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		v2_cache.set_streaming_profile({
			"profile_identity":
				"gdspatial.gaussian.streaming_profile.v2",
			"v2_policy": {
				"hole_tolerant_initial_publication": true
			}
		}) == OK
			and v2_cache.is_hole_tolerant_candidate_progress_enabled()
			and not v2_cache.is_page_ready_frontier_enabled(),
		"explicit hole-tolerant v2 profile enables moving candidate progress"
	)
	var v3_policy := {
		"publication_policy": "PAGE_READY_FRONTIER",
		"interactive_maximum_screen_space_error": 1024.0,
		"quality_settle_delay_seconds": 0.25,
		"interactive_render_scale": 0.5,
		"settled_render_scale": 0.75,
		"page_upload_slice_bytes": 4 * 1024 * 1024,
		"loading_descendant_limit": 32,
		"enable_interactive_enhancement": true,
		"base_layout_identity": "gdspatial.gaussian.base.f32x16.v1",
		"enhancement_layout_identity": "gdspatial.gaussian.enhancement.sh_rest_f32.v1",
		"compositor_identity": "gdspatial.gaussian.compositor.page_tile_kway.v1",
		"compositor_tile_size": 16,
		"compositor_maximum_pages_per_tile": 32,
		"compositor_maximum_pairs_per_tile": 8192,
		"compositor_maximum_pairs_per_view": 8_388_608
	}
	var v3_profile := {
		"profile_identity":
			"gdspatial.gaussian.streaming_profile.v3",
		"v3_policy": v3_policy
	}
	var v3_cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		v3_cache.set_streaming_profile(v3_profile) == OK
			and v3_cache.is_page_ready_frontier_enabled()
			and v3_cache.is_hole_tolerant_candidate_progress_enabled(),
		"complete page-ready-frontier v3 profile enables both v3 progress gates"
	)
	var v4_v3_policy: Dictionary = v3_policy.duplicate(true)
	v4_v3_policy["settled_maximum_screen_space_error"] = 16.0
	var v4_policy := {
		"publication_policy": "HIERARCHICAL_CHUNK_FRONTIER",
		"hierarchical_interactive_error_pixels": 16.0,
		"hierarchical_settled_error_pixels": 1.0,
		"hierarchical_interactive_maximum_lod_index": 1,
		"hierarchical_maximum_active_splats_per_view": 4_194_304,
		"hierarchical_maximum_count_chunks_per_frame": 4,
		"hierarchical_maximum_upgrade_chunks_per_frame": 2,
		"hierarchical_maximum_presented_camera_age_frames": 4,
		"hierarchical_transition_policy": "ATOMIC_PREFIX_SWAP",
		"sidecar_schema":
			"gdspatial.gaussian.hierarchical_tileset_sidecar.v1",
		"base_layout_identity": "gdspatial.gaussian.base.f32x16.v1"
	}
	var v4_profile := {
		"profile_identity":
			"gdspatial.gaussian.streaming_profile.v4",
		"v3_policy": v4_v3_policy,
		"v4_policy": v4_policy
	}
	var v4_cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		v4_cache.set_streaming_profile(v4_profile) == OK
			and v4_cache.is_page_ready_frontier_enabled()
			and v4_cache.is_page_tile_compositor_enabled()
			and v4_cache.is_hole_tolerant_candidate_progress_enabled(),
		"approved v4 profile reuses the v3 page-ready frontier and compositor"
	)
	var v4_snapshot: Dictionary = v4_cache.get_residency_snapshot()
	_expect(
		String(v4_snapshot.get("streaming_profile_identity", ""))
			== "gdspatial.gaussian.streaming_profile.v4"
			and bool(v4_snapshot.get(
				"hierarchical_chunk_frontier_enabled",
				false
			))
			and Dictionary(v4_snapshot.get("v4_policy", {})) == v4_policy
			and Dictionary(v4_snapshot.get("v3_policy", {})) == v4_v3_policy,
		"v4 snapshot exposes its identity plus both inherited and hierarchical policies"
	)
	var v4_missing_field: Dictionary = v4_profile.duplicate(true)
	Dictionary(v4_missing_field["v4_policy"]).erase("sidecar_schema")
	var v4_missing_cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		v4_missing_cache.set_streaming_profile(v4_missing_field)
			== ERR_INVALID_PARAMETER
			and not v4_missing_cache.is_page_ready_frontier_enabled(),
		"v4 profile missing a required sidecar field is rejected"
	)
	var v4_out_of_range: Dictionary = v4_profile.duplicate(true)
	Dictionary(v4_out_of_range["v4_policy"])[
		"hierarchical_maximum_count_chunks_per_frame"
	] = 65
	var v4_range_cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		v4_range_cache.set_streaming_profile(v4_out_of_range)
			== ERR_INVALID_PARAMETER,
		"v4 profile rejects a count-work ceiling above the approved range"
	)
	var v4_bad_transition: Dictionary = v4_profile.duplicate(true)
	Dictionary(v4_bad_transition["v4_policy"])[
		"hierarchical_transition_policy"
	] = "CROSS_FADE"
	var v4_transition_cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		v4_transition_cache.set_streaming_profile(v4_bad_transition)
			== ERR_INVALID_PARAMETER,
		"v4 profile rejects an unapproved transition policy"
	)
	var v4_bad_compositor: Dictionary = v4_profile.duplicate(true)
	Dictionary(v4_bad_compositor["v3_policy"])["compositor_tile_size"] = 32
	var v4_compositor_cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		v4_compositor_cache.set_streaming_profile(v4_bad_compositor)
			== ERR_INVALID_PARAMETER,
		"v4 profile rejects a v3 compositor tile-size mismatch"
	)
	var v4_missing_v3_field: Dictionary = v4_profile.duplicate(true)
	Dictionary(v4_missing_v3_field["v3_policy"]).erase(
		"compositor_maximum_pairs_per_view"
	)
	var v4_missing_v3_cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		v4_missing_v3_cache.set_streaming_profile(v4_missing_v3_field)
			== ERR_INVALID_PARAMETER,
		"v4 profile missing a required inherited v3 compositor field is rejected"
	)
	var v4_switch_cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		v4_switch_cache.set_streaming_profile(v3_profile) == OK,
		"v3 baseline installs before an unloaded v4 switch"
	)
	v4_switch_cache._native_configured = true
	_expect(
		v4_switch_cache.set_streaming_profile(v4_profile) == OK
			and String(v4_switch_cache._streaming_profile.get(
				"profile_identity",
				""
			)) == "gdspatial.gaussian.streaming_profile.v4"
			and v4_switch_cache._native_profile_configuration(v3_profile)
				== v4_switch_cache._native_profile_configuration(v4_profile),
		"unloaded v3/v4 switch reuses equal native budget while retaining distinct cache identity"
	)
	v4_switch_cache._views["v4-live-profile-view"] = (
		GaussianPagedGpuStateCacheScript.ViewState.new()
	)
	_expect(
		v4_switch_cache.set_streaming_profile(v3_profile) == ERR_BUSY,
		"live v4 cache rejects a v3 identity switch until its views are unloaded"
	)
	v4_switch_cache._views.clear()
	var reloaded_v3_profile: Dictionary = v3_profile.duplicate(true)
	var reloaded_v3_policy: Dictionary = reloaded_v3_profile["v3_policy"]
	reloaded_v3_policy["interactive_maximum_screen_space_error"] = 256.0
	v3_cache._native_configured = true
	_expect(
		v3_cache.set_streaming_profile(reloaded_v3_profile) == OK
			and is_equal_approx(
				float(v3_cache._v3_policy.get(
					"interactive_maximum_screen_space_error",
					0.0
				)),
				256.0
			),
		"drained v3 cache accepts an unloaded-only SSE profile replacement"
	)
	var changed_native_profile: Dictionary = reloaded_v3_profile.duplicate(true)
	var changed_native_policy: Dictionary = changed_native_profile["v3_policy"]
	changed_native_policy["page_upload_slice_bytes"] = 8 * 1024 * 1024
	_expect(
		v3_cache.set_streaming_profile(changed_native_profile) == ERR_BUSY,
		"configured v3 cache rejects a native-budget replacement without teardown"
	)
	var live_v3_profile: Dictionary = reloaded_v3_profile.duplicate(true)
	var live_v3_policy: Dictionary = live_v3_profile["v3_policy"]
	live_v3_policy["interactive_maximum_screen_space_error"] = 128.0
	v3_cache._views["live-profile-view"] = (
		GaussianPagedGpuStateCacheScript.ViewState.new()
	)
	_expect(
		v3_cache.set_streaming_profile(live_v3_profile) == ERR_BUSY,
		"live v3 cache rejects an in-generation SSE profile replacement"
	)
	v3_cache._views.clear()
	var reusable_state = GaussianPagedGpuStateCacheScript.ViewState.new()
	reusable_state.context = RefCounted.new()
	reusable_state.view_generation = 3
	reusable_state.selection_signature = "stable-selection"
	reusable_state.texture_size = Vector2i(640, 360)
	reusable_state.logical_point_count = 1024
	_expect(
		not v3_cache._state_matches(
			reusable_state,
			4,
			"stable-selection",
			Vector2i(640, 360),
			1024,
			false
		),
		"legacy workspace identity retains exact camera generation"
	)
	_expect(
		v3_cache._state_matches(
			reusable_state,
			4,
			"stable-selection",
			Vector2i(640, 360),
			1024,
			true
		),
		"v3 reuses a bounded workspace across camera generations"
	)
	v3_cache._configured_overlap_pairs_per_view = 8_388_608
	v3_cache._configured_sort_workspace_bytes_per_view = 512 * 1024 * 1024
	v3_cache._workspace_budget_bytes = 512 * 1024 * 1024
	var v3_interactive_workspace: Dictionary = (
		v3_cache._compute_view_workspace_accounting(
			384_949,
			22,
			Vector2i(1912, 1000)
		)
	)
	_expect(
		bool(v3_interactive_workspace.get("valid", false))
			and int(v3_interactive_workspace.get(
				"render_target_count",
				0
			)) >= 2,
		"approved near-4K interactive v3 workspace admits a speculative target"
	)
	var v3_settled_workspace: Dictionary = (
		v3_cache._compute_view_workspace_accounting(
			384_949,
			22,
			Vector2i(3824, 2000)
		)
	)
	_expect(
		bool(v3_settled_workspace.get("valid", false))
			and int(v3_settled_workspace.get(
				"render_target_count",
				0
			)) >= 2
			and int(v3_settled_workspace.get(
				"minimum_render_target_count",
				0
			)) == 2,
		"approved near-4K settled v3 workspace reserves a speculative target"
	)
	v3_cache.record_admission_snapshot(null, {
		"schema": "gdgs-paged-group-admission-v1",
		"accepted": true,
		"emitted_pairs": 2048,
		"maximum_pairs_per_tile": 512,
		"compositor_denial_reason": ""
	})
	v3_cache.record_responsive_frame_telemetry({
		"camera_generation": 9,
		"presented_camera_generation": 7,
		"presented_camera_age_frames": 2,
		"quality_state": "INTERACTIVE",
		"effective_maximum_screen_space_error": 1024.0,
		"effective_render_scale": 0.5,
		"settle_elapsed_seconds": 0.1,
		"publication_serial": 4,
		"displayed_content_identities": ["page-a"]
	})
	var responsive_telemetry := v3_cache.get_latest_telemetry()
	var responsive_required_keys := [
		"profile_identity",
		"selected_uris",
		"render_frontier_uris",
		"displayed_page_uris",
		"camera_generation",
		"presented_camera_generation",
		"presented_camera_age_frames",
		"quality_state",
		"effective_maximum_screen_space_error",
		"effective_render_scale",
		"settle_elapsed_seconds",
		"base_ready_pages",
		"enhancement_ready_pages",
		"base_resident_bytes",
		"enhancement_resident_bytes",
		"upload_bytes_this_frame",
		"oldest_ready_base_age_frames",
		"oldest_queue_age_frames_by_tier",
		"emitted_pairs",
		"maximum_pairs_per_tile",
		"compositor_denial_reason",
		"projection_gpu_usec",
		"sort_or_range_gpu_usec",
		"compositor_gpu_usec",
		"publication_serial",
		"pending_completion_count"
	]
	var responsive_keys_complete := true
	for required_key: String in responsive_required_keys:
		responsive_keys_complete = (
			responsive_keys_complete
			and responsive_telemetry.has(required_key)
		)
	_expect(
		String(responsive_telemetry.get("schema", ""))
			== "gdspatial.gaussian.responsive_streaming_telemetry.v1"
			and responsive_keys_complete
			and int(responsive_telemetry.get(
				"presented_camera_age_frames",
				-1
			)) == 2
			and int(responsive_telemetry.get(
				"maximum_pairs_per_tile",
				-1
			)) == 512,
		"v3 responsive telemetry exposes every frozen contract key"
	)
	var v3_missing_field_profile: Dictionary = v3_profile.duplicate(true)
	var v3_missing_field_policy: Dictionary = v3_missing_field_profile[
		"v3_policy"
	]
	v3_missing_field_policy.erase("enhancement_layout_identity")
	var v3_missing_field_cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		v3_missing_field_cache.set_streaming_profile(
			v3_missing_field_profile
		) == ERR_INVALID_PARAMETER
			and not v3_missing_field_cache.is_page_ready_frontier_enabled(),
		"v3 profile missing a required layout identity is rejected"
	)
	var v3_wrong_compositor_profile: Dictionary = v3_profile.duplicate(true)
	var v3_wrong_compositor_policy: Dictionary = v3_wrong_compositor_profile[
		"v3_policy"
	]
	v3_wrong_compositor_policy[
		"compositor_identity"
	] = "gdspatial.gaussian.compositor.unknown.v1"
	var v3_wrong_compositor_cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		v3_wrong_compositor_cache.set_streaming_profile(
			v3_wrong_compositor_profile
		) == ERR_INVALID_PARAMETER
			and not v3_wrong_compositor_cache.is_page_ready_frontier_enabled(),
		"v3 profile with an unknown compositor identity is rejected"
	)
	var selection_a := {
		"active_references": [{
			"source_kind": "tileset",
			"owner_identity": "owner",
			"reference_id": 11,
			"page_id": 13,
			"point_count": 17,
			"selection_generation": 19,
			"model_transform": Transform3D.IDENTITY
		}]
	}
	var selection_b := selection_a.duplicate(true)
	selection_b["active_references"][0]["reference_id"] = 29
	selection_b["active_references"][0]["selection_generation"] = 23
	_expect(
		v2_cache._active_selection_signature(selection_a, true)
			!= v2_cache._active_selection_signature(selection_b, true),
		"v1 atomic selection identity includes the native generation"
	)
	_expect(
		v2_cache._active_selection_signature(selection_a, false)
			== v2_cache._active_selection_signature(selection_b, false),
		"hole-tolerant selection identity ignores generation and reference churn"
	)
	_expect(
		renderer._hole_tolerant_candidate_can_replace_fallback(
			{"accepted": true},
			true
		),
		"an accepted hole-tolerant candidate can replace a blocked fallback"
	)
	_expect(
		not renderer._hole_tolerant_candidate_can_replace_fallback(
			{"accepted": false},
			true
		)
			and not renderer._hole_tolerant_candidate_can_replace_fallback(
				{"accepted": true},
				false
			),
		"rejected candidates and v1 candidates retain fallback priority"
	)

	var committed = GaussianPagedGpuStateCacheScript.ViewState.new()
	committed.last_complete_camera_valid = true
	committed.last_complete_camera_view = Projection(
		Transform3D.IDENTITY
	)
	committed.last_complete_camera_projection = Projection()
	committed.last_complete_camera_world_position = Vector3.ZERO
	committed.last_complete_depth_capture_alpha = 0.5
	_expect(
		not renderer._hole_tolerant_candidate_has_priority(
			candidate,
			committed,
			moving_input,
			false
		),
		"an in-progress v3 candidate yields before a current-camera fallback refresh is recorded"
	)
	candidate.candidate_fallback_refresh_submitted = true
	candidate.candidate_fallback_refresh_view_generation = int(
		moving_input["view_generation"]
	)
	_expect(
		renderer._hole_tolerant_candidate_has_priority(
			candidate,
			committed,
			moving_input,
			false
		),
		"a v3 candidate resumes after the current-camera fallback refresh generation is recorded"
	)
	candidate.candidate_fallback_refresh_submitted = false
	candidate.candidate_fallback_refresh_view_generation = 0
	candidate.candidate_build_phase = "idle"
	_expect(
		not renderer._hole_tolerant_candidate_has_priority(
			candidate,
			committed,
			moving_input,
			false
		),
		"an idle candidate first permits one current-camera fallback refresh"
	)
	_expect(
		renderer._hole_tolerant_candidate_has_priority(
			candidate,
			committed,
			moving_input,
			true
		),
		"a blocked fallback yields to the hole-tolerant candidate on the next frame"
	)
	var cleanup_state = GaussianPagedGpuStateCacheScript.ViewState.new()
	cleanup_state.candidate_fallback_refresh_submitted = true
	cleanup_state.candidate_fallback_refresh_view_generation = 31
	v2_cache._finalize_view_state_cleanup(cleanup_state)
	_expect(
		not cleanup_state.candidate_fallback_refresh_submitted
			and cleanup_state.candidate_fallback_refresh_view_generation == 0,
		"view cleanup clears the candidate fallback refresh latch and generation"
	)
	var stable_failure_cache = GaussianPagedGpuStateCacheScript.new()
	var stable_failure_retry_key := {
		"selection_signature": "stable-selection",
		"frontier_payload_epoch": 3,
		"texture_size": Vector2i(640, 360),
		"pair_capacity": 4_725_056,
		"view_generation": 11,
		"camera_generation": 11
	}
	var deferred_candidate = (
		GaussianPagedGpuStateCacheScript.ViewState.new()
	)
	deferred_candidate.view_identity = "pair-capacity-retry-hold"
	deferred_candidate.view_generation = 11
	deferred_candidate.selection_generation = 17
	deferred_candidate.selection_signature = "stable-selection"
	deferred_candidate.texture_size = Vector2i(640, 360)
	deferred_candidate.page_tile_compositor_enabled = true
	deferred_candidate.active_references.assign([{
		"page_id": 23,
		"point_count": 29
	}])
	stable_failure_cache._candidate_views[
		deferred_candidate.view_identity
	] = deferred_candidate
	var deferred_error: Error = (
		stable_failure_cache.defer_candidate_pair_capacity_retry(
			deferred_candidate,
			{
				"error_id": "GDGS_PAIR_CAPACITY_EXCEEDED",
				"requested_pairs": 16,
				"pair_capacity": 10
			},
			stable_failure_retry_key
		)
	)
	var deferred_failures: Dictionary = (
		stable_failure_cache.get_transition_snapshot().get(
			"failed_selections",
			{}
		)
	)
	_expect(
		deferred_error == OK
			and stable_failure_cache.get_candidate_view_state(
				deferred_candidate.view_identity
			) == null
			and deferred_failures.has(
				deferred_candidate.view_identity
			),
		"v3 pair-capacity rejection installs one stable retry hold and releases its candidate workspace"
	)
	var active_retry_key: Dictionary = stable_failure_retry_key.duplicate(true)
	active_retry_key["view_generation"] = 12
	active_retry_key["camera_generation"] = 12
	_expect(
		stable_failure_cache._stable_failure_retry_key_matches(
			stable_failure_retry_key,
			active_retry_key
		),
		"v3 pair-capacity stable failure survives camera-generation drift"
	)
	for changed_key: String in [
		"selection_signature",
		"frontier_payload_epoch",
		"texture_size",
		"pair_capacity"
	]:
		var changed_retry_key: Dictionary = active_retry_key.duplicate(true)
		match changed_key:
			"selection_signature":
				changed_retry_key[changed_key] = "changed-selection"
			"frontier_payload_epoch":
				changed_retry_key[changed_key] = 4
			"texture_size":
				changed_retry_key[changed_key] = Vector2i(1280, 720)
			"pair_capacity":
				changed_retry_key[changed_key] = 4_725_057
		_expect(
			not stable_failure_cache._stable_failure_retry_key_matches(
				stable_failure_retry_key,
				changed_retry_key
			),
			"v3 pair-capacity stable failure clears when %s changes" % changed_key
		)
	var diagnostic_cache = GaussianPagedGpuStateCacheScript.new()
	var diagnostic_candidate = (
		GaussianPagedGpuStateCacheScript.ViewState.new()
	)
	diagnostic_candidate.view_identity = "candidate-diagnostics"
	diagnostic_candidate.view_generation = 31
	diagnostic_candidate.active_references.assign([
		{"page_id": 7},
		{"page_id": 11},
	])
	diagnostic_candidate.logical_point_count = 12_345_678
	diagnostic_candidate.scratch_point_capacity = 13_000_000
	diagnostic_candidate.raster_point_count = 9_876_543
	diagnostic_candidate.accounted_workspace_bytes = 456_789
	diagnostic_candidate.candidate_build_phase = "full"
	diagnostic_candidate.candidate_build_completed_phase_units = 17
	diagnostic_cache._candidate_views[
		diagnostic_candidate.view_identity
	] = diagnostic_candidate
	var diagnostic_snapshot: Dictionary = (
		diagnostic_cache.get_residency_snapshot()
	)
	var diagnostic_candidates := Array(
		diagnostic_snapshot.get("candidate_views", [])
	)
	var diagnostic_row := (
		Dictionary(diagnostic_candidates[0])
		if diagnostic_candidates.size() == 1
		else {}
	)
	_expect(
		diagnostic_row.get("active_reference_count", -1) == 2
			and diagnostic_row.get("logical_point_count", -1)
				== 12_345_678
			and diagnostic_row.get("scratch_point_capacity", -1)
				== 13_000_000
			and diagnostic_row.get("raster_point_count", -1)
				== 9_876_543
			and diagnostic_row.get("accounted_workspace_bytes", -1)
				== 456_789,
		"candidate diagnostics expose hidden replacement workload separately from the visible committed view"
	)

func _run_paged_cross_size_retention_tests() -> void:
	var cache = GaussianPagedGpuStateCacheScript.new()
	var committed = GaussianPagedGpuStateCacheScript.ViewState.new()
	committed.view_identity = "v3-cross-size-retention"
	committed.context = RefCounted.new()
	committed.committed = true
	committed.has_complete_submission = true
	committed.texture_size = Vector2i(640, 360)
	committed.last_complete_camera_valid = true
	committed.last_complete_camera_view = Projection(
		Transform3D.IDENTITY
	)
	committed.last_complete_camera_projection = Projection()
	committed.last_complete_camera_world_position = Vector3.ZERO
	committed.last_complete_depth_capture_alpha = 0.5
	committed.descriptors["render_texture"] = {"rid": RID()}
	committed.descriptors["depth_texture"] = {"rid": RID()}
	cache._views[committed.view_identity] = committed

	var preparation_failure := {
		"accepted": false,
		"error_id": "GDGS_PAGE_PREPARATION_FAILED"
	}
	var result: Dictionary = GaussianPagedRendererScript.new()._render_committed_or_retain(
		cache,
		committed.view_identity,
		Vector2i(1280, 720),
		Transform3D.IDENTITY,
		Projection(),
		Vector3.ZERO,
		0.5,
		preparation_failure
	)
	_expect(
		not result.is_empty(),
		"v3 cross-size preparation failure retains the complete committed submission"
	)
	_expect(
		bool(result.get("retained_previous_submission", false)),
		"v3 cross-size preparation failure marks the returned submission as retained"
	)
	_expect(
		result.get("source_texture_size", Vector2i.ZERO) == committed.texture_size,
		"v3 retained submission exposes its committed source texture size"
	)

func _run_paged_initial_frontier_interleave_tests() -> void:
	var cache = GaussianPagedGpuStateCacheScript.new()
	var texture_size := Vector2i(320, 180)
	var reference_a := _frontier_reference(11, "hash-a")
	var reference_b := _frontier_reference(22, "hash-b")
	var reference_c := _frontier_reference(33, "hash-c")
	var candidate := GaussianPagedGpuStateCacheScript.ViewState.new()
	candidate.texture_size = texture_size
	candidate.active_references.assign([reference_a.duplicate(true)])
	var active_a_plus_b := {
		"active_references": [
			reference_a.duplicate(true),
			reference_b.duplicate(true)
		]
	}
	_expect(
		cache.candidate_is_stable_subset_of_active_frontier(
			candidate,
			active_a_plus_b,
			texture_size
		),
		"v3 initial candidate A is a stable subset of frontier A+B"
	)
	_expect(
		not cache.candidate_is_stable_subset_of_active_frontier(
			candidate,
			{
				"active_references": [
					reference_b.duplicate(true),
					reference_c.duplicate(true)
				]
			},
			texture_size
		),
		"v3 initial candidate A is rejected when it is absent from frontier B+C"
	)

	var changed_hash := reference_a.duplicate(true)
	changed_hash["content_hash"] = "hash-a-changed"
	_expect(
		not cache.candidate_is_stable_subset_of_active_frontier(
			candidate,
			{
				"active_references": [
					changed_hash,
					reference_b.duplicate(true)
				]
			},
			texture_size
		),
		"v3 frontier promotion rejects same page_id with changed content hash"
	)

	var changed_layout := reference_a.duplicate(true)
	changed_layout["layout_version"] = 9
	_expect(
		not cache.candidate_is_stable_subset_of_active_frontier(
			candidate,
			{
				"active_references": [
					changed_layout,
					reference_b.duplicate(true)
				]
			},
			texture_size
		),
		"v3 frontier promotion rejects same page_id with changed layout"
	)

	var changed_transform := reference_a.duplicate(true)
	changed_transform["model_transform"] = Transform3D(
		Basis.IDENTITY,
		Vector3(1.0, 0.0, 0.0)
	)
	_expect(
		not cache.candidate_is_stable_subset_of_active_frontier(
			candidate,
			{
				"active_references": [
					changed_transform,
					reference_b.duplicate(true)
				]
			},
			texture_size
		),
		"v3 frontier promotion rejects same page_id with changed transform"
	)

	# The promotion path must leave an in-flight candidate alone until its
	# admission callback arrives. This data-level guard uses no native object:
	# the renderer returns before any commit/native frame-boundary call.
	var pending_cache = GaussianPagedGpuStateCacheScript.new()
	var pending_candidate = (
		GaussianPagedGpuStateCacheScript.ViewState.new()
	)
	pending_candidate.view_identity = "initial-frontier-pending"
	pending_candidate.context = RefCounted.new()
	pending_candidate.texture_size = texture_size
	pending_candidate.page_tile_compositor_enabled = true
	pending_candidate.active_references.assign([
		reference_a.duplicate(true)
	])
	pending_candidate.group_readbacks[17] = _publication_metadata(
		1,
		1,
		-1
	)
	pending_cache._refresh_group_readback_compatibility(
		pending_candidate
	)
	pending_cache._candidate_views[
		pending_candidate.view_identity
	] = pending_candidate
	var pending_promotion: Dictionary = (
		GaussianPagedRendererScript.new()._promote_ready_initial_frontier(
			pending_cache,
			{
				"view_identity": pending_candidate.view_identity,
				"active_references": [
					reference_a.duplicate(true),
					reference_b.duplicate(true)
				]
			},
			[],
			texture_size
		)
	)
	_expect(
		pending_promotion.is_empty()
			and pending_cache.is_group_admission_pending(
				pending_candidate
			)
			and pending_cache.get_committed_view_state(
				pending_candidate.view_identity
			) == null,
		"v3 initial frontier keeps a pending candidate unpromoted until readback"
	)

func _run_cesium_frontier_upload_contract_tests() -> void:
	for check: Dictionary in CesiumFrontierUploadContract.assertions():
		_expect(
			bool(check.get("condition", false)),
			String(check.get("message", "Cesium frontier upload contract assertion"))
		)

func _run_conservative_occlusion_macro_grid_contract_tests() -> void:
	for check: Dictionary in ConservativeOcclusionMacroGridContract.assertions():
		_expect(
			bool(check.get("condition", false)),
			String(check.get(
				"message",
				"conservative occlusion macro-grid contract assertion"
			))
		)

func _run_occlusion_query_lifecycle_source_contract_tests() -> void:
	var render_manager_source := FileAccess.get_file_as_string(
		"res://addons/gdgs/runtime/render/gaussian_render_manager.gd"
	)
	_expect(
		"func render_for_compositor(" in render_manager_source
			and "if _shutdown_started:\n\t\treturn {}" in render_manager_source,
		"compositor rendering rejects new work once shutdown starts"
	)

	var cache_source := FileAccess.get_file_as_string(
		"res://addons/gdgs/runtime/render/gaussian_paged_gpu_state_cache.gd"
	)
	var async_readback_anchor := cache_source.find(
		"\"_on_occlusion_query_readback\""
	)
	var async_request_anchor := cache_source.find(
		"\tvar request_error: Error =",
		async_readback_anchor
	)
	var async_failure_start := cache_source.find(
		"\n\tif request_error != OK:",
		async_request_anchor
	)
	var async_failure_end := cache_source.find(
		"\n\tstate.occlusion_query_submission_count += 1",
		async_failure_start + 1
	)
	var async_failure_source := ""
	if async_failure_start >= 0 and async_failure_end > async_failure_start:
		async_failure_source = cache_source.substr(
			async_failure_start,
			async_failure_end - async_failure_start
		)
	_expect(
		async_failure_source.find(
			"metadata[\"native_batch_terminal\"] = true"
		) >= 0
			and async_failure_source.find(
				"metadata[\"readback_request_failed\"] = true"
			) >= 0
			and async_failure_source.find(
				"state.occlusion_query_readbacks[batch_serial] = metadata"
			) >= 0
			and "_release_occlusion_query_resources" not in async_failure_source
			and "occlusion_query_readbacks.erase" not in async_failure_source,
		"failed async occlusion readbacks retain terminal metadata and GPU ownership"
	)

	var shutdown_flush_start := cache_source.find(
		"func _flush_occlusion_query_readbacks_for_shutdown("
	)
	var shutdown_flush_end := cache_source.find(
		"\nfunc ",
		shutdown_flush_start + 1
	)
	var shutdown_flush_source := ""
	if shutdown_flush_start >= 0 and shutdown_flush_end > shutdown_flush_start:
		shutdown_flush_source = cache_source.substr(
			shutdown_flush_start,
			shutdown_flush_end - shutdown_flush_start
		)
	var shutdown_failure_start := shutdown_flush_source.find(
		"\t\tif not completion_proven:"
	)
	var shutdown_failure_continue := shutdown_flush_source.find(
		"\n\t\t\tcontinue",
		shutdown_failure_start + 1
	)
	var shutdown_success_release := shutdown_flush_source.find(
		"\n\t\t_release_occlusion_query_resources(state, metadata)",
		shutdown_failure_continue + 1
	)
	var shutdown_failure_source := ""
	if shutdown_failure_start >= 0 and shutdown_failure_continue > shutdown_failure_start:
		shutdown_failure_source = shutdown_flush_source.substr(
			shutdown_failure_start,
			shutdown_failure_continue - shutdown_failure_start
		)
	_expect(
		shutdown_failure_continue > shutdown_failure_start
			and "_release_occlusion_query_resources" not in shutdown_failure_source
			and "occlusion_query_readbacks.erase" not in shutdown_failure_source,
		"failed shutdown occlusion readback proofs keep resources owned"
	)
	_expect(
		shutdown_success_release > shutdown_failure_continue
			and "state.occlusion_query_readbacks.erase(batch_serial)" in shutdown_flush_source,
		"successful shutdown occlusion readback proofs release and erase resources"
	)

	var acquisition_start := cache_source.find(
		"var acquired: Dictionary = _native_runtime.call("
	)
	var acquisition_failure_start := cache_source.find(
		"\tif not bool(acquired.get(\"accepted\", false)):",
		acquisition_start
	)
	var acquisition_failure_end := cache_source.find(
		"\tif int(acquired.get(\"batch_serial\", 0)) <= 0:",
		acquisition_failure_start + 1
	)
	var acquisition_failure_source := ""
	if acquisition_failure_start >= 0 and acquisition_failure_end > acquisition_failure_start:
		acquisition_failure_source = cache_source.substr(
			acquisition_failure_start,
			acquisition_failure_end - acquisition_failure_start
		)
	_expect(
		"_publish_occlusion_unavailable(" in acquisition_failure_source,
		"occlusion acquisition rejection publishes unavailable status"
	)

	var dispatch_start := cache_source.find(
		"func _dispatch_occlusion_query_batch("
	)
	var dispatch_failure_start := cache_source.find(
		"\tif not valid_batch:",
		dispatch_start
	)
	var dispatch_failure_end := cache_source.find(
		"\tvar query_descriptor",
		dispatch_failure_start + 1
	)
	var dispatch_failure_source := ""
	if dispatch_failure_start >= 0 and dispatch_failure_end > dispatch_failure_start:
		dispatch_failure_source = cache_source.substr(
			dispatch_failure_start,
			dispatch_failure_end - dispatch_failure_start
		)
	_expect(
		"_publish_occlusion_unavailable(" in dispatch_failure_source,
		"invalid occlusion query dispatch publishes unavailable status"
	)

	var completion_start := cache_source.find(
		"func _on_occlusion_query_readback("
	)
	var completion_end := cache_source.find(
		"\nfunc ",
		completion_start + 1
	)
	var completion_source := ""
	if completion_start >= 0 and completion_end > completion_start:
		completion_source = cache_source.substr(
			completion_start,
			completion_end - completion_start
		)
	_expect(
		"completion_rejected" in completion_source
			and "_publish_occlusion_unavailable(" in completion_source,
		"rejected occlusion query completion publishes unavailable status"
	)

func _run_occlusion_render_owner_generation_source_contract_tests() -> void:
	var tileset_header_source := FileAccess.get_file_as_string(
		"res://native/include/gdspatial/core/gdspatial_tileset_3d.h"
	)
	_expect(
		"std::uint32_t gaussian_occlusion_render_owner_generation_ = 0;"
			in tileset_header_source,
		"tileset persists the accepted Gaussian occlusion render-owner generation"
	)

	var tileset_source := FileAccess.get_file_as_string(
		"res://native/src/core/gdspatial_tileset_3d.cpp"
	)
	var registration_start := tileset_source.find(
		"const std::uint32_t load_generation ="
	)
	var registration_end := tileset_source.find(
		"\n    gaussian_occlusion_proxy_pool_ = std::move",
		registration_start + 1
	)
	var registration_source := ""
	if registration_start >= 0 and registration_end > registration_start:
		registration_source = tileset_source.substr(
			registration_start,
			registration_end - registration_start
		)
	var registration_call := registration_source.find(
		"gaussian::register_gaussian_occlusion_render_owner("
	)
	var registration_guard := registration_source.find(
		"if (registered !=",
		registration_call + 1
	)
	var registration_save := registration_source.find(
		"gaussian_occlusion_render_owner_generation_ = load_generation;",
		registration_guard + 1
	)
	_expect(
		registration_call >= 0
			and registration_guard > registration_call
			and registration_save > registration_guard,
		"successful occlusion owner registration persists load_generation"
	)

	var pump_start := tileset_source.find(
		"const std::uint32_t render_owner_generation ="
	)
	var pump_end := tileset_source.find("\n#endif", pump_start + 1)
	var pump_source := ""
	if pump_start >= 0 and pump_end > pump_start:
		pump_source = tileset_source.substr(
			pump_start,
			pump_end - pump_start
		)
	_expect(
		"gaussian_occlusion_render_owner_generation_;" in pump_source
			and "update_gaussian_occlusion_render_georeference(" in pump_source
			and "render_owner_generation," in pump_source,
		"occlusion streaming pump uses the persisted render-owner generation"
	)

	var unload_start := tileset_source.find(
		"bool GDSpatialTileset3D::unload()"
	)
	var unload_end := tileset_source.find(
		"\nvoid GDSpatialTileset3D::pump_streaming",
		unload_start + 1
	)
	var unload_source := ""
	if unload_start >= 0 and unload_end > unload_start:
		unload_source = tileset_source.substr(
			unload_start,
			unload_end - unload_start
		)
	_expect(
		unload_source.find("\n    ++generation_;") >= 0
			and unload_source.find("\n    ++generation_;")
				< unload_source.find("\n    set_state(STOPPING);"),
		"public tileset generation advances before the unload drain"
	)

	var drain_start := tileset_source.find(
		"void GDSpatialTileset3D::drain_internal("
	)
	var drain_end := tileset_source.find(
		"\nvoid GDSpatialTileset3D::force_shutdown_from_georeference",
		drain_start + 1
	)
	var drain_source := ""
	if drain_start >= 0 and drain_end > drain_start:
		drain_source = tileset_source.substr(
			drain_start,
			drain_end - drain_start
		)
	var saved_owner_generation := drain_source.find(
		"const std::uint32_t gaussian_occlusion_render_owner_generation =\n"
			+ "        gaussian_occlusion_render_owner_generation_;"
	)
	var begin_owner_shutdown := drain_source.find(
		"gaussian::begin_gaussian_occlusion_render_owner_shutdown(\n"
			+ "            get_instance_id(),\n"
			+ "            gaussian_occlusion_render_owner_generation);",
		saved_owner_generation + 1
	)
	var request_owner_drain := drain_source.find(
		"gaussian::request_gaussian_occlusion_render_owner_drain(\n"
			+ "            get_instance_id(),\n"
			+ "            gaussian_occlusion_render_owner_generation);",
		begin_owner_shutdown + 1
	)
	var clear_owner_generation := drain_source.find(
		"gaussian_occlusion_render_owner_generation_ = 0;",
		request_owner_drain + 1
	)
	_expect(
		saved_owner_generation >= 0
			and begin_owner_shutdown > saved_owner_generation
			and request_owner_drain > begin_owner_shutdown
			and clear_owner_generation > request_owner_drain,
		"occlusion drain uses the saved owner generation for begin/drain then clears it"
	)

func _run_occlusion_profile_gate_tests() -> void:
	# The v3 profile remains a valid legacy path when no occlusion profile is
	# configured.  This is intentionally tested before exercising the opt-in
	# gate below so a future default-on change cannot hide behind the positive
	# candidate fixture.
	var legacy_cache = GaussianPagedGpuStateCacheScript.new()
	var v3_profile := _occlusion_test_v3_profile()
	_expect(
		legacy_cache.set_streaming_profile(v3_profile) == OK,
		"v3 profile accepts the frozen page-ready-frontier policy without occlusion"
	)
	var legacy_snapshot := _occlusion_test_frontier_snapshot(0, 1)
	_expect(
		legacy_cache.record_cesium_frontier_snapshot(legacy_snapshot) == OK
			and not bool(
				legacy_cache._resolve_occlusion_summary_configuration(
					Vector2i(64, 64)
				).get("enabled", false)
			),
		"v3 without an occlusion profile keeps the summary path disabled"
	)

	var cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		cache.set_streaming_profile(v3_profile) == OK,
		"occlusion gate fixture accepts its required v3 streaming profile"
	)
	var valid_profile := _occlusion_test_profile(17, 3)
	_expect(
		cache.set_occlusion_profile(valid_profile) == OK
			and cache._occlusion_profile == valid_profile,
		"approved occlusion identity, candidate SHA, budgets and owner tokens are accepted"
	)
	var matched_snapshot := _occlusion_test_frontier_snapshot(17, 3)
	_expect(
		cache.record_cesium_frontier_snapshot(matched_snapshot) == OK,
		"frontier snapshot with the exact occlusion owner generation is accepted"
	)
	var enabled_summary := cache._resolve_occlusion_summary_configuration(
		Vector2i(64, 64)
	)
	_expect(
		bool(enabled_summary.get("enabled", false))
			and enabled_summary.get("grid", Vector2i.ZERO) == Vector2i(4, 4)
			and int(enabled_summary.get("bytes", 0)) == 4 * 4 * 16,
		"exactly matched v3 frontier enables the bounded 16-byte-per-cell summary"
	)

	var diagnostic_cache = GaussianPagedGpuStateCacheScript.new()
	var diagnostic_state = GaussianPagedGpuStateCacheScript.ViewState.new()
	diagnostic_state.view_identity = "occlusion-unavailable-diagnostic"
	diagnostic_state.view_generation = 8
	diagnostic_state.visible_render_target_index = 0
	diagnostic_cache._views[diagnostic_state.view_identity] = diagnostic_state
	var diagnostic_result := {
		"view_identity": diagnostic_state.view_identity,
		"view_generation": 8,
		"visible_render_target_index": 0,
		"occlusion_summary_available": true,
		"occlusion_presented_world_to_view": Projection(),
		"occlusion_presented_view_to_clip": Projection(),
	}
	_expect(
		String(diagnostic_cache.call(
			&"_occlusion_presented_target_unavailable_reason",
			diagnostic_result,
			null,
			Projection(),
			Projection(),
			8
		)) == "presented_state_context_unavailable",
		"occlusion fail-open diagnostics distinguish a missing render context from a generic unavailable target"
	)
	diagnostic_state.context = RefCounted.new()
	_expect(
		String(diagnostic_cache.call(
			&"_occlusion_presented_target_unavailable_reason",
			diagnostic_result,
			null,
			Projection(),
			Projection(),
			8
		)) == "presented_state_summary_disabled",
		"occlusion fail-open diagnostics identify a disabled committed summary"
	)
	_expect(
		String(diagnostic_cache.call(
			&"_occlusion_presented_target_unavailable_reason",
			diagnostic_result,
			diagnostic_state,
			Projection(),
			Projection(),
			9
		)) == "presented_camera_generation_mismatch",
		"occlusion fail-open diagnostics identify exact-camera generation mismatch"
	)

	var wrong_sha := valid_profile.duplicate(true)
	wrong_sha["approved_candidate_sha256"] = "0".repeat(64)
	_expect(
		cache.set_occlusion_profile(wrong_sha) == ERR_INVALID_PARAMETER
			and cache._occlusion_profile == valid_profile,
		"occlusion gate rejects a candidate SHA mismatch without replacing the valid profile"
	)
	var wrong_identity := valid_profile.duplicate(true)
	wrong_identity["profile_identity"] = "gdspatial.gaussian.occlusion_profile.unknown"
	_expect(
		cache.set_occlusion_profile(wrong_identity) == ERR_INVALID_PARAMETER,
		"occlusion gate rejects an identity mismatch"
	)
	var wrong_budget := valid_profile.duplicate(true)
	wrong_budget["combined_transient_bytes_max"] = int(
		valid_profile["combined_transient_bytes_max"]
		) - 1
	_expect(
		cache.set_occlusion_profile(wrong_budget) == ERR_INVALID_PARAMETER,
		"occlusion gate rejects a transient-budget mismatch"
	)

	var mismatch_cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		mismatch_cache.set_streaming_profile(v3_profile) == OK
			and mismatch_cache.set_occlusion_profile(
				_occlusion_test_profile(17, 3)
			) == OK,
		"generation-mismatch fixture installs the approved profile"
	)
	var wrong_generation_snapshot := _occlusion_test_frontier_snapshot(17, 4)
	var mismatch_result := mismatch_cache.record_cesium_frontier_snapshot(
		wrong_generation_snapshot
	)
	_expect(
		mismatch_result == ERR_CANT_CREATE
			and String(mismatch_cache.get_last_error().get("error_id", ""))
				== "GDGS_OCCLUSION_FRONTIER_IDENTITY_MISMATCH"
			and not bool(
				mismatch_cache._resolve_occlusion_summary_configuration(
					Vector2i(64, 64)
				).get("enabled", false)
			),
		"tileset generation mismatch is rejected and fails open to no occlusion summary"
	)

func _occlusion_test_v3_profile() -> Dictionary:
	return {
		"profile_identity": "gdspatial.gaussian.streaming_profile.v3",
		"v3_policy": {
			"publication_policy": "PAGE_READY_FRONTIER",
			"interactive_maximum_screen_space_error": 1024.0,
			"quality_settle_delay_seconds": 0.25,
			"interactive_render_scale": 0.5,
			"settled_render_scale": 0.75,
			"page_upload_slice_bytes": 4 * 1024 * 1024,
			"loading_descendant_limit": 32,
			"enable_interactive_enhancement": true,
			"base_layout_identity": "gdspatial.gaussian.base.f32x16.v1",
			"enhancement_layout_identity": "gdspatial.gaussian.enhancement.sh_rest_f32.v1",
			"compositor_identity": "gdspatial.gaussian.compositor.page_tile_kway.v1",
			"compositor_tile_size": 16,
			"compositor_maximum_pages_per_tile": 32,
			"compositor_maximum_pairs_per_tile": 8192,
			"compositor_maximum_pairs_per_view": 8_388_608,
		},
	}

func _occlusion_test_profile(tileset_node_id: int, tileset_generation: int) -> Dictionary:
	return {
		"enabled": true,
		"profile_identity": "gdspatial.gaussian.occlusion_profile.v1",
		"approved_candidate_sha256": "787c3d221bebe04af4cd1ccc8a4f7b76cf2e87c68bcbc9ab7804862761563059",
		"policy_identity_token": 1,
		"macro_cell_size_pixels": 16,
		"opaque_threshold": 0.99,
		"depth_bias_view_units": 0.1,
		"depth_epsilon_view_units": 1.0e-5,
		"maximum_result_age_presented_frames": 2,
		"maximum_live_proxies": 4096,
		"maximum_queries_per_frame": 256,
		"maximum_pending_result_batches": 2,
		"maximum_main_thread_results_per_frame": 256,
		"maximum_internal_render_dimension": 4096,
		"gpu_transient_bytes_max": 3_231_872,
		"callback_staging_bytes_max": 41_088,
		"combined_transient_bytes_max": 3_272_960,
		"tileset_node_id": tileset_node_id,
		"tileset_generation": tileset_generation,
	}

func _occlusion_test_frontier_snapshot(
	tileset_node_id: int,
	tileset_generation: int
) -> Dictionary:
	return {
		"schema": "gdspatial.gaussian.frontier_snapshot.v1",
		"snapshot_serial": 1,
		"tileset_node_id": tileset_node_id,
		"tileset_generation": tileset_generation,
		"selection_generation": 1,
		"selection_complete": true,
		"render_frontier_complete": true,
		"selected_uris": [],
		"render_frontier_uris": [],
		"content_uri_by_identity": {},
		"priority_by_content_identity": {},
	}

func _frontier_reference(
	page_id: int,
	content_hash: String,
	layout_version: int = 2,
	model_transform: Transform3D = Transform3D.IDENTITY
) -> Dictionary:
	return {
		"source_kind": "tileset",
		"owner_identity": "frontier-owner",
		"page_id": page_id,
		"content_identity": "frontier-page-%d" % page_id,
		"content_hash": content_hash,
		"point_count": 128,
		"layout_version": layout_version,
		"shader_version": 2,
		"sh_degree": 0,
		"local_aabb_center": Vector3.ZERO,
		"local_aabb_min": Vector3(-1.0, -1.0, -1.0),
		"local_aabb_max": Vector3(1.0, 1.0, 1.0),
		"model_transform": model_transform
	}

func _run_paged_render_target_tests() -> void:
	var v3_policy := {
		"publication_policy": "PAGE_READY_FRONTIER",
		"interactive_maximum_screen_space_error": 1024.0,
		"quality_settle_delay_seconds": 2.0,
		"interactive_render_scale": 0.5,
		"settled_render_scale": 0.75,
		"page_upload_slice_bytes": 4 * 1024 * 1024,
		"loading_descendant_limit": 32,
		"enable_interactive_enhancement": true,
		"base_layout_identity": "gdspatial.gaussian.base.f32x16.v1",
		"enhancement_layout_identity": "gdspatial.gaussian.enhancement.sh_rest_f32.v1",
		"compositor_identity": "gdspatial.gaussian.compositor.page_tile_kway.v1",
		"compositor_tile_size": 16,
		"compositor_maximum_pages_per_tile": 32,
		"compositor_maximum_pairs_per_tile": 8192,
		"compositor_maximum_pairs_per_view": 8_388_608
	}
	var v3_profile := {
		"profile_identity": "gdspatial.gaussian.streaming_profile.v3",
		"v3_policy": v3_policy
	}
	var physical_size := Vector2i(800, 600)
	var camera_transform := Transform3D.IDENTITY
	var camera_projection := Projection()
	var v3_cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		v3_cache.set_streaming_profile(v3_profile) == OK,
		"v3 render-target profile accepts the complete policy"
	)
	var first_frame: Dictionary = v3_cache.resolve_render_target(
		"render-target-view",
		physical_size,
		camera_transform,
		camera_projection,
		99
	)
	_expect(
		String(first_frame.get("quality_state", "")) == "INTERACTIVE"
			and is_equal_approx(float(first_frame.get("effective_render_scale", 0.0)), 0.5)
			and first_frame.get("texture_size", Vector2i.ZERO) == Vector2i(400, 300),
		"v3 first render-target frame uses interactive scale"
	)
	var first_generation := int(first_frame.get("camera_generation", -1))
	var same_camera: Dictionary = v3_cache.resolve_render_target(
		"render-target-view",
		physical_size,
		camera_transform,
		camera_projection,
		123
	)
	_expect(
		int(same_camera.get("camera_generation", -1)) == first_generation,
		"v3 render-target generation is stable for an unchanged camera and viewport"
	)
	var moved_transform := Transform3D(Basis.IDENTITY, Vector3(1.0, 0.0, 0.0))
	var moved_camera: Dictionary = v3_cache.resolve_render_target(
		"render-target-view",
		physical_size,
		moved_transform,
		camera_projection,
		123
	)
	var moved_generation := int(moved_camera.get("camera_generation", -1))
	_expect(
		moved_generation == first_generation + 1
			and String(moved_camera.get("quality_state", "")) == "INTERACTIVE"
			and is_equal_approx(float(moved_camera.get("effective_render_scale", 0.0)), 0.5),
		"v3 camera changes increment generation and return to interactive quality"
	)
	var moving_snapshot: Dictionary = v3_cache.get_residency_snapshot()
	var moving_quality_views: Array = moving_snapshot.get("quality_views", [])
	var moving_quality: Dictionary = (
		moving_quality_views[0] if moving_quality_views.size() == 1 else {}
	)
	_expect(
		moving_quality.get("camera_transform", Transform3D.IDENTITY)
			== moved_transform
			and moving_quality.get("camera_projection", Projection())
			== camera_projection
			and moving_quality.get("physical_size", Vector2i.ZERO)
			== physical_size
			and int(moving_quality.get("camera_generation", -1))
			== moved_generation
			and not bool(moving_quality.get("settled", true)),
		"v3 residency snapshot exposes the generation-bound moving camera state"
	)
	var resized_camera: Dictionary = v3_cache.resolve_render_target(
		"render-target-view",
		Vector2i(1024, 768),
		moved_transform,
		camera_projection,
		123
	)
	_expect(
		int(resized_camera.get("camera_generation", -1)) == moved_generation + 1
			and String(resized_camera.get("quality_state", "")) == "INTERACTIVE"
			and resized_camera.get("texture_size", Vector2i.ZERO) == Vector2i(512, 384),
		"v3 viewport changes increment generation and return to interactive quality"
	)

	for profile_identity in [
		"gdspatial.gaussian.streaming_profile.v1",
		"gdspatial.gaussian.streaming_profile.v2"
	]:
		var legacy_cache = GaussianPagedGpuStateCacheScript.new()
		var legacy_profile := {"profile_identity": profile_identity}
		_expect(
			legacy_cache.set_streaming_profile(legacy_profile) == OK,
			"%s render-target profile accepts legacy mode" % profile_identity
		)
		var legacy_result: Dictionary = legacy_cache.resolve_render_target(
			"legacy-render-target-view",
			physical_size,
			camera_transform,
			camera_projection,
			37
		)
		_expect(
			legacy_result.get("texture_size", Vector2i.ZERO) == physical_size
				and legacy_result.get("physical_size", Vector2i.ZERO) == physical_size
				and is_equal_approx(float(legacy_result.get("effective_render_scale", 0.0)), 1.0)
				and String(legacy_result.get("quality_state", "")) == "LEGACY"
				and int(legacy_result.get("camera_generation", -1)) == 37,
			"%s render target stays at physical size and scale 1" % profile_identity
		)

	var settled_profile: Dictionary = v3_profile.duplicate(true)
	var settled_policy: Dictionary = settled_profile["v3_policy"]
	settled_policy["quality_settle_delay_seconds"] = 0.0
	var settled_cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		settled_cache.set_streaming_profile(settled_profile) == OK,
		"v3 zero-delay settled profile accepts the complete policy"
	)
	var settled_result: Dictionary = settled_cache.resolve_render_target(
		"settled-render-target-view",
		physical_size,
		camera_transform,
		camera_projection,
		1
	)
	_expect(
		String(settled_result.get("quality_state", "")) == "SETTLED"
			and is_equal_approx(float(settled_result.get("effective_render_scale", 0.0)), 0.75)
			and settled_result.get("texture_size", Vector2i.ZERO) == Vector2i(600, 450),
		"v3 zero settle delay selects settled render scale without sleeping"
	)
	var settled_snapshot: Dictionary = settled_cache.get_residency_snapshot()
	var settled_quality_views: Array = settled_snapshot.get("quality_views", [])
	_expect(
		settled_quality_views.size() == 1
			and bool((settled_quality_views[0] as Dictionary).get("settled", false)),
		"v3 residency snapshot marks a zero-delay camera as settled"
	)

	var invalid_cache = GaussianPagedGpuStateCacheScript.new()
	_expect(
		invalid_cache.resolve_render_target(
			"",
			physical_size,
			camera_transform,
			camera_projection,
			1
		).is_empty()
			and invalid_cache.resolve_render_target(
				"invalid-size",
				Vector2i.ZERO,
				camera_transform,
				camera_projection,
				1
			).is_empty()
			and invalid_cache.resolve_render_target(
				"invalid-generation",
				physical_size,
				camera_transform,
				camera_projection,
				0
			).is_empty(),
		"invalid render-target inputs return an empty result"
	)

func _publication_metadata(
	view_generation: int,
	batch_count: int,
	render_target_index: int,
	camera_frame: int = -1
) -> Dictionary:
	return {
		"view_generation": view_generation,
		"camera_frame": camera_frame,
		"expected_batch_count": batch_count,
		"camera_projection": Projection(),
		"camera_view": Projection(),
		"camera_world_position": Vector3.ZERO,
		"depth_capture_alpha": 0.5,
		"render_target_index": render_target_index
	}

func _accepted_group_telemetry(
	submission_serial: int,
	view_generation: int,
	batch_count: int
) -> PackedByteArray:
	var bytes := _group_telemetry_header(
		submission_serial,
		view_generation,
		batch_count
	)
	bytes.encode_u32(16, batch_count)
	bytes.encode_u32(20, batch_count)
	bytes.encode_u32(24, 1)
	bytes.encode_u32(32, 7)
	bytes.encode_u32(40, 7)
	bytes.encode_u32(48, 7)
	return bytes

func _rejected_group_telemetry(
	submission_serial: int,
	view_generation: int,
	batch_count: int
) -> PackedByteArray:
	var bytes := _group_telemetry_header(
		submission_serial,
		view_generation,
		batch_count
	)
	bytes.encode_u32(16, batch_count)
	bytes.encode_u32(20, batch_count)
	bytes.encode_u32(24, 0)
	bytes.encode_u32(28, 1)
	bytes.encode_u32(32, 8)
	bytes.encode_u32(56, 8)
	return bytes

func _group_telemetry_header(
	submission_serial: int,
	view_generation: int,
	batch_count: int
) -> PackedByteArray:
	var bytes := PackedByteArray()
	bytes.resize(
		GaussianPagedProjectionCapacity.GROUP_TELEMETRY_BYTES
	)
	bytes.fill(0)
	bytes.encode_u32(
		0,
		GaussianPagedProjectionCapacity.GROUP_TELEMETRY_LAYOUT_VERSION
	)
	bytes.encode_u32(4, submission_serial)
	bytes.encode_u32(8, view_generation)
	bytes.encode_u32(12, batch_count)
	return bytes

func _run_paged_reference_visibility_tests() -> void:
	var renderer = GaussianPagedRendererScript.new()
	var camera_view := Projection(Transform3D.IDENTITY)
	var common := {
		"model_transform": Transform3D.IDENTITY,
		"point_count": 1
	}
	var front := common.duplicate(true)
	front["local_aabb_min"] = Vector3(-1.0, -1.0, -3.0)
	front["local_aabb_max"] = Vector3(1.0, 1.0, -2.0)
	var behind := common.duplicate(true)
	behind["local_aabb_min"] = Vector3(-1.0, -1.0, 2.0)
	behind["local_aabb_max"] = Vector3(1.0, 1.0, 3.0)
	var crossing := common.duplicate(true)
	crossing["local_aabb_min"] = Vector3(-1.0, -1.0, -1.0)
	crossing["local_aabb_max"] = Vector3(1.0, 1.0, 1.0)
	var translated := front.duplicate(true)
	translated["model_transform"] = Transform3D(
		Basis.IDENTITY,
		Vector3(0.0, 0.0, 6.0)
	)
	var missing_bounds := {
		"model_transform": Transform3D.IDENTITY,
		"point_count": 1
	}
	_expect(
		not bool(
			renderer.call(
				&"_reference_is_fully_behind_camera",
				front,
				camera_view
			)
		),
		"a page with every centre bound in front of the camera remains raster eligible"
	)
	_expect(
		bool(
			renderer.call(
				&"_reference_is_fully_behind_camera",
				behind,
				camera_view
			)
		),
		"a page whose complete centre AABB is behind the camera is conservatively culled"
	)
	_expect(
		not bool(
			renderer.call(
				&"_reference_is_fully_behind_camera",
				crossing,
				camera_view
			)
		),
		"a page crossing the camera plane remains raster eligible"
	)
	_expect(
		bool(
			renderer.call(
				&"_reference_is_fully_behind_camera",
				translated,
				camera_view
			)
		),
		"page visibility applies the reference model transform before the camera plane test"
	)
	_expect(
		not bool(
			renderer.call(
				&"_reference_is_fully_behind_camera",
				missing_bounds,
				camera_view
			)
		),
		"missing page bounds fail open and never create a false renderer cull"
	)

	var perspective := Projection.create_perspective(
		60.0,
		16.0 / 9.0,
		0.1,
		1000.0
	)
	var tan_v := tan(deg_to_rad(30.0))
	var tan_h := tan_v * 16.0 / 9.0
	var far_right := common.duplicate(true)
	far_right["local_aabb_min"] = Vector3(9.0, -1.0, -6.0)
	far_right["local_aabb_max"] = Vector3(11.0, 1.0, -4.0)
	var far_left := common.duplicate(true)
	far_left["local_aabb_min"] = Vector3(-11.0, -1.0, -6.0)
	far_left["local_aabb_max"] = Vector3(-9.0, 1.0, -4.0)
	var far_above := common.duplicate(true)
	far_above["local_aabb_min"] = Vector3(-1.0, 9.0, -6.0)
	far_above["local_aabb_max"] = Vector3(1.0, 11.0, -4.0)
	var edge_crossing := common.duplicate(true)
	edge_crossing["local_aabb_min"] = Vector3(
		4.9 * tan_h,
		-1.0,
		-6.0
	)
	edge_crossing["local_aabb_max"] = Vector3(
		5.1 * tan_h,
		1.0,
		-4.0
	)
	var center := common.duplicate(true)
	center["local_aabb_min"] = Vector3(-1.0, -1.0, -6.0)
	center["local_aabb_max"] = Vector3(1.0, 1.0, -4.0)
	_expect(
		bool(
			renderer.call(
				&"_reference_is_fully_outside_frustum",
				far_right,
				camera_view,
				perspective
			)
		),
		"a page fully past the right frustum plane is conservatively culled"
	)
	_expect(
		bool(
			renderer.call(
				&"_reference_is_fully_outside_frustum",
				far_left,
				camera_view,
				perspective
			)
		),
		"a page fully past the left frustum plane is conservatively culled"
	)
	_expect(
		bool(
			renderer.call(
				&"_reference_is_fully_outside_frustum",
				far_above,
				camera_view,
				perspective
			)
		),
		"a page fully past the top frustum plane is conservatively culled"
	)
	_expect(
		not bool(
			renderer.call(
				&"_reference_is_fully_outside_frustum",
				edge_crossing,
				camera_view,
				perspective
			)
		),
		"a page crossing the frustum edge remains raster eligible"
	)
	_expect(
		not bool(
			renderer.call(
				&"_reference_is_fully_outside_frustum",
				center,
				camera_view,
				perspective
			)
		),
		"a page inside the frustum remains raster eligible"
	)
	_expect(
		not bool(
			renderer.call(
				&"_reference_is_fully_outside_frustum",
				crossing,
				camera_view,
				perspective
			)
		),
		"a page crossing the camera plane is never frustum culled"
	)
	var orthographic := Projection.create_orthogonal(
		-10.0,
		10.0,
		-10.0,
		10.0,
		0.1,
		1000.0
	)
	_expect(
		not bool(
			renderer.call(
				&"_reference_is_fully_outside_frustum",
				far_right,
				camera_view,
				orthographic
			)
		),
		"orthographic projections keep side planes eligible and only cull behind the camera"
	)

func _run_world_registry_tests() -> void:
	var missing_native_runtime: Dictionary = (
		GaussianWorldRegistryScript
			.validate_native_page_source_runtime(null)
	)
	_expect(
		String(missing_native_runtime.get("error_id", ""))
			== "GDGS_NATIVE_GAUSSIAN_RUNTIME_UNAVAILABLE",
		"world registry reports a stable error when the native Gaussian runtime is absent"
	)
	var stale_native_runtime := RefCounted.new()
	var stale_native_validation: Dictionary = (
		GaussianWorldRegistryScript
			.validate_native_page_source_runtime(stale_native_runtime)
	)
	_expect(
		String(stale_native_validation.get("error_id", ""))
			== "GDGS_NATIVE_PAGE_SOURCE_API_UNAVAILABLE",
		"world registry reports addon/native version mismatch instead of silently publishing zero pages"
	)

	var registry = GaussianWorldRegistryScript.new()
	var shared_page := _make_world_registry_resource(1.0)
	var shared_page_clone := _make_world_registry_resource(1.0)
	shared_page.set_meta(&"gdgs_content_identity", "source-shared")
	shared_page_clone.set_meta(
		&"gdgs_content_identity",
		"source-shared"
	)
	var tileset_page := _make_world_registry_resource(2.0)

	var standalone := WorldRegistryNode.new()
	standalone.active_gaussian = shared_page
	standalone.owner_identity = "standalone-owner"
	standalone.position = Vector3(1.0, 0.0, 0.0)
	root.add_child(standalone)

	var tileset_shared := WorldRegistryNode.new()
	tileset_shared.active_gaussian = shared_page_clone
	tileset_shared.source_kind = "tileset"
	tileset_shared.owner_identity = "tileset-a"
	tileset_shared.position = Vector3(2.0, 0.0, 0.0)
	root.add_child(tileset_shared)

	var tileset_unique := WorldRegistryNode.new()
	tileset_unique.active_gaussian = tileset_page
	tileset_unique.source_kind = "tileset"
	tileset_unique.owner_identity = "tileset-b"
	tileset_unique.selected_views = {"runtime-view": true}
	tileset_unique.selection_generation = 7
	tileset_unique.position = Vector3(3.0, 0.0, 0.0)
	root.add_child(tileset_unique)

	registry.register_reference(standalone)
	registry.register_reference(tileset_shared)
	registry.register_reference(tileset_unique)
	var registered_revision := registry.get_revision()
	var duplicate_registration: Dictionary = registry.register_reference(
		standalone
	)
	_expect(
		registered_revision == 3
			and not bool(duplicate_registration.get("changed", true))
			and registry.get_revision() == registered_revision,
		"every distinct world reference advances revision once and duplicate registration is idempotent"
	)

	var snapshot: Dictionary = registry.snapshot()
	_expect(
		int(snapshot.get("physical_page_count", -1)) == 2,
		"world registry shares one immutable page across distinct standalone and tileset resources with the same content identity"
	)
	_expect(
		int(snapshot.get("reference_count", -1)) == 3,
		"world registry retains three independent active references"
	)
	_expect(
		int(snapshot.get("resident_payload_bytes", -1)) == 2 * 240
			and int(snapshot.get("logical_reference_splat_count", -1)) == 3,
		"world registry counts physical page bytes once and logical reference splats separately"
	)

	var pages: Array = registry.get_resident_page_candidates()
	_expect(
		pages.size() == 2
			and int(pages[0].get("page_id", 0)) > 0
			and int(pages[1].get("page_id", 0))
				> int(pages[0].get("page_id", 0)),
		"world registry emits deterministic uint32 physical page IDs"
	)

	var runtime_view: Dictionary = registry.build_active_reference_list(
		"runtime-view",
		1
	)
	var runtime_references: Array = runtime_view.get(
		"active_references",
		[]
	)
	_expect(
		bool(runtime_view.get("accepted", false))
			and int(runtime_view.get("active_reference_count", -1)) == 3
			and int(runtime_view.get("active_page_count", -1)) == 2
			and int(runtime_view.get("standalone_reference_count", -1)) == 1
			and int(runtime_view.get("tileset_reference_count", -1)) == 2,
		"one view list unifies standalone and all selected tileset references"
	)
	_expect(
		runtime_references.size() == 3
			and String(runtime_references[0].get("source_kind", ""))
				== "standalone"
			and int(runtime_references[0].get("output_base", -1)) == 0
			and int(runtime_references[1].get("output_base", -1)) == 1
			and int(runtime_references[2].get("output_base", -1)) == 2,
		"active references have deterministic source order and non-overlapping output ranges"
	)
	_expect(
		Vector3(
			runtime_references[0].get(
				"local_aabb_min",
				Vector3.ZERO
			)
		).is_equal_approx(shared_page.aabb.position)
			and Vector3(
				runtime_references[0].get(
					"local_aabb_max",
					Vector3.ZERO
				)
			).is_equal_approx(shared_page.aabb.end),
		"active references expose immutable local centre bounds for conservative raster culling"
	)
	_expect(
		int(runtime_references[0].get("page_id", 0))
			== int(runtime_references[1].get("page_id", -1))
			and int(runtime_references[2].get("page_id", 0))
				!= int(runtime_references[0].get("page_id", 0)),
		"shared standalone/tileset content references the same physical page ID"
	)
	_expect(
		String(runtime_references[2].get("owner_identity", ""))
				== "tileset-b"
			and int(
				runtime_references[2].get(
					"selection_generation",
					-1
				)
			) == 7,
		"world registry forwards the external selection generation without choosing LOD"
	)

	var editor_view: Dictionary = registry.build_active_reference_list(
		"editor-view",
		1
	)
	_expect(
		int(editor_view.get("active_reference_count", -1)) == 2
			and int(editor_view.get("active_page_count", -1)) == 1
			and int(editor_view.get("logical_splat_count", -1)) == 2,
		"view selection remains independent while immutable page identity stays shared"
	)
	_expect(
		not bool(
			registry.build_active_reference_list("", 0).get(
				"accepted",
				true
			)
		),
		"invalid view identity and generation fail before reference publication"
	)

	var before_selection_dirty: Dictionary = registry.snapshot()
	var revision_before_selection_dirty := registry.get_revision()
	var selection_dirty: Dictionary = registry.mark_selection_dirty(
		tileset_unique
	)
	var after_selection_dirty: Dictionary = registry.snapshot()
	_expect(
		bool(selection_dirty.get("changed", false))
			and registry.get_revision()
				== revision_before_selection_dirty + 1
			and int(after_selection_dirty.get("physical_page_count", -1))
				== int(
					before_selection_dirty.get(
						"physical_page_count",
						-2
					)
				)
			and int(after_selection_dirty.get("reference_count", -1))
				== int(
					before_selection_dirty.get(
						"reference_count",
						-2
					)
				)
			and int(
				after_selection_dirty.get(
					"resident_payload_bytes",
					-1
				)
			) == int(
				before_selection_dirty.get(
					"resident_payload_bytes",
					-2
				)
			),
		"selection invalidation advances only the registry snapshot revision"
	)

	registry.unregister_reference(standalone)
	_expect(
		int(registry.snapshot().get("physical_page_count", -1)) == 2,
		"removing one shared reference does not remove its still-referenced physical page"
	)
	registry.unregister_reference(tileset_shared)
	_expect(
		int(registry.snapshot().get("physical_page_count", -1)) == 1,
		"removing the last shared reference removes only that page candidate"
	)
	registry.clear()
	var cleared: Dictionary = registry.snapshot()
	_expect(
		int(cleared.get("physical_page_count", -1)) == 0
			and int(cleared.get("reference_count", -1)) == 0
			and int(cleared.get("resident_payload_bytes", -1)) == 0,
		"world registry clear returns page and reference ownership to zero"
	)

	standalone.queue_free()
	tileset_shared.queue_free()
	tileset_unique.queue_free()

func _make_world_registry_resource(position_seed: float) -> Resource:
	var resource = GaussianResourceScript.new()
	var values := PackedFloat32Array()
	values.resize(60)
	values[0] = position_seed
	values[1] = position_seed * 0.5
	values[2] = -position_seed
	resource.point_count = 1
	resource.point_data_byte = values.to_byte_array()
	resource.aabb = AABB(
		Vector3(position_seed, position_seed * 0.5, -position_seed),
		Vector3(0.01, 0.01, 0.01)
	)
	return resource

func _run_gpu_timing_tests() -> void:
	_expect(GaussianGpuTiming.RESULT_TIMEOUT_USEC >= 60_000_000, "GPU timing waits long enough for sequential 8K Vulkan validation frames")
	var pending := {
		"token": 7,
		"generation": 3,
		"texture_size": Vector2i(7680, 4320),
		"requested_usec": 900
	}
	var names: Array = [
		"unrelated/marker",
		GaussianGpuTiming.marker(7, "begin"),
		GaussianGpuTiming.marker(7, "projection_end"),
		GaussianGpuTiming.marker(7, "sort_end"),
		GaussianGpuTiming.marker(7, "boundaries_end"),
		GaussianGpuTiming.marker(7, "raster_end"),
		GaussianGpuTiming.marker(7, "composite_begin"),
		GaussianGpuTiming.marker(7, "composite_end")
	]
	var gpu_times_nsec: Array = [10, 1_000_000, 1_120_000, 1_480_000, 1_510_000, 1_900_000, 1_950_000, 2_030_000]
	var sample := GaussianGpuTiming.build_sample(pending, 42, names, gpu_times_nsec)
	_expect(bool(sample.get("valid", false)), "GPU phase timing accepts a complete monotonic marker set")
	if sample.get("valid", false):
		var phases: Dictionary = sample["gpu_usec"]
		_expect(is_equal_approx(float(phases.get("projection_and_admission", -1.0)), 120.0), "GPU timing converts projection and admission nanoseconds to microseconds")
		_expect(is_equal_approx(float(phases.get("radix_sort", -1.0)), 360.0), "GPU timing converts radix-sort nanoseconds to microseconds")
		_expect(is_equal_approx(float(phases.get("boundaries", -1.0)), 30.0), "GPU timing converts boundary-pass nanoseconds to microseconds")
		_expect(is_equal_approx(float(phases.get("gaussian_raster", -1.0)), 390.0), "GPU timing converts Gaussian raster nanoseconds to microseconds")
		_expect(is_equal_approx(float(phases.get("pre_composite_gap", -1.0)), 50.0), "GPU timing converts the renderer-to-compositor gap to microseconds")
		_expect(is_equal_approx(float(phases.get("composite", -1.0)), 80.0), "GPU timing converts compositor nanoseconds to microseconds")
		_expect(is_equal_approx(float(phases.get("total", -1.0)), 1030.0), "GPU timing converts total nanoseconds to microseconds")
		_expect(sample.has("marker_gpu_nsec") and not sample.has("marker_gpu_usec"), "GPU timing labels raw marker timestamps as nanoseconds")
		_expect(sample.get("texture_size", Vector2i.ZERO) == Vector2i(7680, 4320), "GPU timing preserves viewport identity")

	var incomplete_names := names.duplicate()
	incomplete_names.remove_at(incomplete_names.find(GaussianGpuTiming.marker(7, "composite_end")))
	var incomplete_times := gpu_times_nsec.duplicate()
	incomplete_times.remove_at(incomplete_times.size() - 1)
	_expect(GaussianGpuTiming.build_sample(pending, 42, incomplete_names, incomplete_times).is_empty(), "GPU timing waits for an incomplete marker set")

	var invalid_times := gpu_times_nsec.duplicate()
	invalid_times[4] = 1_400_000
	var invalid_sample := GaussianGpuTiming.build_sample(pending, 42, names, invalid_times)
	_expect(String(invalid_sample.get("error_id", "")) == "GDGS_GPU_TIMING_ORDER_INVALID", "GPU timing rejects non-monotonic marker order with a stable error")

	var state_cache = GaussianGpuStateCacheScript.new()
	_expect(state_cache.request_gpu_timing_sample(Vector2i(7680, 4320)) == OK, "a one-shot GPU timing request is admitted")
	_expect(state_cache.request_gpu_timing_sample(Vector2i(7680, 4320)) == ERR_BUSY, "a duplicate in-flight GPU timing request is rejected")
	_expect(state_cache.consume_gpu_timing_request(Vector2i(3840, 2160), 1) == 0, "GPU timing request ignores a non-matching viewport")
	var token := state_cache.consume_gpu_timing_request(Vector2i(7680, 4320), 9)
	_expect(token > 0, "GPU timing request is consumed by its matching viewport")
	_expect(state_cache.consume_gpu_timing_request(Vector2i(7680, 4320), 9) == 0, "GPU timing request is consumed exactly once")
	state_cache.cleanup_all()
	_expect(state_cache.request_gpu_timing_sample() == OK, "GPU timing request admission resumes after cleanup")
	state_cache.cleanup_all()

func _run_loader_tests() -> void:
	var loader = GaussianAssetLoaderScript.new()
	root.add_child(loader)
	_expect(loader.configure_limits({
		"max_active_jobs": 1,
		"check_interval": 32,
		"io_chunk_bytes": 4096
	}) == OK, "loader test limits configure before admission")

	var completions := {}
	var failures := {}
	var cancellations := {}
	var progress_samples := {}
	loader.request_progress.connect(func(request_id: int, _generation: int, value: float) -> void:
		if not progress_samples.has(request_id):
			progress_samples[request_id] = []
		progress_samples[request_id].push_back(value)
	)
	loader.request_completed.connect(func(request_id: int, _generation: int, lease: Variant) -> void:
		completions[request_id] = lease
	)
	loader.request_failed.connect(func(request_id: int, _generation: int, error: int, error_id: String, message: String) -> void:
		failures[request_id] = {"error": error, "error_id": error_id, "message": message}
	)
	loader.request_cancelled.connect(func(request_id: int, _generation: int) -> void:
		cancellations[request_id] = true
	)

	var valid_path := "res://tests/.artifacts/runtime-fixtures/valid_standard_3.ply"
	var diagnostics_before := GaussianDiagnostics.snapshot()
	var first: Dictionary = loader.request_load(valid_path, 101, 1)
	var second: Dictionary = loader.request_load(valid_path, 102, 1)
	_expect(bool(first.get("ok", false)) and bool(second.get("ok", false)), "two asynchronous requests are admitted")
	var shared_completed := await _wait_until(func() -> bool:
		return completions.has(first.get("request_id", -1)) and completions.has(second.get("request_id", -1))
	)
	_expect(shared_completed, "two shared requests complete")
	if shared_completed:
		var first_lease = completions[first["request_id"]]
		var second_lease = completions[second["request_id"]]
		_expect(first_lease.resource == second_lease.resource, "shared requests receive the same runtime resource")
		_expect(first_lease.resource.point_count == 3, "asynchronous loader publishes a valid resource")
		_expect(
			String(
				first_lease.resource.get_meta(
					&"gdgs_content_identity",
					""
				)
			).begins_with("source-"),
			"loader publishes a stable source-generation identity for physical page sharing"
		)
		_expect(_is_monotonic_progress(progress_samples.get(first["request_id"], [])), "first request progress is normalized and monotonic")
		_expect(_is_monotonic_progress(progress_samples.get(second["request_id"], [])), "second request progress is normalized and monotonic")
		var diagnostics_after := GaussianDiagnostics.snapshot()
		_expect(int(diagnostics_after["decoder_invocations"]) == int(diagnostics_before["decoder_invocations"]) + 1, "coalesced requests decode once")
		_expect(int(diagnostics_after["builder_invocations"]) == int(diagnostics_before["builder_invocations"]) + 1, "coalesced requests build once")
		loader.release_lease(first_lease)
		_expect(int(loader.debug_snapshot()["cache_entries"]) == 1, "shared cache survives until its final lease")
		loader.release_lease(second_lease)
		_expect(int(loader.debug_snapshot()["cache_entries"]) == 0, "final lease release evicts the shared cache")

	var format_profiles := [
		{"label": "compressed PLY", "path": "res://tests/.artifacts/runtime-fixtures/valid_compressed_3.compressed.ply"},
		{"label": "legacy SPLAT", "path": "res://tests/.artifacts/runtime-fixtures/valid_legacy_3.splat"},
		{"label": "bundled SOG v2", "path": "res://tests/.artifacts/runtime-fixtures/valid_bundled_v2_3.sog"}
	]
	var format_client_id := 200
	for profile in format_profiles:
		var format_request: Dictionary = loader.request_load(profile["path"], format_client_id, 1)
		format_client_id += 1
		_expect(bool(format_request.get("ok", false)), "%s source is admitted" % profile["label"])
		var format_finished := await _wait_until(func() -> bool:
			var request_id := int(format_request.get("request_id", -1))
			return completions.has(request_id) or failures.has(request_id)
		)
		_expect(format_finished and completions.has(format_request.get("request_id", -1)), "%s decodes and publishes asynchronously" % profile["label"])
		if completions.has(format_request.get("request_id", -1)):
			var format_lease = completions[format_request["request_id"]]
			_expect(format_lease.resource.point_count == 3, "%s preserves its point count" % profile["label"])
			loader.release_lease(format_lease)

	var malformed_path := "res://tests/.artifacts/runtime-fixtures/malformed_missing_opacity.ply"
	var malformed: Dictionary = loader.request_load(malformed_path, 103, 2)
	_expect(bool(malformed.get("ok", false)), "malformed source failure is delivered asynchronously")
	var malformed_failed := await _wait_until(func() -> bool:
		return failures.has(malformed.get("request_id", -1))
	)
	_expect(malformed_failed, "malformed source reaches a stable failure callback")
	var non_finite: Dictionary = loader.request_load("res://tests/.artifacts/runtime-fixtures/malformed_non_finite.ply", 103, 3)
	var non_finite_failed := await _wait_until(func() -> bool:
		return failures.has(non_finite.get("request_id", -1))
	)
	_expect(non_finite_failed and String(failures[non_finite["request_id"]].get("error_id", "")) == GaussianLoadContract.ERROR_NON_FINITE, "non-finite source values receive a stable rejection")
	var missing: Dictionary = loader.request_load("res://tests/.artifacts/runtime-fixtures/missing.ply", 103, 4)
	_expect(not bool(missing.get("ok", false)) and String(missing.get("error_id", "")) == "GDGS_SOURCE_MISSING", "missing source is rejected before queue admission")

	var retry: Dictionary = loader.request_load(valid_path, 103, 5)
	var retry_completed := await _wait_until(func() -> bool:
		return completions.has(retry.get("request_id", -1))
	)
	_expect(retry_completed, "a client can retry successfully after failure")
	if retry_completed:
		loader.release_lease(completions[retry["request_id"]])

	var cancellation_path := "res://tests/.artifacts/runtime-fixtures/cancellation_65536.ply"
	var shared_cancel_first: Dictionary = loader.request_load(cancellation_path, 301, 1)
	var shared_cancel_second: Dictionary = loader.request_load(cancellation_path, 302, 1)
	_expect(bool(shared_cancel_first.get("ok", false)) and bool(shared_cancel_second.get("ok", false)), "shared cancellation test requests are admitted")
	if shared_cancel_first.get("ok", false) and shared_cancel_second.get("ok", false):
		loader.cancel_request(shared_cancel_first["request_id"])
		var survivor_completed := await _wait_until(func() -> bool:
			return completions.has(shared_cancel_second["request_id"]) or failures.has(shared_cancel_second["request_id"])
		)
		_expect(survivor_completed and completions.has(shared_cancel_second["request_id"]), "cancelling one shared client leaves the other active")
		_expect(not completions.has(shared_cancel_first["request_id"]), "cancelled shared client receives no result")
		if completions.has(shared_cancel_second["request_id"]):
			loader.release_lease(completions[shared_cancel_second["request_id"]])

	var cancelled: Dictionary = loader.request_load(cancellation_path, 104, 3)
	_expect(bool(cancelled.get("ok", false)), "cancellation-sized source is admitted")
	if cancelled.get("ok", false):
		loader.cancel_request(cancelled["request_id"])
		_expect(cancellations.has(cancelled["request_id"]), "client cancellation is acknowledged")
		var cancellation_drained := await _wait_until(func() -> bool:
			return int(loader.debug_snapshot()["jobs"]) == 0
		)
		_expect(cancellation_drained, "cancelled worker releases its job")
		_expect(not completions.has(cancelled["request_id"]), "cancelled request never publishes a stale result")

	var invalidation_path := "res://tests/.artifacts/runtime-fixtures/invalidation_standard.ply"
	var invalidation_file := FileAccess.open(invalidation_path, FileAccess.WRITE)
	if invalidation_file != null:
		invalidation_file.store_buffer(FileAccess.get_file_as_bytes(valid_path))
		invalidation_file = null
	var old_version: Dictionary = loader.request_load(invalidation_path, 401, 1)
	var old_version_completed := await _wait_until(func() -> bool:
		return completions.has(old_version.get("request_id", -1))
	)
	_expect(old_version_completed, "initial cache-key version loads")
	if old_version_completed:
		var changed_file := FileAccess.open(invalidation_path, FileAccess.READ_WRITE)
		if changed_file != null:
			changed_file.seek_end()
			changed_file.store_8(10)
			changed_file = null
		var new_version: Dictionary = loader.request_load(invalidation_path, 402, 1)
		var new_version_completed := await _wait_until(func() -> bool:
			return completions.has(new_version.get("request_id", -1))
		)
		_expect(new_version_completed, "changed source size creates a fresh cache-key version")
		if new_version_completed:
			_expect(completions[old_version["request_id"]].resource != completions[new_version["request_id"]].resource, "changed source does not reuse stale cached resource")
			loader.release_lease(completions[new_version["request_id"]])
		loader.release_lease(completions[old_version["request_id"]])

	var escape_result: Dictionary = GaussianAssetLoaderScript.canonicalize_project_path("res://../outside.ply")
	_expect(String(escape_result.get("error_id", "")) == GaussianLoadContract.ERROR_PATH_ESCAPE, "project-root escape is rejected")
	var absolute_result: Dictionary = GaussianAssetLoaderScript.canonicalize_project_path("C:/outside.ply")
	_expect(String(absolute_result.get("error_id", "")) == GaussianLoadContract.ERROR_INVALID_PATH, "absolute source path is rejected")
	var oversized_result: Dictionary = GaussianAssetLoaderScript.inspect_source(valid_path, {"max_source_bytes": 1})
	_expect(String(oversized_result.get("error_id", "")) == GaussianLoadContract.ERROR_SOURCE_TOO_LARGE, "source-byte ceiling rejects oversized input")

	loader.shutdown()
	var shutdown_snapshot: Dictionary = loader.debug_snapshot()
	_expect(int(shutdown_snapshot["jobs"]) == 0 and int(shutdown_snapshot["leases"]) == 0, "loader shutdown drains jobs and leases")
	root.remove_child(loader)
	loader.free()

	var queue_loader = GaussianAssetLoaderScript.new()
	root.add_child(queue_loader)
	_expect(queue_loader.configure_limits({
		"max_active_jobs": 1,
		"max_queued_jobs": 1,
		"max_queued_source_bytes": 1,
		"check_interval": 32,
		"io_chunk_bytes": 4096
	}) == OK, "queue-ceiling loader configures")
	var occupying_request: Dictionary = queue_loader.request_load(cancellation_path, 501, 1)
	var queue_rejection: Dictionary = queue_loader.request_load(valid_path, 502, 1)
	_expect(bool(occupying_request.get("ok", false)), "active-job ceiling test starts its occupying worker")
	_expect(not bool(queue_rejection.get("ok", false)) and String(queue_rejection.get("error_id", "")) == GaussianLoadContract.ERROR_QUEUE_LIMIT, "queued-byte ceiling rejects excess admission")
	if occupying_request.get("ok", false):
		queue_loader.cancel_request(occupying_request["request_id"])
		await _wait_until(func() -> bool:
			return int(queue_loader.debug_snapshot()["jobs"]) == 0
		)
	queue_loader.shutdown()
	root.remove_child(queue_loader)
	queue_loader.free()

func _run_node_lifecycle_tests() -> void:
	var manager = GaussianRenderManagerScript.new()
	manager.name = "_GdgsGaussianRenderManager"
	root.add_child(manager)
	_expect(
		manager.get_renderer_mode() == "legacy_merge",
		"legacy renderer remains the default rollback mode"
	)
	_expect(
		manager.set_renderer_mode("paged") == OK
			and manager.get_renderer_mode() == "paged",
		"paged renderer is selectable before GPU lifecycle ownership begins"
	)
	_expect(
		manager.set_renderer_mode("legacy_merge") == OK
			and manager.get_renderer_mode() == "legacy_merge",
		"unused paged mode returns cleanly to the legacy rollback path"
	)
	var registry = manager.get_scene_registry()
	var world_registry = manager.call(&"get_world_registry")
	var loader = manager.get_asset_loader()
	var valid_path := "res://tests/.artifacts/runtime-fixtures/valid_standard_3.ply"
	var cancellation_path := "res://tests/.artifacts/runtime-fixtures/cancellation_65536.ply"

	var node = GaussianSplatNodeScript.new()
	node.source_path = valid_path
	var unloaded_compositor = GaussianCompositorEffectScript.new()
	await process_frame
	_expect(
		int(unloaded_compositor._compute_shader_initialization_attempts) == 0,
		"constructing an unloaded compositor does not initialize Gaussian GLSL"
	)
	_expect(
		ResourceLoader.get_cached_ref(
			"res://addons/gdgs/runtime/debug/shaders/direct_texture_overlay.gdshader"
		) == null,
		"constructing an unloaded compositor does not preload the direct-texture shader"
	)
	unloaded_compositor = null
	var lifecycle_events := {"completed": 0, "unloaded": 0, "failed": 0}
	node.load_completed.connect(func(_resource: GaussianResource) -> void:
		lifecycle_events["completed"] = int(lifecycle_events["completed"]) + 1
	)
	node.unloaded.connect(func() -> void:
		lifecycle_events["unloaded"] = int(lifecycle_events["unloaded"]) + 1
	)
	node.load_failed.connect(func(_error: int, _error_id: String, _message: String) -> void:
		lifecycle_events["failed"] = int(lifecycle_events["failed"]) + 1
	)
	var decode_before_entry := int(GaussianDiagnostics.snapshot()["decoder_invocations"])
	root.add_child(node)
	await process_frame
	_expect(node.load_state == GaussianSplatNodeScript.LoadState.UNLOADED, "source-path node stays unloaded on tree entry")
	_expect(node.get_active_gaussian() == null, "tree entry retains no source payload")
	_expect(registry.get_registered_node_count() == 0, "unloaded source-path node is absent from the render registry")
	_expect(int(GaussianDiagnostics.snapshot()["decoder_invocations"]) == decode_before_entry, "tree entry invokes no decoder")
	node.visible = false
	await process_frame
	node.visible = true
	await process_frame
	_expect(node.load_state == GaussianSplatNodeScript.LoadState.UNLOADED, "visibility changes do not request a load")

	var decode_before_request := int(GaussianDiagnostics.snapshot()["decoder_invocations"])
	_expect(node.request_load() == OK, "node admits an explicit load request")
	_expect(node.request_load() == OK, "repeating an active request is idempotent")
	var node_loaded := await _wait_until(func() -> bool:
		return node.load_state == GaussianSplatNodeScript.LoadState.LOADED
	)
	_expect(node_loaded, "explicit node request reaches LOADED")
	if node_loaded:
		_expect(node.loaded_gaussian != null and node.loaded_gaussian.point_count == 3, "loaded node owns the published runtime resource")
		_expect(registry.is_registered(node) and registry.get_registered_node_count() == 1, "loaded node registers exactly once")
		_expect(
			int(world_registry.snapshot().get("reference_count", -1)) == 1,
			"loaded node also enters the unified world reference registry"
		)
		_expect(int(lifecycle_events["completed"]) == 1, "successful generation emits one completion")
		_expect(int(GaussianDiagnostics.snapshot()["decoder_invocations"]) == decode_before_request + 1, "repeated active requests perform one decode")
		node.unload()
		_expect(node.load_state == GaussianSplatNodeScript.LoadState.UNLOADED and node.loaded_gaussian == null, "explicit unload clears node runtime data")
		_expect(registry.get_registered_node_count() == 0, "explicit unload unregisters before releasing data")
		_expect(
			int(world_registry.snapshot().get("reference_count", -1)) == 0,
			"explicit unload removes the unified world reference"
		)
		_expect(int(loader.debug_snapshot()["leases"]) == 0, "explicit unload releases the loader lease")
		_expect(int(lifecycle_events["unloaded"]) == 1, "explicit unload emits one unload notification")

	node.source_path = cancellation_path
	_expect(node.request_load() == OK, "path-change cancellation request starts")
	node.source_path = valid_path
	_expect(node.load_state == GaussianSplatNodeScript.LoadState.UNLOADED, "path change leaves the replacement source unloaded")
	var path_change_drained := await _wait_until(func() -> bool:
		return int(loader.debug_snapshot()["jobs"]) == 0
	)
	_expect(path_change_drained and node.loaded_gaussian == null, "superseded path result is drained without publication")
	_expect(registry.get_registered_node_count() == 0, "path replacement leaves no orphan registry entry")

	var failed_node = GaussianSplatNodeScript.new()
	failed_node.source_path = "res://tests/.artifacts/runtime-fixtures/malformed_missing_opacity.ply"
	root.add_child(failed_node)
	_expect(failed_node.request_load() == OK, "malformed node request is admitted asynchronously")
	var node_failed := await _wait_until(func() -> bool:
		return failed_node.load_state == GaussianSplatNodeScript.LoadState.FAILED
	)
	_expect(node_failed and not failed_node.last_error.is_empty(), "malformed node exposes actionable failure state")
	failed_node.source_path = valid_path
	_expect(failed_node.load_state == GaussianSplatNodeScript.LoadState.UNLOADED, "correcting a failed node resets it without auto-loading")
	_expect(failed_node.request_load() == OK, "corrected node admits retry")
	var retry_loaded := await _wait_until(func() -> bool:
		return failed_node.load_state == GaussianSplatNodeScript.LoadState.LOADED
	)
	_expect(retry_loaded, "failed node retry reaches LOADED")
	failed_node.unload()
	root.remove_child(failed_node)
	failed_node.free()

	var exit_node = GaussianSplatNodeScript.new()
	exit_node.source_path = cancellation_path
	root.add_child(exit_node)
	_expect(exit_node.request_load() == OK, "exit-during-load request starts")
	root.remove_child(exit_node)
	var exit_drained := await _wait_until(func() -> bool:
		return int(loader.debug_snapshot()["jobs"]) == 0
	)
	_expect(exit_drained, "tree exit cancels and drains the active request")
	_expect(registry.get_registered_node_count() == 0, "tree exit creates no orphan render registration")
	exit_node.free()

	node.source_path = valid_path
	_expect(node.request_load() == OK, "shutdown lifecycle node loads")
	var shutdown_node_loaded := await _wait_until(func() -> bool:
		return node.load_state == GaussianSplatNodeScript.LoadState.LOADED
	)
	_expect(shutdown_node_loaded, "shutdown lifecycle node reaches LOADED")
	manager.shutdown()
	_expect(node.load_state == GaussianSplatNodeScript.LoadState.UNLOADED and node.loaded_gaussian == null, "manager shutdown invalidates node lifecycle ownership")
	_expect(registry.get_registered_node_count() == 0, "manager shutdown clears the render registry")
	var world_shutdown: Dictionary = world_registry.snapshot()
	_expect(
		int(world_shutdown.get("reference_count", -1)) == 0
			and int(world_shutdown.get("physical_page_count", -1)) == 0,
		"manager shutdown clears unified world references and page candidates"
	)
	var shutdown_loader_snapshot: Dictionary = loader.debug_snapshot()
	_expect(int(shutdown_loader_snapshot["jobs"]) == 0 and int(shutdown_loader_snapshot["leases"]) == 0 and int(shutdown_loader_snapshot["cache_entries"]) == 0, "manager shutdown clears loader jobs, leases, and cache")

	root.remove_child(node)
	node.free()
	root.remove_child(manager)
	manager.free()

func _run_editor_workflow_core_tests() -> void:
	var source_path := "res://tests/.artifacts/runtime-fixtures/valid_standard_3.ply"
	var destination_path := "res://tests/.artifacts/manual-build.gaussian.res"
	var build_result: Dictionary = GaussianLegacyBuilder.build(source_path, destination_path)
	_expect(bool(build_result.get("ok", false)), "manual legacy builder explicitly creates a GaussianResource")
	if not build_result.get("ok", false):
		return
	var resource: GaussianResource = build_result["resource"]
	_expect(resource.point_count == 3 and resource.point_data_byte.size() == 720, "manual legacy build preserves canonical payload")
	_expect(resource.point_data_float.is_empty() and resource.xyz.is_empty(), "manual legacy build does not restore duplicate full-size arrays")
	_expect(FileAccess.file_exists(destination_path), "manual legacy build writes the selected project-local destination")

	var migration_resource: GaussianResource = ResourceLoader.load(destination_path)
	var legacy_node = GaussianSplatNodeScript.new()
	legacy_node.gaussian = migration_resource
	var legacy_warnings: PackedStringArray = legacy_node.call("_get_configuration_warnings")
	_expect(not legacy_warnings.is_empty(), "legacy eager assignment exposes a configuration warning")
	legacy_node.source_path = source_path
	var mixed_warnings: PackedStringArray = legacy_node.call("_get_configuration_warnings")
	_expect(mixed_warnings.size() >= 1 and legacy_node.get_active_gaussian() == null, "source_path is authoritative over simultaneous legacy assignment")

	var unresolved_plan: Dictionary = GaussianLegacyMigration.plan([legacy_node])
	_expect(unresolved_plan["changes"].is_empty(), "already-lazy migration candidate is left unchanged")
	legacy_node.source_path = ""
	var manual_resource_plan: Dictionary = GaussianLegacyMigration.plan([legacy_node])
	_expect(manual_resource_plan["changes"].is_empty() and manual_resource_plan["unresolved"].size() == 1, "non-migratable manual resource is reported without mutation")
	_expect(legacy_node.gaussian == migration_resource and legacy_node.source_path.is_empty(), "non-migratable node retains its original eager assignment")

	var migration_source_path := "res://tests/migration_probe.ply"
	var migration_source := FileAccess.open(migration_source_path, FileAccess.WRITE)
	if migration_source != null:
		migration_source.store_buffer(FileAccess.get_file_as_bytes(source_path))
		migration_source = null
	var import_sidecar_path := migration_source_path + ".import"
	var import_sidecar := FileAccess.open(import_sidecar_path, FileAccess.WRITE)
	if import_sidecar != null:
		import_sidecar.store_string("[remap]\npath=\"%s\"\n\n[deps]\nsource_file=\"%s\"\ndest_files=[\"%s\"]\n" % [destination_path, migration_source_path, destination_path])
		import_sidecar = null
	var recoverable_plan: Dictionary = GaussianLegacyMigration.plan([legacy_node])
	_expect(recoverable_plan["changes"].size() == 1 and String(recoverable_plan["changes"][0]["source_path"]) == migration_source_path, "migration recovers a source path from legacy import metadata")
	_expect(recoverable_plan["unresolved"].is_empty() and legacy_node.gaussian == migration_resource and legacy_node.source_path.is_empty(), "migration planning leaves a recoverable node unchanged until the editor action commits")
	DirAccess.remove_absolute(ProjectSettings.globalize_path(import_sidecar_path))
	DirAccess.remove_absolute(ProjectSettings.globalize_path(migration_source_path))

	var external_probe_path := "res://tests/export_external_probe.tscn"
	var external_probe := FileAccess.open(external_probe_path, FileAccess.WRITE)
	if external_probe != null:
		external_probe.store_string("[gd_scene format=3]\n\n[node name=\"ExternalGaussian\" type=\"Node\"]\nsource_path = \"C:/outside/asset.ply\"\n")
		external_probe = null
	var external_issues: Array[Dictionary] = GaussianProjectFiles.find_external_scene_references()
	_expect(external_issues.size() == 1 and String(external_issues[0]["source_path"]) == "C:/outside/asset.ply", "export discovery reports an actionable external source-path error")
	DirAccess.remove_absolute(ProjectSettings.globalize_path(external_probe_path))
	legacy_node.free()

func _wait_until(predicate: Callable, timeout_msec: int = 30000) -> bool:
	var deadline := Time.get_ticks_msec() + timeout_msec
	while Time.get_ticks_msec() < deadline:
		if bool(predicate.call()):
			return true
		await process_frame
	return bool(predicate.call())

func _is_monotonic_progress(samples: Array) -> bool:
	if samples.is_empty():
		return false
	var previous := 0.0
	for sample in samples:
		var value := float(sample)
		if value < previous or value < 0.0 or value > 1.0:
			return false
		previous = value
	return is_equal_approx(previous, 1.0)

func _finish(details: Dictionary) -> void:
	var report := {
		"schema": "gdgs-headless-test-report-v1",
		"assertions": _assertion_count,
		"failures": _failures,
		"details": details
	}
	var report_path := OS.get_environment("GDGS_TEST_REPORT")
	if not report_path.is_empty():
		var file := FileAccess.open(report_path, FileAccess.WRITE)
		if file == null:
			_failures.push_back("unable to write test report: %s" % report_path)
		else:
			file.store_string(JSON.stringify(report, "\t") + "\n")

	if _failures.is_empty():
		print("[gdgs-tests] PASS (%d assertions)" % _assertion_count)
		quit(0)
	else:
		print("[gdgs-tests] FAIL (%d/%d assertions)" % [_failures.size(), _assertion_count])
		quit(1)
