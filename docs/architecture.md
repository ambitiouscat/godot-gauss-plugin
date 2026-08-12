# GDGS Architecture

## Top-Level Layout

- `addons/gdgs`: Shipping plugin.
- `addons/gdgs/editor`: Editor gizmos, export integration, manual compatibility build, and scene migration.
- `addons/gdgs/importers`: Source parsers/decoders, worker-safe payload builder, and the retained but non-default legacy importer implementation.
- `addons/gdgs/runtime`: Explicit asset lifecycle, resources, scene registry, compositor, and rendering internals.
- `tests`: Deterministic headless, editor-scan, PCK export, and local large-dataset acceptance harnesses.
- `docs`: Architecture, plans, research, and measured review records.
- `samples`: Example assets and media.

## Explicit Single-Asset Lifecycle

A new `GaussianSplatNode` serializes a `res://` `source_path`, not a dependency on an expanded Gaussian resource. Path assignment, scene entry, visibility, editor selection, and gizmo evaluation remain metadata-only. Application code controls the lifecycle:

1. `request_load()` obtains the shared render manager and submits a request with a client id and node generation.
2. `GaussianAssetLoader` validates the source, coalesces an identical cache key, or starts/queues a `WorkerThreadPool` job.
3. The worker decodes and builds an immutable dictionary containing metadata plus the canonical `PackedByteArray`.
4. The loader publishes a `GaussianResource`, state/progress/error signals, and a client lease on the main thread.
5. The node registers only after successful publication. `cancel_load()`, `unload()`, source replacement, tree exit, or manager shutdown suppress stale generations and release ownership deterministically.

States are `UNLOADED`, `QUEUED`, `LOADING`, `LOADED`, and `FAILED`. Visibility is a rendering property, not an asset-residency policy.

## Thread Boundaries

| Execution domain | Allowed work | Forbidden work |
| --- | --- | --- |
| WorkerThreadPool | `FileAccess`/ZIP reads, format parsing, bounded image decode, numeric transforms, dictionaries, packed arrays, progress and cancellation checks | Nodes, SceneTree mutation, editor UI, signals to clients, `GaussianResource` publication, render registry, RenderingServer/RIDs |
| Main thread | Request admission, lifecycle state, signals, resource publication, lease/cache bookkeeping, node and registry changes | Long point-record decode loops |
| Render thread | RenderingDevice upload, sort, draw, and GPU cleanup requested by the compositor/manager | Source parsing and scene ownership decisions |

Decoder and builder callbacks report monotonically increasing progress and check cancellation between bounded chunks. A worker result is data-only until the main thread publishes it. Failed and cancelled payloads are never cached.

## Canonical Data and Ownership

V1 retains the shader-compatible layout of 60 float32 values, or 240 bytes, per splat. Newly built `GaussianResource` objects keep exactly one full-size canonical `point_data_byte` array. `point_data_float` and `xyz` remain readable compatibility fields for old serialized resources but are empty in new publications.

The loader cache key is canonical `res://` path + source byte size + modification time. Concurrent identical requests share one job and one immutable resource. Every successful client receives a lease; one client's cancellation/unload does not invalidate another, and the final lease evicts the cache entry. There is deliberately no retained LRU or disk cache in this change.

The scene registry packs each unique resource's canonical bytes once and writes per-node instance indirection/transforms separately. It unregisters a node before that node releases its lease. The render manager owns the loader, registry, GPU state cache, and shutdown ordering.

## Admission and Input Safety

The public workflow accepts only canonical project-local `res://` paths. Parent traversal, absolute paths, drive/URI colons, unsupported suffixes, missing input, truncated records, non-finite values, and checked-size overflows produce stable failures. `res://` remains a Godot virtual-filesystem path so packaged PCK sources do not depend on a host operating-system path.

Default first-stage ceilings are:

- 2 active jobs and 64 queued jobs.
- 4 GiB of queued source bytes.
- 2 GiB per source and 8 GiB decoded payload.
- Point count bounded by the decoded-byte ceiling at the 240-byte V1 stride.
- 4 MiB I/O chunks and cancellation checks at least every 1,024 records in participating loops.

These limits are loader policy, not a complete cross-asset GPU residency budget.

## Supported Single-File Profiles

- GraphDECO-style binary little-endian Gaussian PLY with the documented position, SH, opacity, scale, and rotation properties.
- Current chunk/packed compressed PLY, including the `.compressed.ply` suffix.
- Legacy fixed-record `.splat`.
- Bundled SOG version 2 archives.

ASCII/big-endian/general point-cloud PLY, streamed/directory SOG, SPZ, KHR Gaussian GLB, and 3D Tiles content are outside this loader's current format contract.

The native Gaussian Edition separately supports the locked **Legacy LDG
compatibility profile**. That compatibility path is not part of the
single-file loader and does not expand its decoder contract.

## Editor, Migration, and Export

