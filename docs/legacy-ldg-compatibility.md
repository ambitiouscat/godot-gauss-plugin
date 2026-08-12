# Legacy LDG Compatibility Profile

Status: development capability in the native Gaussian Edition

The supported input is the **Legacy LDG compatibility profile**. It is the
locked `legacy-ldg-manifest-v1` dialect represented by the controlled
`gauss-test/ldg_plys/tileSet.json` sample: 40 nodes, 39 unique relative PLY
content URIs, private ENU center metadata and Legacy refinement conventions.

This name is deliberate. The input is not advertised as standard 3D Tiles,
and support for this profile is not a standard 3D Tiles conformance claim.
The compatibility normalizer produces an in-memory representation that
Cesium Native can traverse, but that internal representation does not change
the source format's identity or expand the accepted input surface.

This capability is implemented by the native Gaussian Edition. The
GDScript-only `addons/gdgs` package continues to provide the explicit
single-file `GaussianSplatNode` lifecycle; it does not, by itself, contain the
native `GDSpatialTileset3D` streaming runtime.

## Loading Contract

`GDSpatialTileset3D.source_uri` accepts an explicit project-local `res://`
manifest or an allowed `https://` source. Calling `request_load()` reads and
normalizes root metadata only. Before a registered view produces a Cesium
selected set, the implementation performs:

- zero PLY body reads;
- zero PLY converter decodes or prepare calls; and
- zero Gaussian page allocations or GPU uploads.

Cesium Native is the only traversal, selection, refinement and content-ticket
authority. A selected eligible content identity follows one accessor read,
one registered PLY converter decode and one composite prepare/page path.
Manifest traversal never queues the complete 39-URI closure. Unchanged
resident content is not decoded or uploaded again.

For exported projects, the manifest and its referenced PLY closure must be in
the PCK. The same `res://` URIs are used at runtime, with no fallback to a
private absolute operating-system path.

## Gaussian Quality and Resource Profile

Assign an explicit `GDSpatialGaussianStreamingProfile` to
`GDSpatialTileset3D.gaussian_streaming_profile` before `request_load()`.
The property is unloaded-only: after a load generation starts, call
`unload()` before replacing or editing the assigned profile.

```gdscript
var profile := GDSpatialGaussianStreamingProfile.new()
profile.resource_mode = GDSpatialGaussianStreamingProfile.MANUAL
profile.maximum_screen_space_error = 8.0
profile.resident_bytes = 3 * 1024 * 1024 * 1024
profile.staging_bytes = 256 * 1024 * 1024
profile.upload_bytes_per_frame = 64 * 1024 * 1024

tileset.gaussian_streaming_profile = profile
tileset.request_load()
```

`maximum_screen_space_error` is a pixel-error target passed to the sole
Cesium selection/refinement authority. Selected counts and pages are outputs
of manifest geometric error and bounds, camera/projection, viewport/DPR and
that SSE target. They are not fixed page-count rules. In particular, the
`5/8/22` selected counts locked by acceptance tests describe one fixture and
camera trace; they are not production constants.

Resident, staging, per-frame upload, sort workspace, transition, quarantine,
decoded/cache and concurrency limits are capacity and lifetime policies, not
LOD selectors. Values such as 512 MiB or 1 GiB in locked tests are explicit
acceptance inputs or profile limits, not hidden quality rules. Increasing a
resource budget can remove an admission bottleneck, but it does not directly
request a finer LOD; quality remains selected by Cesium from the asset,
camera, viewport and SSE.

The two resource modes are:

- `DEVICE_BALANCED`: resolves the versioned
  `gdspatial.gaussian.device_balanced_policy.v1` from total device memory
  reported by Godot `RenderingDevice` APIs. Its named reserve, ratio and hard
  limits are auditable policy. The plugin performs no direct Vulkan calls and
  no system GPU-memory discovery. If Godot does not report device memory,
  resolution fails closed with `DEVICE_MEMORY_UNAVAILABLE`; assign a valid
  `MANUAL` profile instead.
- `MANUAL`: uses the editor-visible values exactly after validating their
  bounds and cross-budget relationships. It never silently grows a budget.

