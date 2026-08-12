extends SceneTree

## Focused shutdown-drain smoke for GaussianPagedGpuStateCache.
##
## The fixture intentionally stops short of full view admission: it creates
## two real ViewState instances, each owning a real RenderingDeviceContext
## and telemetry storage buffer, then gives each state immutable pending group
## readback metadata.  This is the minimum state needed to exercise
## cleanup_all_views() -> _flush_group_readbacks_for_shutdown() without
## loading pages, compiling every renderer pipeline, or requiring native page
## residency.  Shutdown must fence/read the telemetry buffers, release both
## contexts, and leave no live/deferred state.

const CacheScript := preload("res://addons/gdgs/runtime/render/gaussian_paged_gpu_state_cache.gd")
const ContextScript := preload("res://addons/gdgs/runtime/render/gaussian_rendering_device_context.gd")
const TELEMETRY_BYTES := 128
const VIEW_COUNT := 2

var _failures: Array[String] = []

func _initialize() -> void:
	call_deferred("_run")

func _run() -> void:
	var output_path := ProjectSettings.globalize_path(
		"res://tests/.artifacts/v3-async-shutdown-smoke/report.json"
	)
	var rd: RenderingDevice = RenderingServer.create_local_rendering_device()
	if rd == null:
		_fail("GDGS_V3_ASYNC_SHUTDOWN_DEVICE_MISSING")
		_finish(output_path, {})
		return
	var cache = CacheScript.new()
	var states: Array = []
	for index in VIEW_COUNT:
		var state = CacheScript.ViewState.new()
		state.view_identity = "shutdown-smoke-%d" % index
		state.page_tile_compositor_enabled = true
		state.group_readback_pending = true
		state.group_readback_serial = index + 1
		state.group_readback_view_generation = index + 10
		state.group_readback_expected_batch_count = 1
		state.group_readbacks[index + 1] = {
			"view_generation": index + 10,
			"expected_batch_count": 1,
			"render_target_index": index + 1,
			"camera_world_position": Vector3(float(index), 0.0, 0.0),
			"depth_capture_alpha": 0.5
		}
		var context = ContextScript.create(rd)
		var telemetry := PackedByteArray()
		telemetry.resize(TELEMETRY_BYTES)
		telemetry.fill(0)
		telemetry.encode_u32(0, 4) # page compositor workspace layout
		telemetry.encode_u32(4, index + 10)
		state.context = context
		state.descriptors["telemetry"] = context.create_storage_buffer(
			TELEMETRY_BYTES,
			telemetry
		)
		_expect(state.context != null, "state %d context was not created" % index)
		_expect(
			state.descriptors["telemetry"].rid.is_valid(),
			"state %d telemetry buffer was not created" % index
		)
		cache._views[state.view_identity] = state
		states.push_back(state)

	var live_before: bool = cache.has_live_state()
	_expect(live_before, "cache did not report live states before cleanup")
	var pending_before := 0
	for state in states:
		pending_before += state.group_readbacks.size()
	cache.cleanup_all_views()
	var deferred_before_shutdown: int = cache._deferred_view_cleanup.size()
	_expect(
		deferred_before_shutdown == VIEW_COUNT,
		"cleanup did not defer both pending views (got %d)" % deferred_before_shutdown
	)
	_expect(
		cache.has_live_state(),
		"deferred pending views disappeared before shutdown drain"
	)

	cache.shutdown()

	var contexts_released := true
	var pending_after := 0
	for state in states:
		contexts_released = contexts_released and state.context == null
		pending_after += state.group_readbacks.size()
		_expect(
			state.group_readbacks.is_empty(),
			"state %s retained pending metadata after shutdown" % state.view_identity
		)
		_expect(
			not state.group_readback_pending,
			"state %s retained pending flag after shutdown" % state.view_identity
		)
	_expect(contexts_released, "one or more deferred view contexts were not released")
	_expect(pending_after == 0, "pending group metadata was not fully drained")
	_expect(
		cache._deferred_view_cleanup.is_empty(),
		"deferred cleanup registry was not emptied"
	)
	var live_after: bool = cache.has_live_state()
	_expect(not live_after, "cache still reports live state after shutdown")
	rd.free()
	_finish(output_path, {
		"schema": "gdgs-v3-async-shutdown-smoke-v1",
		"rendering_driver": RenderingServer.get_current_rendering_driver_name(),
		"rendering_method": RenderingServer.get_current_rendering_method(),
		"view_count": VIEW_COUNT,
		"pending_metadata_before": pending_before,
		"deferred_view_count_before_shutdown": deferred_before_shutdown,
		"pending_metadata_after": pending_after,
		"contexts_released": contexts_released,
		"has_live_state_before": live_before,
		"has_live_state_after": live_after,
		"deferred_view_count_after": cache._deferred_view_cleanup.size()
	})

func _expect(condition: bool, message: String) -> void:
	if not condition:
		_fail(message)

func _fail(message: String) -> void:
	_failures.push_back(message)
	push_error(message)

func _finish(output_path: String, evidence: Dictionary) -> void:
	evidence["ok"] = _failures.is_empty()
	evidence["failures"] = _failures.duplicate()
	evidence["captured_at_utc"] = Time.get_datetime_string_from_system(true, true)
	DirAccess.make_dir_recursive_absolute(output_path.get_base_dir())
	var file := FileAccess.open(output_path, FileAccess.WRITE)
	if file == null:
		push_error("Unable to write async shutdown smoke report")
		quit(1)
		return
	file.store_string(JSON.stringify(evidence, "  "))
	file.close()
	print("[gdgs-v3-async-shutdown-smoke] %s %s" % [
		"PASS" if _failures.is_empty() else "FAIL",
		output_path
	])
	quit(0 if _failures.is_empty() else 1)
