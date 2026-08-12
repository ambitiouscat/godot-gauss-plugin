#!/usr/bin/env bash
set -euo pipefail

script_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -L)"
repo_root="$(cd -- "${script_root}/../../.." && pwd -L)"
workspace_root="$(cd -- "${repo_root}/.." && pwd -L)"

godot_executable="${GDGS_GODOT_LINUX:-${workspace_root}/godot_work/bin/godot.linuxbsd.editor.x86_64}"
build_root="${GDGS_COMPOSITE_LINUX_BUILD_ROOT:-/tmp/gdspatial-dg5a-composite-linux}"
artifact_root="${GDGS_COMPOSITE_LINUX_ARTIFACT_ROOT:-${repo_root}/tests/.artifacts/composite-prepare-smoke/linux}"
vcpkg_triplet="${GDSPATIAL_LINUX_VCPKG_TRIPLET:-/tmp/gdgs-dg0-linux-x64/i/x64-linux}"
completion_build="${GDSPATIAL_GAUSSIAN_COMPLETION_LINUX_BUILD_ROOT:-/tmp/gdspatial-dg5a-completion-linux}"
dg2b_input_root="${GDSPATIAL_DG2B_INPUT_ROOT:-/tmp/gdspatial-dg2b-linux-editor/inputs}"
ldg_tileset="${GDGS_LDG_TILESET_LINUX:-${workspace_root}/gauss-test/ldg_plys/tileSet.json}"
page_a="${GDGS_PAGE_A_LINUX:-${workspace_root}/gauss-test/ldg_plys/14_13479_4529.ply}"
generated_ply="${repo_root}/tests/.artifacts/ply-model-smoke/generated-fixtures/graphdeco_lf_dc.ply"

fail() {
    printf '[gdgs-composite-linux] ERROR: %s\n' "$*" >&2
    exit 1
}

[[ -x "${godot_executable}" ]] ||
    fail "Godot executable not found: ${godot_executable}"
[[ -f "${ldg_tileset}" ]] ||
    fail "controlled Legacy LDG tileset not found: ${ldg_tileset}"
[[ -f "${page_a}" ]] ||
    fail "controlled Page A not found: ${page_a}"
[[ -f "${generated_ply}" ]] ||
    fail "generated PLY control not found: ${generated_ply}"
[[ -d "${vcpkg_triplet}/include" ]] ||
    fail "Linux vcpkg triplet not found: ${vcpkg_triplet}"
[[ -f "${completion_build}/bin/libgodot-cpp.linux.editor.x86_64.a" ]] ||
    fail "validated Linux godot-cpp library not found"
[[ -d "${completion_build}/_deps/godot-cpp/gen/include/godot_cpp" ]] ||
    fail "validated Linux godot-cpp generated include not found"
[[ -n "${DISPLAY:-}" ]] ||
    fail "DISPLAY is unset; a real Vulkan display path is required"

expected_tileset_sha="e55c27caf6f08112ae8db32a07e3fb49c65ea2f241d5f919b90c32e628057201"
expected_page_a_sha="150f080698b476d2ad54433f722d66258f25a7d73d6a87d48ef2f2c43f50d3a4"
expected_generated_ply_sha="27313568889786f22a16538755d0c9d1ac2e2301ccb2dc40b3a5802fe5d77b96"
[[ "$(sha256sum "${ldg_tileset}" | awk '{print $1}')" == "${expected_tileset_sha}" ]] ||
    fail "controlled Legacy LDG hash mismatch"
[[ "$(sha256sum "${page_a}" | awk '{print $1}')" == "${expected_page_a_sha}" ]] ||
    fail "controlled Page A hash mismatch"
[[ "$(sha256sum "${generated_ply}" | awk '{print $1}')" == "${expected_generated_ply_sha}" ]] ||
    fail "generated PLY control hash mismatch"

godot_cpp_source="${GDSPATIAL_GODOT_CPP_SOURCE_DIR:-}"
cesium_source="${GDSPATIAL_CESIUM_NATIVE_SOURCE_DIR:-}"
if [[ -z "${godot_cpp_source}" ]]; then
    godot_cpp_source="$(find "${dg2b_input_root}/godot-cpp" \
        -mindepth 1 -maxdepth 1 -type d -print -quit)"
fi
if [[ -z "${cesium_source}" ]]; then
    cesium_source="$(find "${dg2b_input_root}/cesium-native" \
        -mindepth 1 -maxdepth 1 -type d -print -quit)"
fi
[[ -f "${godot_cpp_source}/CMakeLists.txt" ]] ||
    fail "pinned godot-cpp source not found"
[[ -f "${cesium_source}/CMakeLists.txt" ]] ||
    fail "pinned Cesium Native source not found"