`plugin.gd` no longer registers `GaussianImportPlugin`, so project discovery does not claim or decode supported raw extensions. The implementation remains available through the explicit **Build legacy GaussianResource...** action. The legacy `gaussian` property continues to load eagerly for compatibility and emits configuration warnings.

The migration action maps loaded legacy resource destinations back to raw sources using `.import` `remap/path` and `deps/dest_files`. It changes only recoverable selected nodes through Undo/Redo; unresolved nodes remain unchanged. Stale import files are intentionally never deleted by plugin code.

The export plugin currently adds every supported project-local raw source to the package. This intentionally simple transitional rule guarantees PCK-aware `res://` access; a later dependency-graph exporter may narrow the set. Text-scene external source references are reported as export errors, and runtime admission independently rejects non-project paths.

## Diagnostics and Regression Gates

Setting `GDGS_DIAGNOSTICS=1` enables test/diagnostic counters for importer, decoder, builder, active jobs, queued bytes, leases, registered nodes, retained canonical bytes, and modeled GPU bytes. Diagnostics are mutex-protected and disabled by default. They must not be treated as a production telemetry or memory-profiler API.

Required regression layers are:

- Deterministic generated fixture suite for all supported profiles and malformed/cancellation cases.
- Isolated editor scan proving zero automatic importer/decoder/builder calls.
- Exported PCK runtime smoke for PLY, compressed PLY, SPLAT, and SOG v2.
- Local `gauss-test/ldg_plys` single-file acceptance proving metadata-only
  discovery plus explicit cancel/retry/share/unload on representative sources.
- Native Legacy LDG acceptance proving metadata-only manifest readiness,
  Cesium-selected streaming, all 39 URI identities accounted for, bounded
  refinement, lifecycle drain, PCK containment and Gaussian Edition
  independence.

## Render Split

- `gaussian_render_manager.gd`: Shared orchestration, loader ownership, and shutdown lifetime.
- `gaussian_scene_registry.gd`: Loaded scene nodes, unique canonical CPU buffer, instance indirection, and transforms.
- `gaussian_gpu_state_cache.gd`: Render-state caching and GPU resource lifetime.
- `gaussian_renderer.gd`: Per-frame render execution against active state.

## Legacy LDG Streaming Boundary

The **Legacy LDG compatibility profile** is implemented in the native
Gaussian Edition, not in `GaussianAssetLoader`. `GDSpatialTileset3D` owns the
public `request_load()` / `pause_streaming()` / `resume_streaming()` /
`unload()` generation, while Spatial Core owns the accessor, Cesium tileset,
views, budgets and feature-prepare composition.

The Legacy normalizing accessor accepts only the locked
`legacy-ldg-manifest-v1` shape. Strict mode rejects the private dialect before
content I/O; production compatibility mode normalizes a deep copy in memory.
WGS84 is the enabled default. GCJ02 requires a versioned, licensed and
separately approved provider; without one it fails closed.

Root readiness is metadata-only and causes zero PLY reads. Cesium alone owns
camera traversal, selected sets, refinement and content tickets. Each eligible
content passes through one PLY converter and the existing composite prepare
owner into DG-5B Gaussian page admission. No second scheduler, transport,
raw/decoded cache or cancellation domain is introduced.

An optional, unloaded-only `GDSpatialGaussianStreamingProfile` splits quality
authority from capacity policy. `maximum_screen_space_error` is the pixel
error target consumed by Cesium's sole selection/refinement path; selected
page counts follow manifest geometric error/bounds, camera/projection,
viewport/DPR and SSE, and are not fixed count rules. Resident, staging,
upload, workspace, transition, quarantine, cache and concurrency budgets
govern admission and lifetime only; budgets are not LOD selectors.
`DEVICE_BALANCED` derives a versioned policy exclusively through Godot
`RenderingDevice` APIs and fails closed with `DEVICE_MEMORY_UNAVAILABLE` when
Godot cannot report total device memory. There are no direct Vulkan calls or
system GPU discovery. `MANUAL` validates exact user values without silent
growth. An absent profile preserves the immutable reference-high
compatibility route.

GPU readiness remains completion-backed. Each final page upload first submits
Godot's asynchronous four-byte `RenderingDevice` readback proof. If a later
render event still observes that physically submitted page pending, the
renderer may enqueue one bounded asynchronous liveness marker on the same
device queue. A valid later marker advances the monotonic completion
watermark and settles covered earlier proofs exactly once. Render-frame age
only triggers the extra request; it never substitutes for GPU completion.
Synchronous readback is reserved for explicit shutdown/drain and is not used
in the streaming render path.

REPLACE visibility retains the nearest usable ancestor until the complete
child set is ready. If the contentless root has no usable ancestor, first
content failure is explicit and never creates false readiness, sibling
fallback or all-39 loading. Rollback
`legacy-ldg-streaming-disabled-v1` disables profile admission and requires a
Godot restart before native binary replacement; single-file lazy loading and
the independent Mesh adapter remain available.

The source is always called the Legacy LDG compatibility profile. Producing a
Cesium-readable in-memory manifest is not a standard 3D Tiles conformance
claim.
