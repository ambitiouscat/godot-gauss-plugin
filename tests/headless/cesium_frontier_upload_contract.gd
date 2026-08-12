extends RefCounted

const GaussianPagedGpuStateCacheScript := preload(
	"res://addons/gdgs/runtime/render/gaussian_paged_gpu_state_cache.gd"
)

const SCHEMA := "gdspatial.gaussian.frontier_snapshot.v1"
const CURRENT_BASE := "current_frontier_missing_base"
const REPLACEMENT_BASE := "covered_replacement_base"
const CURRENT_ENHANCEMENT := "current_frontier_enhancement"
const PRELOAD := "approved_ancestor_preload"
const SNAPSHOT_AHEAD_REASON := (
	"GDGS_FRONTIER_SNAPSHOT_AHEAD_OF_RENDERED_FRAME"
)


class PriorityCaptureRuntime:
	extends RefCounted

	var prioritized_calls: Array[Dictionary] = []
	var update_calls: Array[Dictionary] = []
	var legacy_calls: Array[Dictionary] = []

	func enqueue_upload_prioritized(
		upload_id: String,
		content_identity: String,
		generation: int,
		unaligned_bytes: int,
		priority_tier: String,
		priority_generation: int
	) -> Dictionary:
		prioritized_calls.push_back({
			"upload_id": upload_id,
			"content_identity": content_identity,
			"generation": generation,
			"unaligned_bytes": unaligned_bytes,
			"priority_tier": priority_tier,
			"priority_generation": priority_generation
		})
		return {"accepted": true, "status": "ACCEPTED"}

	func update_upload_priority(
		upload_id: String,
		priority_tier: String,
		priority_generation: int
	) -> Dictionary:
		update_calls.push_back({
			"upload_id": upload_id,
			"priority_tier": priority_tier,
			"priority_generation": priority_generation
		})
		return {"accepted": true, "status": "ACCEPTED"}

	func enqueue_upload(
		upload_id: String,
		content_identity: String,
		generation: int,
		unaligned_bytes: int
	) -> Dictionary:
		legacy_calls.push_back({
			"upload_id": upload_id,
			"content_identity": content_identity,
			"generation": generation,
			"unaligned_bytes": unaligned_bytes
		})
		return {"accepted": true, "status": "ACCEPTED"}

	func snapshot() -> Dictionary:
		return {"pending_completion_proofs": 0}