mkdir -p "${build_root}" "${artifact_root}"
cmake \
    -S "${script_root}" \
    -B "${build_root}" \
    -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DGDGS_CESIUM_NATIVE_DIR="${cesium_source}" \
    -DGDGS_VCPKG_INSTALLED_TRIPLET_DIR="${vcpkg_triplet}" \
    -DGDGS_GODOT_CPP_DIR="${godot_cpp_source}" \
    -DGDGS_GODOT_CPP_LIBRARY="${completion_build}/bin/libgodot-cpp.linux.editor.x86_64.a" \
    -DGDGS_GODOT_CPP_GENERATED_INCLUDE="${completion_build}/_deps/godot-cpp/gen/include" \
    >"${artifact_root}/configure.log" 2>&1 || {
        tail -n 160 "${artifact_root}/configure.log" >&2
        fail "CMake configure failed"
    }
cmake --build "${build_root}" \
    --target gdgs_composite_prepare_smoke gdgs_composite_bridge_smoke \
    --parallel "$(nproc)" \
    >"${artifact_root}/build.log" 2>&1 || {
        tail -n 220 "${artifact_root}/build.log" >&2
        fail "native build failed"
    }

native_executable="${build_root}/bin/gdgs_composite_prepare_smoke"
project_root="${build_root}/glb_control_project"
extension_library="${project_root}/bin/gdgs_composite_bridge_smoke.linux.editor.x86_64.so"
generated_glb="${artifact_root}/generated_triangle.glb"
[[ -x "${native_executable}" ]] ||
    fail "native CompositePrepare executable is missing"
[[ -f "${extension_library}" ]] ||
    fail "Linux CompositePrepare GDExtension is missing"

"${native_executable}" \
    "${generated_ply}" \
    "${generated_glb}" \
    "${page_a}" \
    "sha256:${expected_page_a_sha}" \
    >"${artifact_root}/native.stdout.log" \
    2>"${artifact_root}/native.stderr.log" ||
    fail "native CompositePrepare Page A sequence failed"
native_result="$(
    grep -E '^\{' "${artifact_root}/native.stdout.log" | tail -n 1
)"
[[ -n "${native_result}" ]] ||
    fail "native CompositePrepare result JSON is missing"
python3 -c '
import json, sys
result = json.loads(sys.stdin.read())
assert result["ok"] is True
assert result["page_a_exercised"] is True
assert result["page_a_view_expired_after_free"] is True
assert result["live_payloads"] == 0
' <<<"${native_result}" ||
    fail "native CompositePrepare result did not close"

# The DG-5A Linux row exercises Page A directly. Do not run the editor GLB
# importer here: the GLB control is native-only in this row, and loading the
# CompositorEffect GDExtension into a headless editor process is outside the
# runtime path being certified.
rm -f -- "${project_root}/fixtures/generated_triangle.glb"

result_path="${artifact_root}/success_ldg_ply.result.json"
pre_png="${artifact_root}/success_ldg_ply.pre-ready.png"
outcome_png="${artifact_root}/success_ldg_ply.outcome.png"
stdout_log="${artifact_root}/success_ldg_ply.stdout.log"
stderr_log="${artifact_root}/success_ldg_ply.stderr.log"
rm -f -- "${result_path}" "${pre_png}" "${outcome_png}"
started_ns="$(date +%s%N)"
GDGS_GLB_CONTROL_RESULT="${result_path}" \
GDGS_GLB_PRE_READY_PNG="${pre_png}" \
GDGS_GLB_CONTROL_PNG="${outcome_png}" \
GDGS_BRIDGE_SCENARIO="success" \
GDGS_BRIDGE_CONTENT_KIND="gaussian" \
GDGS_BRIDGE_CONTENT_PATH="${page_a}" \
GODOT_SILENCE_ROOT_WARNING=1 \
timeout 1200s "${godot_executable}" \
    --path "${project_root}" \
    --display-driver x11 \
    --audio-driver Dummy \
    --rendering-driver vulkan \
    --rendering-method forward_plus \
    --gpu-validation \
    --quit-after 1200 \
    >"${stdout_log}" 2>"${stderr_log}" ||
    fail "Godot Vulkan Page A scenario failed"
elapsed_ms="$(( ($(date +%s%N) - started_ns) / 1000000 ))"

[[ -f "${result_path}" ]] ||
    fail "Godot Page A result is missing"
[[ -f "${pre_png}" && -f "${outcome_png}" ]] ||
    fail "Godot Page A visibility captures are missing"
combined_log="${artifact_root}/success_ldg_ply.combined.log"
{
    cat "${stdout_log}"
    cat "${stderr_log}"
} >"${combined_log}"
grep -Fq 'Insert instance layer "VK_LAYER_KHRONOS_validation"' \
    "${combined_log}" ||
    fail "Khronos validation layer was not inserted"
