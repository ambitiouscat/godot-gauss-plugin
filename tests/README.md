# gdgs Headless Regression Harness

The repository root is a minimal Godot project used only for automated tests. It does not depend on the external `gauss-test` dataset.

Run the smoke suite from PowerShell:

```powershell
.\tests\run_headless.ps1 -GodotExecutable C:\path\to\godot.console.exe
```

If `-GodotExecutable` is omitted, the runner checks `GDGS_GODOT` and then the workspace sibling `godot_work/bin`. Generated binary fixtures live under ignored `res://tests/.artifacts/runtime-fixtures/` paths so the runtime loader is tested against the same project-local paths used by exported builds. Only their deterministic generator and provenance manifest are tracked. Machine-readable results are written to `tests/.artifacts/`.

The suite covers the canonical 240-byte payload, legacy-resource compatibility and migration metadata, collision snapshots, WorkerThreadPool publication, progress/cancellation, shared leases, cache invalidation, queue limits, path confinement, export-path discovery, malformed input, and all currently supported single-file profiles: standard PLY, compressed PLY, legacy SPLAT, and bundled SOG v2. The PowerShell runner removes the previous JSON report first and accepts success only when the test script writes a fresh report. It also rejects `SCRIPT ERROR:` or line-level `ERROR:` output even if Godot exits with code 0.

The harness uses `GDGS_DIAGNOSTICS=1`. Production runs do not collect these counters unless that environment variable is explicitly set.

The baseline utilities are intentionally separate from the smoke suite:

```powershell
.\tests\baselines\collect_legacy_dataset.ps1 -GaussTestPath ..\gauss-test
.\tests\baselines\run_single_file.ps1 -SourcePath ..\gauss-test\ldg_plys\17_107840_36239.ply
.\tests\baselines\run_editor_scan.ps1
```

The dataset collector reads and hashes existing sources/import artifacts without deleting or reimporting `.godot`. The single-file runner measures decode, build, CPU registry publication, and unload in a controlled headless process; its GPU result is an explicit allocation-model calculation because headless mode creates no Vulkan render state. The editor-scan runner creates a unique ignored project, copies the plugin and a three-point generated PLY into it, and uses Godot's `--import` mode to prove whether project discovery invokes the full importer.

Run packaging and the local 39-file acceptance gates separately:

```powershell
.\tests\export_smoke\run_export_smoke.ps1
.\tests\acceptance\run_gauss_test.ps1 -GaussTestPath ..\gauss-test
```

The export smoke creates a real PCK and explicitly loads standard PLY, compressed PLY, legacy SPLAT, and bundled SOG v2 from packaged `res://` paths. The large-dataset runner requires the local, non-redistributable `gauss-test/ldg_plys` data. It stages the 39 sources into a unique ignored project using same-volume hardlinks when possible, performs an editor rescan, opens a generated scene containing 39 lightweight `source_path` nodes, and then measures cancellation, shared retry, main-thread frame intervals, canonical memory, and final unload on the representative source. It never changes or deletes the original `gauss-test/.godot` cache.

Run the real Forward+ Vulkan GPU-SAFETY matrix separately on a validation-layer-capable workstation:

```powershell
.\tests\gpu\run_gpu_safety.ps1 `
  -GodotExecutable C:\path\to\godot.console.exe `
  -SourcePath C:\path\to\gauss-test\ldg_plys\14_13479_4529.ply
```

The runner first requires `vulkaninfo.exe` to report `VK_LAYER_KHRONOS_validation`; it refuses to call an ordinary Vulkan render a validation pass when the layer is absent. It then stages the local source under ignored `tests/.artifacts/` and runs isolated normal-budget, deliberate-exhaustion, generated extreme-covariance, near-plane, 8K, ultrawide, resize/recreate, and multiple-viewport processes with Vulkan validation enabled. It classifies VUID, out-of-bounds, uninitialized-access, and use-after-free diagnostics itself because Godot's `--gpu-abort` also terminates on non-fatal Windows Vulkan Loader manifest warnings. Every process records projection accounting, full key/value/boundary readback, staged GPU timestamps, and two-frame image-difference evidence. Local Gaussian data and captured images are never committed.

Run the production paged-renderer projection safety gate against a built
Complete Edition GDExtension:

```powershell
.\tests\native\gaussian_runtime_smoke\run_paged_projection_safety.ps1 `
  -GodotExecutable C:\path\to\godot.console.exe `
  -ExtensionBinary C:\path\to\gdspatial_complete.dll
```

This gate exercises the actual paged projection, whole-splat admission, pair
emission, 16-pass radix sort, boundary, and render compute pipeline in five
isolated Vulkan processes. It proves exact 0/1/10/11/>100-bin projection
coverage, extreme covariance, near-plane intersection, 8K and the approved
11,520x2,160 ultrawide profile. Every scenario additionally rejects NaN/Inf
native page payloads and a zero-sized viewport without changing the last
committed submission. The runner requires and activates
`VK_LAYER_KHRONOS_validation`, then rejects VUID, out-of-bounds,
use-after-free, uninitialized-access, Godot `ERROR:`, and GDScript
`SCRIPT ERROR:` diagnostics. Reports and logs remain under ignored
`tests/.artifacts/paged-projection-safety/`.

Run the isolated DG-2A native build/load smoke separately:

```powershell
.\tests\native\bridge_smoke\run_bridge_smoke.ps1 `
  -GodotExecutable C:\path\to\godot.windows.editor.x86_64.console.exe `
  -GodotCppDirectory C:\path\to\pinned\godot-cpp
```

This test compiles a test-only C++20 GDExtension against the candidate host's dumped API, then verifies native class registration, a Vulkan Forward+ Compositor callback, RenderingDevice buffer create/free, validation output, and reverse teardown. It does not fetch or link Cesium and never enters addon/export packaging. See `tests/native/bridge_smoke/README.md` for the exact spike-only lock and artifact behavior.