static func assertions() -> Array[Dictionary]:
	var checks: Array[Dictionary] = []
	var runtime := PriorityCaptureRuntime.new()
	var cache := GaussianPagedGpuStateCacheScript.new()
	cache._native_runtime = runtime
	cache._native_configured = true
	var profile_error := cache.set_streaming_profile(_v3_profile())
	_checks_append(
		checks,
		profile_error == OK and cache.is_page_ready_frontier_enabled(),
		"v3 frontier upload contract uses the PAGE_READY_FRONTIER profile"
	)
	if profile_error != OK:
		return checks

	var identities := {
		"content/base": "cesium://base",
		"content/replacement": "cesium://replacement",
		"content/enhancement": "cesium://enhancement",
		"content/preload": "cesium://preload"
	}
	var priorities := {
		"content/base": CURRENT_BASE,
		"content/replacement": REPLACEMENT_BASE,
		"content/enhancement": CURRENT_ENHANCEMENT,
		"content/preload": PRELOAD
	}
	var initial_snapshot := _snapshot(
		1,
		7,
		11,
		["cesium://base", "cesium://enhancement", "cesium://replacement"],
		["cesium://base", "cesium://enhancement", "cesium://replacement", "cesium://preload"],
		identities,
		priorities
	)
	_checks_append(
		checks,
		cache.record_cesium_frontier_snapshot(initial_snapshot) == OK
			and int(cache.get_frontier_render_token().get(
				"payload_epoch",
				0
			)) == 1
			and int(cache.get_frontier_render_token().get(
				"payload_selection_generation",
				0
			)) == 11,
		"v3 accepts a complete Cesium frontier snapshot and exposes its first render epoch"
	)

	# A Cesium heartbeat may advance only the generation metadata. Its payload
	# maps remain the authoritative selected/frontier/identity evidence until a
	# complete replacement snapshot arrives.
	var heartbeat_runtime := PriorityCaptureRuntime.new()
	var heartbeat_cache := GaussianPagedGpuStateCacheScript.new()
	heartbeat_cache._native_runtime = heartbeat_runtime
	heartbeat_cache._native_configured = true
	var heartbeat_profile_error := heartbeat_cache.set_streaming_profile(
		_v3_profile()
	)
	var heartbeat_snapshot_error := (
		heartbeat_cache.record_cesium_frontier_snapshot(initial_snapshot)
		if heartbeat_profile_error == OK
		else ERR_CANT_CREATE
	)
	var heartbeat_before: Dictionary = heartbeat_cache._frontier_snapshot.duplicate(
		true
	)
	var heartbeat_advance := (
		heartbeat_cache.advance_cesium_frontier_generation(2, 7, 12)
		if heartbeat_snapshot_error == OK
		else ERR_CANT_CREATE
	)
	var heartbeat_after: Dictionary = heartbeat_cache._frontier_snapshot.duplicate(
		true
	)
	var heartbeat_payload_unchanged := true
	for payload_key: String in [
		"selected_uris",
		"render_frontier_uris",
		"content_uri_by_identity",
		"priority_by_content_identity",
		"selection_complete",
		"render_frontier_complete"
	]:
		heartbeat_payload_unchanged = (
			heartbeat_payload_unchanged
			and heartbeat_after.get(payload_key, null)
				== heartbeat_before.get(payload_key, null)
		)
	_checks_append(
		checks,
		heartbeat_profile_error == OK
			and heartbeat_snapshot_error == OK
			and heartbeat_advance == OK
			and heartbeat_payload_unchanged
			and int(heartbeat_after.get("snapshot_serial", 0)) == 2
			and int(heartbeat_after.get("tileset_generation", 0)) == 7
			and int(heartbeat_after.get("selection_generation", 0)) == 12
			and int(heartbeat_after.get(
				"payload_selection_generation_min",
				0
			)) == 11
			and int(heartbeat_after.get(
				"payload_selection_generation_max",
				0
			)) == 12
			and int(heartbeat_cache.get_frontier_render_token().get(
				"payload_epoch",
				0
			)) == 1,
		"Cesium heartbeat advances serial and selection generation without changing frontier payload"
	)
	heartbeat_cache.record_responsive_frame_telemetry({
		"selection_generation": 11,
		"camera_generation": 1,
		"displayed_content_identities": ["content/base"]
	})
	var heartbeat_previous_telemetry := heartbeat_cache.get_latest_telemetry()
	var heartbeat_previous_selected_uris: Array = initial_snapshot[
		"selected_uris"
	].duplicate()
	heartbeat_previous_selected_uris.sort()
	var heartbeat_previous_render_frontier_uris: Array = initial_snapshot[
		"render_frontier_uris"
	].duplicate()
	heartbeat_previous_render_frontier_uris.sort()
	_checks_append(
		checks,
		heartbeat_previous_telemetry.get("selected_uris", null)
			== heartbeat_previous_selected_uris
			and heartbeat_previous_telemetry.get(
				"render_frontier_uris",
				null
			) == heartbeat_previous_render_frontier_uris
			and heartbeat_previous_telemetry.get(
				"displayed_page_uris",
				null
			) == ["cesium://base"]
			and int(heartbeat_previous_telemetry.get(
				"payload_selection_generation_min",
				0
			)) == 11
			and int(heartbeat_previous_telemetry.get(
				"payload_selection_generation_max",
				0
			)) == 12
			and int(heartbeat_previous_telemetry.get(
				"displayed_selection_generation",
				0
			)) == 11,
		"a rendered frame inside an unchanged heartbeat payload interval retains URI telemetry"
	)
	heartbeat_cache.record_responsive_frame_telemetry({
		"selection_generation": 12,
		"camera_generation": 1,
		"displayed_content_identities": ["content/base"]
	})
	var heartbeat_telemetry := heartbeat_cache.get_latest_telemetry()
	var heartbeat_selected_uris: Array = initial_snapshot["selected_uris"].duplicate()
	heartbeat_selected_uris.sort()
	var heartbeat_render_frontier_uris: Array = initial_snapshot[
		"render_frontier_uris"
	].duplicate()
	heartbeat_render_frontier_uris.sort()
	_checks_append(
		checks,
		heartbeat_telemetry.get("selected_uris", null)
			== heartbeat_selected_uris
			and heartbeat_telemetry.get("render_frontier_uris", null)
			== heartbeat_render_frontier_uris
			and heartbeat_telemetry.get("displayed_page_uris", null)
			== ["cesium://base"]
			and int(heartbeat_telemetry.get("selection_generation", 0)) == 12
			and int(heartbeat_telemetry.get(
				"displayed_selection_generation",
				0
			)) == 12,
		"rendered generation 12 publishes the heartbeat's unchanged frontier URI sets"
	)

	var heartbeat_invalid_cases := [
		{"label": "duplicate serial", "serial": 2, "tileset": 7, "selection": 12},
		{"label": "old serial", "serial": 1, "tileset": 7, "selection": 13},
		{"label": "tileset mismatch", "serial": 3, "tileset": 8, "selection": 13},
		{"label": "non-incrementing selection", "serial": 3, "tileset": 7, "selection": 12}
	]
	for invalid_case: Dictionary in heartbeat_invalid_cases:
		var before_invalid: Dictionary = heartbeat_cache._frontier_snapshot.duplicate(
			true
		)
		var invalid_error := (
			heartbeat_cache.advance_cesium_frontier_generation(
				int(invalid_case["serial"]),
				int(invalid_case["tileset"]),
				int(invalid_case["selection"])
			)
			if heartbeat_advance == OK
			else ERR_CANT_CREATE
		)
		_checks_append(
			checks,
			heartbeat_advance == OK
				and invalid_error != OK
				and heartbeat_cache._frontier_snapshot == before_invalid,
			"%s heartbeat fails closed without changing the accepted snapshot"
				% String(invalid_case["label"])
		)

	var repeated_payload_snapshot: Dictionary = initial_snapshot.duplicate(true)
	repeated_payload_snapshot["snapshot_serial"] = 3
	repeated_payload_snapshot["selection_generation"] = 13
	var repeated_payload_error := heartbeat_cache.record_cesium_frontier_snapshot(
		repeated_payload_snapshot
	)
	var repeated_payload_token := heartbeat_cache.get_frontier_render_token()
	_checks_append(
		checks,
		repeated_payload_error == OK
			and int(repeated_payload_token.get("payload_epoch", 0)) == 1
			and int(repeated_payload_token.get(
				"payload_selection_generation",
				0
			)) == 11
			and int(heartbeat_cache._frontier_snapshot.get(
				"payload_selection_generation_max",
				0
			)) == 13,
		"a repeated full payload extends its generation interval without invalidating rendered pixels"
	)
	var changed_payload_snapshot: Dictionary = repeated_payload_snapshot.duplicate(true)
	changed_payload_snapshot["snapshot_serial"] = 4
	changed_payload_snapshot["selection_generation"] = 14
	changed_payload_snapshot["render_frontier_uris"] = ["cesium://replacement"]
	var changed_payload_error := heartbeat_cache.record_cesium_frontier_snapshot(
		changed_payload_snapshot
	)
	var changed_payload_token := heartbeat_cache.get_frontier_render_token()
	_checks_append(
		checks,
		changed_payload_error == OK
			and int(changed_payload_token.get("payload_epoch", 0)) == 2
			and int(changed_payload_token.get(
				"payload_selection_generation",
				0
			)) == 14
			and int(heartbeat_cache._frontier_snapshot.get(
				"payload_selection_generation_min",
				0
			)) == 14,
		"a changed full payload increments the render epoch and resets its generation interval"
	)

	var pages: Array = []
	var page_specs := [
		[1, "content/base", "base-upload"],
		[2, "content/replacement", "replacement-upload"],
		[3, "content/enhancement", "enhancement-upload"],
		[4, "content/preload", "preload-upload"]
	]
	for spec: Array in page_specs:
		var page := GaussianPagedGpuStateCacheScript.PageState.new()
		page.page_id = int(spec[0])
		page.content_identity = String(spec[1])
		page.upload_id = String(spec[2])
		page.generation = 1
		page.unaligned_bytes = 256
		page.state = "uploading"
		cache._initialize_page_upload_priority(page, PRELOAD)
		var enqueued: Dictionary = cache._enqueue_page_upload(
			page,
			"contract-test"
		)
		pages.push_back(page)
		_checks_append(
			checks,
			bool(enqueued.get("accepted", false)),
			"v3 prioritized enqueue accepts %s" % String(spec[1])
		)

	var expected_tiers := [CURRENT_BASE, REPLACEMENT_BASE, CURRENT_ENHANCEMENT, PRELOAD]
	var expected_calls := runtime.prioritized_calls
	_checks_append(
		checks,
		expected_calls.size() == expected_tiers.size(),
		"v3 emits one prioritized enqueue per base/replacement/enhancement/preload plane"
	)
	_checks_append(
		checks,
		expected_calls.size() > 0
			and initial_snapshot["selected_uris"].has("cesium://base")
			and not initial_snapshot.has("displayed_page_uris")
			and pages[0].state == "uploading"
			and String(expected_calls[0].get("priority_tier", "")) == CURRENT_BASE
			and int(expected_calls[0].get("priority_generation", 0)) == 11,
		"an unpublished Cesium-selected base is queued as current_frontier_missing_base at its selection generation"
	)
	for index: int in range(mini(expected_calls.size(), expected_tiers.size())):
		var call: Dictionary = expected_calls[index]
		var page: GaussianPagedGpuStateCacheScript.PageState = pages[index]
		_checks_append(
			checks,
			String(call.get("priority_tier", "")) == expected_tiers[index]
				and int(call.get("priority_generation", 0)) == 11
				and page.applied_upload_priority_tier == expected_tiers[index]
				and page.applied_upload_priority_generation == 11,
			"priority mapping preserves tier and Cesium selection generation for %s"
				% expected_tiers[index]
		)

		# The queue update is deliberately exercised through the same fake native
		# boundary used by the cache. A newer snapshot may reprioritize work that
		# is still uploading, but never mutates an already submitted page.
		if index == 0:
			cache._pages[page.page_id] = page
			cache._set_desired_upload_priority(page, expected_tiers[index], 12)
			var update_error := cache._apply_pending_upload_priority_updates()
			_checks_append(
				checks,
				update_error == OK
					and runtime.update_calls.size() == 1
					and int(runtime.update_calls[0].get("priority_generation", 0)) == 12
					and page.applied_upload_priority_generation == 12,
				"newer Cesium selection generation updates a pending upload priority"
			)

	# A lower selection generation is rejected before the native call, so a
	# stale update cannot downgrade the live queue ordering.
	cache._set_desired_upload_priority(pages[0], CURRENT_BASE, 11)
	var stale_update := cache._apply_pending_upload_priority_updates()
	_checks_append(
		checks,
		stale_update == ERR_CANT_CREATE
			and String(cache.get_last_error().get("error_id", ""))
				== "GDGS_UPLOAD_PRIORITY_GENERATION_STALE"
			and runtime.update_calls.size() == 1,
		"stale upload priority generation fails closed without a native update"
	)

	var accepted_signature := String(cache._frontier_snapshot.get("signature", ""))
	var stale_snapshot := _snapshot(
		2,
		7,
		10,
		initial_snapshot["selected_uris"],
		initial_snapshot["render_frontier_uris"],
		identities,
		priorities
	)
	var stale_error := cache.record_cesium_frontier_snapshot(stale_snapshot)
	_checks_append(
		checks,
		stale_error == ERR_CANT_CREATE
			and String(cache.get_last_error().get("error_id", ""))
				== "GDGS_FRONTIER_SELECTION_GENERATION_STALE"
			and String(cache._frontier_snapshot.get("signature", ""))
				== accepted_signature,
		"stale Cesium frontier selection generation leaves the accepted snapshot intact"
	)

	var conflicting_snapshot: Dictionary = initial_snapshot.duplicate(true)
	conflicting_snapshot["selected_uris"] = ["cesium://different"]
	var conflict_error := cache.record_cesium_frontier_snapshot(
		conflicting_snapshot
	)
	_checks_append(
		checks,
		conflict_error == ERR_CANT_CREATE
			and String(cache.get_last_error().get("error_id", ""))
			== "GDGS_FRONTIER_SNAPSHOT_CONFLICT"
			and String(cache._frontier_snapshot.get("signature", ""))
			== accepted_signature,
		"conflicting same-serial Cesium snapshot fails closed"
	)

	cache.record_responsive_frame_telemetry({
		"selection_generation": 11,
		"camera_generation": 4,
		"displayed_content_identities": ["content/base"],
		"quality_state": "INTERACTIVE",
		"effective_maximum_screen_space_error": 1024.0
	})
	var complete_telemetry := cache.get_latest_telemetry()
	var expected_selected_uris: Array = initial_snapshot["selected_uris"].duplicate()
	expected_selected_uris.sort()
	var expected_render_frontier_uris: Array = initial_snapshot["render_frontier_uris"].duplicate()
	expected_render_frontier_uris.sort()
	_checks_append(
		checks,
		complete_telemetry.get("selected_uris", null) == expected_selected_uris
			and complete_telemetry.get("render_frontier_uris", null)
			== expected_render_frontier_uris
			and complete_telemetry.get("displayed_page_uris", null)
			== ["cesium://base"]
			and int(complete_telemetry.get("selection_generation", 0)) == 11
			and int(complete_telemetry.get("displayed_selection_generation", 0)) == 11,
		"complete frontier and content-identity mappings publish URI telemetry with generation"
	)
	cache.record_responsive_frame_telemetry({
		"selection_generation": 12,
		"camera_generation": 5,
		"displayed_content_identities": ["content/base"]
	})
	var stale_telemetry := cache.get_latest_telemetry()
	var stale_reasons: Dictionary = stale_telemetry.get(
		"unavailable_reasons",
		{}
	)
	_checks_append(
		checks,
		stale_telemetry.get("selected_uris", "sentinel") == null
			and stale_telemetry.get("render_frontier_uris", "sentinel") == null
			and stale_telemetry.get("displayed_page_uris", "sentinel") == null
			and String(stale_reasons.get("selected_uris", ""))
			== "GDGS_FRONTIER_SNAPSHOT_STALE"
			and String(stale_reasons.get("displayed_page_uris", ""))
			== "GDGS_FRONTIER_SNAPSHOT_STALE",
		"a camera/selection generation mismatch fails closed for every URI telemetry set"
	)

	var ahead_snapshot: Dictionary = initial_snapshot.duplicate(true)
	ahead_snapshot["snapshot_serial"] = 3
	ahead_snapshot["selection_generation"] = 12
	ahead_snapshot["render_frontier_uris"] = ["cesium://replacement"]
	var ahead_record := cache.record_cesium_frontier_snapshot(ahead_snapshot)
	cache.record_responsive_frame_telemetry({
		"selection_generation": 11,
		"camera_generation": 6,
		"displayed_content_identities": ["content/base"]
	})
	var ahead_telemetry := cache.get_latest_telemetry()
	var ahead_reasons: Dictionary = ahead_telemetry.get(
		"unavailable_reasons",
		{}
	)
	_checks_append(
		checks,
		ahead_record == OK
			and ahead_telemetry.get("selected_uris", "sentinel") == null
			and ahead_telemetry.get("render_frontier_uris", "sentinel") == null
			and ahead_telemetry.get("displayed_page_uris", "sentinel") == null
			and String(ahead_reasons.get("selected_uris", ""))
			== SNAPSHOT_AHEAD_REASON
			and String(ahead_reasons.get("render_frontier_uris", ""))
			== SNAPSHOT_AHEAD_REASON
			and String(ahead_reasons.get("displayed_page_uris", ""))
			== SNAPSHOT_AHEAD_REASON,
		"a Cesium frontier snapshot ahead of the rendered frame fails closed with a stable generation-ahead reason"
	)

	var incomplete_selection_cache := GaussianPagedGpuStateCacheScript.new()
	incomplete_selection_cache._native_runtime = runtime
	incomplete_selection_cache._native_configured = true
	var incomplete_selection_snapshot: Dictionary = initial_snapshot.duplicate(true)
	incomplete_selection_snapshot["snapshot_serial"] = 2
	incomplete_selection_snapshot["selection_complete"] = false
	_checks_append(
		checks,
		incomplete_selection_cache.set_streaming_profile(_v3_profile()) == OK
			and incomplete_selection_cache.record_cesium_frontier_snapshot(
				incomplete_selection_snapshot
			) == OK,
		"an incomplete selected set is retained for priority but not published as complete telemetry"
	)
	incomplete_selection_cache.record_responsive_frame_telemetry({
		"selection_generation": 11,
		"camera_generation": 4,
		"displayed_content_identities": ["content/base"]
	})
	var incomplete_selection_telemetry := incomplete_selection_cache.get_latest_telemetry()
	_checks_append(
		checks,
		incomplete_selection_telemetry.get("selected_uris", "sentinel") == null
			and String(Dictionary(incomplete_selection_telemetry.get(
				"unavailable_reasons",
				{}
			)).get("selected_uris", ""))
			== "GDGS_CESIUM_SELECTION_SNAPSHOT_INCOMPLETE",
		"incomplete selected frontier keeps selected URI telemetry null with a stable reason"
	)

	var incomplete_cache := GaussianPagedGpuStateCacheScript.new()
	incomplete_cache._native_runtime = runtime
	incomplete_cache._native_configured = true
	_checks_append(
		checks,
		incomplete_cache.set_streaming_profile(_v3_profile()) == OK,
		"incomplete-map probe configures the v3 profile"
	)
	var incomplete_snapshot: Dictionary = initial_snapshot.duplicate(true)
	incomplete_snapshot["content_uri_by_identity"] = {}
	_checks_append(
		checks,
		incomplete_cache.record_cesium_frontier_snapshot(incomplete_snapshot) == OK,
		"frontier snapshot remains admissible when URI telemetry mapping is incomplete"
	)
	incomplete_cache.record_responsive_frame_telemetry({
		"selection_generation": 11,
		"camera_generation": 4,
		"displayed_content_identities": ["content/base"]
	})
	var incomplete_telemetry := incomplete_cache.get_latest_telemetry()
	var incomplete_reason := String(
		Dictionary(incomplete_telemetry.get("unavailable_reasons", {})).get(
			"displayed_page_uris",
			""
		)
	)
	_checks_append(
		checks,
		incomplete_telemetry.get("displayed_page_uris", "sentinel") == null
			and incomplete_reason == "GDGS_DISPLAYED_PAGE_URI_MAPPING_INCOMPLETE",
		"missing displayed URI mapping publishes null telemetry with a stable reason"
	)
	incomplete_cache.record_responsive_frame_telemetry({
		"selection_generation": 11,
		"camera_generation": 5,
		"displayed_content_identities": ["content/base"]
	})
	var repeated_reason := String(
		Dictionary(incomplete_cache.get_latest_telemetry().get(
			"unavailable_reasons",
			{}
		)).get("displayed_page_uris", "")
	)
	_checks_append(
		checks,
		repeated_reason == incomplete_reason,
		"incomplete URI telemetry keeps its reason stable across frames"
	)

	for profile_identity: String in [
		"gdspatial.gaussian.streaming_profile.v1",
		"gdspatial.gaussian.streaming_profile.v2"
	]:
		var legacy_runtime := PriorityCaptureRuntime.new()
		var legacy_cache := GaussianPagedGpuStateCacheScript.new()
		legacy_cache._native_runtime = legacy_runtime
		legacy_cache._native_configured = true
		var legacy_profile := {"profile_identity": profile_identity}
		if profile_identity.ends_with(".v2"):
			legacy_profile["v2_policy"] = {
				"hole_tolerant_initial_publication": true
			}
		var legacy_error := legacy_cache.set_streaming_profile(legacy_profile)
		var legacy_page := GaussianPagedGpuStateCacheScript.PageState.new()
		legacy_page.content_identity = "legacy-content"
		legacy_page.upload_id = "legacy-upload"
		legacy_page.generation = 1
		legacy_page.unaligned_bytes = 256
		legacy_page.state = "uploading"
		var legacy_enqueue: Dictionary = {}
		if legacy_error == OK:
			legacy_enqueue = legacy_cache._enqueue_page_upload(
				legacy_page,
				"legacy-contract-test"
			)
		_checks_append(
			checks,
			legacy_error == OK
				and bool(legacy_enqueue.get("accepted", false))
				and legacy_runtime.legacy_calls.size() == 1
				and legacy_runtime.prioritized_calls.is_empty(),
			"%s keeps the legacy enqueue path without v3 priority calls"
				% profile_identity
		)

	return checks


static func _checks_append(
	checks: Array[Dictionary],
	condition: bool,
	message: String
) -> void:
	checks.push_back({"condition": condition, "message": message})


static func _snapshot(
	snapshot_serial: int,
	tileset_generation: int,
	selection_generation: int,
	selected_uris: Array,
	render_frontier_uris: Array,
	content_uri_by_identity: Dictionary,
	priority_by_content_identity: Dictionary
) -> Dictionary:
	return {
		"schema": SCHEMA,
		"snapshot_serial": snapshot_serial,
		"tileset_generation": tileset_generation,
		"selection_generation": selection_generation,
		"selection_complete": true,
		"render_frontier_complete": true,
		"selected_uris": selected_uris,
		"render_frontier_uris": render_frontier_uris,
		"content_uri_by_identity": content_uri_by_identity,
		"priority_by_content_identity": priority_by_content_identity
	}


static func _v3_profile() -> Dictionary:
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
			"compositor_maximum_pairs_per_view": 8_388_608
		}
	}