Leaving `gaussian_streaming_profile` unassigned preserves the immutable
pre-amendment reference-high compatibility path for existing scenes; it does
not silently opt them into a device-derived policy.

## Strict and Compatibility Modes

Both parser modes, `strict` and `compat`, are bounded by JSON size, node count,
depth, URI length and the locked 39-content closure.

- **Strict mode** is the diagnostic/conformance boundary. It rejects the
  unmodified Legacy input with `GDGS_LDG_PROFILE_REQUIRED` and the stable
  `GDGS_LDG_STRICT_*` diagnostics. Rejection occurs before any PLY body I/O.
- **Compatibility mode** is the production route for this exact locked
  profile. It deep-copies and normalizes the manifest in memory, records every
  compatibility rewrite and preserves the source bytes. It does not
  heuristically accept other private dialects.

Malformed structure, count drift, non-finite values, unsafe or absolute
content URIs, traversal, profile mismatch and unsupported source schemes fail
closed before unauthorized content I/O.

## Coordinates

WGS84 is the default and currently enabled coordinate policy. The locked
source center is interpreted as geodetic longitude, latitude and height in
meters. Source ENU coordinates are composed as:

`source local -> source root transform -> WGS84 ENU -> ECEF -> Godot local origin`

Authoritative ECEF anchors survive origin rebases; only their Godot-local
representation changes by the rebase delta.

GCJ02 is never guessed and never converted by an implicit network service. It
may be selected only with an explicit, versioned, licensed and independently
approved coordinate provider. No production provider is currently approved,
so GCJ02 requests fail closed with
`GDGS_LDG_GCJ02_PROVIDER_REQUIRED` or
`GDGS_LDG_GCJ02_PROVIDER_NOT_APPROVED`.

## Lifecycle

The public native lifecycle is explicit:

- `request_load()` starts a new generation and loads root metadata.
- `pause_streaming()` stops new streaming selection work while already issued
  Cesium tickets and late completions drain safely.
- `resume_streaming()` resumes camera-driven selection for the same
  generation.
- `unload()` invalidates the generation, releases Cesium-owned tickets and
  drains adapter pages, RIDs, tasks and budget categories to baseline.

`root_ready` means that bounded manifest metadata is available. It is
deliberately separate from `first_content_ready`; an empty or failed first
content set is never reported as render-ready. Stale completions from an older
generation cannot publish content.

Page readiness requires a real Godot `RenderingDevice` completion readback.
When a backend retains the last asynchronous callback, a subsequent render
event may submit one bounded asynchronous liveness marker for the affected
physically submitted page. The marker's valid GPU readback advances the
monotonic completion watermark and settles each covered proof/publication
once; elapsed frames alone never mark a page ready. Synchronous completion
flushes are limited to explicit shutdown/drain.

## Refinement and Failure Behavior

Replacement is hole-free. While a selected child set is delayed, incomplete,
over budget, malformed, cancelled or fails during upload, the nearest usable
parent or ancestor remains submitted. The parent retires only after the
complete replacement set reaches the frame-boundary readiness proof.

The locked manifest has a contentless root, so the first selected child may
have no usable ancestor. In that case the request exposes an explicit stable
failure such as `BUDGET_EXCEEDED`, leaves `first_content_ready` false, releases
the Cesium ticket and drains late work. It does not guess a sibling, queue all
39 PLY files or publish an empty ready state.

## Rollback

The frozen rollback record is
`legacy-ldg-streaming-disabled-v1`. Stop new requests, call `unload()` for
active tilesets, disable Legacy LDG profile admission in the Edition package
and restart Godot before replacing native binaries. Native extension hot
unload is not a supported rollback mechanism.

Rollback preserves the existing explicit single-file lazy loader. Mesh/GLB/
B3DM support remains an independent feature adapter and is not required by
the Gaussian Edition or by this profile.

## Scope and Evidence

The following remain outside this profile:

- general or standard 3D Tiles conformance;
- KHR Gaussian or SPZ content;
- an online GCJ02 service;
- arbitrary Legacy/private manifest dialects; and
- the independently packaged Mesh adapter.

Machine-bound evidence and private input hashes are intentionally not published
with this repository. Re-run the opt-in local validators against inputs you are
authorized to use before making runtime, performance, or release claims.
