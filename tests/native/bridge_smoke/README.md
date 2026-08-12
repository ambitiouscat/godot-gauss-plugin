# DG-2A native bridge smoke

This isolated test proves exact Windows x64 and Linux x64 Godot/godot-cpp candidates before Cesium bridge code is introduced. It builds a test-only GDExtension, registers native classes, executes a Vulkan Forward+ `CompositorEffect` callback, creates and frees a small RenderingDevice storage buffer, and verifies process-exit teardown.

The runner never fetches dependencies. Pass a pinned checkout or set `GDGS_GODOT_CPP`; pass the candidate host or set `GDGS_GODOT`. If omitted, the runner searches the current directory and its parents for workspace-local `gaussian-reference/godot-cpp` and `godot_work/bin` candidates.

```powershell
.\tests\native\bridge_smoke\run_bridge_smoke.ps1 `
  -GodotExecutable C:\path\to\godot.windows.editor.x86_64.console.exe `
  -GodotCppDirectory C:\path\to\pinned\godot-cpp
```

The godot-cpp commit must be `ba0edfed90512ec64aba51d4295a3e7e30112f86`, and its tracked content must match that commit. The candidate Godot host dumps its own `extension_api.json`; unchanged API bytes retain their timestamp so incremental builds do not regenerate all bindings.

Generated API files, CMake output, the runtime test project, DLL/PDB, logs, and machine summary live under ignored `tests/.artifacts/native-bridge-smoke/`. This target is not part of the addon or an export package. DG-2A success is spike evidence only, not a production ABI support claim.

The Linux runner requires a Linux Godot editor built from the candidate commit, the same pinned godot-cpp checkout, CMake, Ninja, Python 3, and a real display driver for the Vulkan callback. Prefer a native Linux filesystem for `--build-root`; a repository mounted through `/mnt` is substantially slower for generated bindings.

```bash
./tests/native/bridge_smoke/run_bridge_smoke.sh \
  --godot /path/to/godot.linuxbsd.editor.x86_64 \
  --godot-cpp /path/to/pinned/godot-cpp \
  --build-root /native/linux/path/gdgs-bridge-build \
  --cycles 3
```

`--headless` is used only for API dump and import. The actual callback run uses X11/WSLg plus Vulkan because Godot's headless display driver intentionally exposes no RenderingDevice. A software Vulkan result such as llvmpipe proves ABI, registration, RD callback, resource round-trip, and teardown behavior, but does not certify Linux GPU performance.

## DG-3 Legacy LDG normalizer

The same isolated GDExtension also contains the spike-only `LegacyLdgTilesetNormalizer`. Strict mode rejects the private LDG dialect. Compatibility mode applies bounded, provenance-recorded normalization without mutating its input, preserves safe relative PLY URIs, and converts WGS84 ENU coordinates to ECEF and right-handed Godot-local coordinates.

The committed fixtures are self-generated and hash-locked by `fixtures/ldg/manifest.json`. The real `gauss-test/ldg_plys/tileSet.json` remains outside this repository and is accepted only when its SHA-256 matches the controlled manifest. Pass its path explicitly or set `GDGS_LDG_TILESET`:

```powershell
.\tests\native\bridge_smoke\run_ldg_normalizer.ps1 `
  -GodotExecutable C:\path\to\godot.windows.editor.x86_64.console.exe `
  -GodotCppDirectory C:\path\to\pinned\godot-cpp `
  -LocalTilesetPath C:\path\to\gauss-test\ldg_plys\tileSet.json
```

The runner first repeats DG-2A, then verifies fixture and local-dataset hashes, strict errors, compatibility limits, the 40-node/39-URI local result, coordinate goldens, and a Vulkan-rendered placement marker. Machine results and the marker PNG stay under ignored `tests/.artifacts/native-bridge-smoke/`.

`fixture-oracle` version `1` is the only GCJ02 provider admitted by this test target. It exists only to prove the provider/version/tolerance contract and is not a production conversion service. Production requests for GCJ02 must remain disabled until a separately approved provider is pinned; raw GCJ02 coordinates are never interpreted as WGS84.