if grep -Eq '^SCRIPT ERROR:|^ERROR:|VUID-|GDGS_GLB_CONTROL_FAILED' \
    "${combined_log}"; then
    grep -E '^SCRIPT ERROR:|^ERROR:|VUID-|GDGS_GLB_CONTROL_FAILED' \
        "${combined_log}" | head -n 80 >&2
    fail "Godot Page A scenario emitted validation/fatal diagnostics"
fi

python3 - "${result_path}" "${artifact_root}" "${godot_executable}" \
    "${native_executable}" "${extension_library}" "${page_a}" \
    "${ldg_tileset}" "${elapsed_ms}" <<'PY'
import hashlib
import json
import pathlib
import platform
import subprocess
import sys

result_path = pathlib.Path(sys.argv[1])
artifact_root = pathlib.Path(sys.argv[2])
godot = pathlib.Path(sys.argv[3])
native_executable = pathlib.Path(sys.argv[4])
extension_library = pathlib.Path(sys.argv[5])
page_a = pathlib.Path(sys.argv[6])
tileset = pathlib.Path(sys.argv[7])
elapsed_ms = int(sys.argv[8])

def sha256(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()

result = json.loads(result_path.read_text(encoding="utf-8"))
assert result["ok"] is True
outcome = result["outcome_state"]
final = result["final_state"]
assert outcome["content_kind"] == "gaussian"
assert outcome["ticket_gpu_completion_observed"] is True
assert outcome["ticket_render_ready"] is True
assert outcome["ticket_replacement_committed"] is True
assert outcome["completion_callback_received"] is True
assert outcome["completion_callback_on_render_thread"] is True
assert outcome["completion_proof_bytes_valid"] is True
assert final["retired"] is True
assert final["live_payloads"] == 0
assert result["hole_frames"] == 0
assert result["early_child_frames"] == 0

combined_log = (
    artifact_root / "success_ldg_ply.combined.log"
).read_text(encoding="utf-8", errors="replace")
device_line = next(
    (line.strip() for line in combined_log.splitlines()
     if "Using Device #" in line),
    "unreported",
)
vulkan_line = next(
    (line.strip() for line in combined_log.splitlines()
     if "Vulkan API" in line),
    "unreported",
)
native_line = next(
    line for line in
    (artifact_root / "native.stdout.log").read_text(
        encoding="utf-8", errors="replace"
    ).splitlines()
    if line.startswith("{")
)
native = json.loads(native_line)
summary = {
    "schema": "gdgs-dg5a-composite-prepare-linux-summary-v1",
    "captured_at": subprocess.check_output(
        ["date", "-u", "+%Y-%m-%dT%H:%M:%SZ"], text=True
    ).strip(),
    "ok": True,
    "verdict": "PASS",
    "platform": "linux_x86_64",
    "compiler": subprocess.check_output(
        ["g++", "--version"], text=True
    ).splitlines()[0],
    "glibc": platform.libc_ver()[1],
    "godot": subprocess.check_output(
        [str(godot), "--version"], text=True
    ).strip(),
    "vulkan": vulkan_line,
    "device": device_line,
    "validation_layer_loaded": True,
    "validation_layer": "VK_LAYER_KHRONOS_validation",
    "elapsed_milliseconds": elapsed_ms,
    "inputs": {
        "page_a_bytes": page_a.stat().st_size,
        "page_a_sha256": sha256(page_a),
        "ldg_tileset_bytes": tileset.stat().st_size,
        "ldg_tileset_sha256": sha256(tileset),
    },
    "native_sequence": native,
    "runtime_sequence": result,
    "artifacts": {
        "godot_executable_sha256": sha256(godot),
        "native_executable_bytes": native_executable.stat().st_size,
        "native_executable_sha256": sha256(native_executable),
        "gdextension_bytes": extension_library.stat().st_size,
        "gdextension_sha256": sha256(extension_library),
        "stdout_sha256": sha256(
            artifact_root / "success_ldg_ply.stdout.log"
        ),
        "stderr_sha256": sha256(
            artifact_root / "success_ldg_ply.stderr.log"
        ),
        "pre_ready_png_sha256": sha256(
            artifact_root / "success_ldg_ply.pre-ready.png"
        ),
        "outcome_png_sha256": sha256(
            artifact_root / "success_ldg_ply.outcome.png"
        ),
    },
}
(artifact_root / "summary.json").write_text(
    json.dumps(summary, indent=2) + "\n",
    encoding="utf-8",
    newline="\n",
)
PY

printf '[gdgs-composite-linux] PASS: Page A CompositePrepare -> RD completion -> frame-boundary publication -> teardown\n'
printf '[gdgs-composite-linux] Summary: %s\n' "${artifact_root}/summary.json"
