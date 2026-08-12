#!/usr/bin/env bash

set -euo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd -- "${script_dir}/../../.." && pwd)"

godot_executable="${GDGS_GODOT_LINUX:-}"
godot_cpp_directory="${GDGS_GODOT_CPP:-}"
build_root="${GDGS_LINUX_BUILD_ROOT:-${repo_root}/tests/.artifacts/native-bridge-smoke-linux/build}"
artifact_root="${GDGS_LINUX_ARTIFACT_ROOT:-${repo_root}/tests/.artifacts/native-bridge-smoke-linux}"
display_driver="${GDGS_LINUX_DISPLAY_DRIVER:-x11}"
cycles=1

usage() {
    cat <<'EOF'
Usage: run_bridge_smoke.sh --godot PATH --godot-cpp PATH [options]

Options:
  --build-root PATH      CMake build directory (prefer a native Linux filesystem)
  --artifact-root PATH   Logs and summary directory
  --display-driver NAME  Godot display driver used for the Vulkan run (default: x11)
  --cycles COUNT         Runtime lifecycle cycles (default: 1)
EOF
}

fail() {
    printf '[gdgs-dg2a-linux] ERROR: %s\n' "$*" >&2
    exit 1
}

while (($# > 0)); do
    case "$1" in
        --godot)
            (($# >= 2)) || fail "--godot requires a path"
            godot_executable="$2"
            shift 2
            ;;
        --godot-cpp)
            (($# >= 2)) || fail "--godot-cpp requires a path"
            godot_cpp_directory="$2"
            shift 2
            ;;
        --build-root)
            (($# >= 2)) || fail "--build-root requires a path"
            build_root="$2"
            shift 2
            ;;
        --artifact-root)
            (($# >= 2)) || fail "--artifact-root requires a path"
            artifact_root="$2"
            shift 2
            ;;
        --display-driver)
            (($# >= 2)) || fail "--display-driver requires a value"
            display_driver="$2"
            shift 2
            ;;
        --cycles)
            (($# >= 2)) || fail "--cycles requires a count"
            cycles="$2"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            fail "unknown argument: $1"
            ;;
    esac
done

[[ -x "${godot_executable}" ]] || fail "Linux Godot executable not found: ${godot_executable}"
[[ -d "${godot_cpp_directory}" ]] || fail "pinned godot-cpp checkout not found: ${godot_cpp_directory}"
[[ "${cycles}" =~ ^[1-9][0-9]*$ ]] || fail "--cycles must be a positive integer"
command -v cmake >/dev/null || fail "cmake is required"
command -v ninja >/dev/null || fail "ninja is required"
command -v python3 >/dev/null || fail "python3 is required"
command -v nm >/dev/null || fail "nm is required"

expected_godot_cpp_commit="ba0edfed90512ec64aba51d4295a3e7e30112f86"
actual_godot_cpp_commit="$(git -C "${godot_cpp_directory}" rev-parse HEAD)"
[[ "${actual_godot_cpp_commit}" == "${expected_godot_cpp_commit}" ]] ||
    fail "godot-cpp commit mismatch: expected ${expected_godot_cpp_commit}, got ${actual_godot_cpp_commit}"
git -C "${godot_cpp_directory}" diff --quiet --ignore-submodules HEAD -- ||
    fail "pinned godot-cpp tracked content differs from HEAD"

mkdir -p "${artifact_root}" "${artifact_root}/api" "${build_root}"
artifact_root="$(cd -- "${artifact_root}" && pwd -P)"
build_root="$(cd -- "${build_root}" && pwd -P)"
api_file="${artifact_root}/api/extension_api.json"
api_dump_root="${artifact_root}/api/latest-dump"
[[ "${api_dump_root}" == "${artifact_root}/api/latest-dump" && "${artifact_root}" != "/" ]] ||
    fail "refusing unsafe API dump path: ${api_dump_root}"
rm -rf -- "${api_dump_root}"
mkdir -p "${api_dump_root}"

(
    cd -- "${api_dump_root}"
    GODOT_SILENCE_ROOT_WARNING=1 "${godot_executable}" --headless --dump-extension-api \
        >"${artifact_root}/api.stdout.log" 2>"${artifact_root}/api.stderr.log"
)
[[ -s "${api_dump_root}/extension_api.json" ]] || fail "Godot did not produce extension_api.json"
if [[ ! -f "${api_file}" ]] || ! cmp -s "${api_dump_root}/extension_api.json" "${api_file}"; then
    cp -- "${api_dump_root}/extension_api.json" "${api_file}"
fi
rm -rf -- "${api_dump_root}"

cmake \
    -S "${script_dir}" \
    -B "${build_root}" \
    -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DGDGS_GODOT_CPP_DIR="${godot_cpp_directory}" \
    -DGDGS_CUSTOM_API_FILE="${api_file}" \
    >"${artifact_root}/configure.log" 2>&1 || {
        tail -n 120 "${artifact_root}/configure.log" >&2
        fail "CMake configure failed"
    }

cmake --build "${build_root}" --target gdgs_bridge_smoke --parallel \
    >"${artifact_root}/build.log" 2>&1 || {
        tail -n 160 "${artifact_root}/build.log" >&2
        fail "CMake build failed"
    }

runtime_project="${build_root}/runtime_project"
library_path="${runtime_project}/bin/gdgs_bridge_smoke.linux.editor.x86_64.so"
result_path="${runtime_project}/bridge-smoke-result.json"
[[ -s "${library_path}" ]] || fail "Linux bridge library was not produced: ${library_path}"

initializer_count="$(nm -D --defined-only "${library_path}" | awk '$3 == "gdgs_bridge_smoke_library_init" { count++ } END { print count + 0 }')"
[[ "${initializer_count}" == "1" ]] || fail "expected exactly one exported initializer, found ${initializer_count}"

GODOT_SILENCE_ROOT_WARNING=1 timeout 120s "${godot_executable}" \
    --headless --path "${runtime_project}" --editor --import --quit-after 3 \
    >"${artifact_root}/import.stdout.log" 2>"${artifact_root}/import.stderr.log" || {
        tail -n 80 "${artifact_root}/import.stdout.log" >&2 || true
        tail -n 80 "${artifact_root}/import.stderr.log" >&2 || true
        fail "headless import/load smoke failed"
    }

[[ -n "${DISPLAY:-}" ]] || fail "DISPLAY is unset; a real display driver is required for the Vulkan RD callback"
for ((cycle = 1; cycle <= cycles; cycle++)); do
    rm -f -- "${result_path}"
    run_log="${artifact_root}/run-${cycle}.log"
    GODOT_SILENCE_ROOT_WARNING=1 timeout 120s "${godot_executable}" \
        --path "${runtime_project}" \
        --display-driver "${display_driver}" \
        --audio-driver Dummy \
        --rendering-driver vulkan \
        --rendering-method forward_plus \
        --gpu-validation \
        >"${run_log}" 2>&1 || {
            tail -n 120 "${run_log}" >&2 || true
            fail "Vulkan bridge smoke cycle ${cycle} failed"
        }
    [[ -s "${result_path}" ]] || fail "cycle ${cycle} did not produce bridge-smoke-result.json"
    python3 -c 'import json,sys; result=json.load(open(sys.argv[1], encoding="utf-8")); assert result["ok"] is True' "${result_path}" ||
        fail "cycle ${cycle} result did not pass"
    grep -Fq '[gdgs-bridge-smoke] initialize scene' "${run_log}" || fail "cycle ${cycle} missed initialization"
    grep -Fq '[gdgs-bridge-smoke] terminate scene' "${run_log}" || fail "cycle ${cycle} missed reverse teardown"
    if grep -Eq '^SCRIPT ERROR:|^ERROR:|VUID-' "${run_log}"; then
        grep -E '^SCRIPT ERROR:|^ERROR:|VUID-' "${run_log}" | head -n 40 >&2
        fail "cycle ${cycle} emitted a script, engine, or Vulkan validation error"
    fi
done

cp -- "${result_path}" "${artifact_root}/bridge-smoke-result.json"
python3 - "${artifact_root}" "${godot_executable}" "${api_file}" "${library_path}" \
    "${actual_godot_cpp_commit}" "${cycles}" <<'PY'
import hashlib
import json
import pathlib
import platform
import subprocess
import sys

artifact_root = pathlib.Path(sys.argv[1])
godot = pathlib.Path(sys.argv[2])
api_file = pathlib.Path(sys.argv[3])
library = pathlib.Path(sys.argv[4])
godot_cpp_commit = sys.argv[5]
cycles = int(sys.argv[6])

def sha256(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()

result = json.loads((artifact_root / "bridge-smoke-result.json").read_text(encoding="utf-8"))
run_log = (artifact_root / f"run-{cycles}.log").read_text(encoding="utf-8", errors="replace")
device_line = next((line.strip() for line in run_log.splitlines() if "Using Device #" in line), "unreported")
summary = {
    "schema": "gdgs-dg2a-linux-bridge-smoke-summary-v1",
    "ok": bool(result["ok"]),
    "candidate": {
        "platform": "linux_x64",
        "godot_version": subprocess.check_output([str(godot), "--version"], text=True).strip(),
        "godot_executable_bytes": godot.stat().st_size,
        "godot_executable_sha256": sha256(godot),
        "extension_api_bytes": api_file.stat().st_size,
        "extension_api_sha256": sha256(api_file),
        "godot_cpp_commit": godot_cpp_commit,
        "compiler": subprocess.check_output(["g++", "--version"], text=True).splitlines()[0],
        "glibc": platform.libc_ver()[1],
        "configuration": "Release",
        "precision": "single",
    },
    "native_library": {
        "bytes": library.stat().st_size,
        "sha256": sha256(library),
        "exported_initializer_count": 1,
    },
    "observations": {
        "cycles": cycles,
        "renderer": device_line,
        "hardware_gpu_certified": False,
        "rendering_server_available": bool(result["host"]["rendering_server_available"]),
        "rendering_device_available": bool(result["rendering_device_available"]),
        "compositor_callback_count": int(result["callback_count"]),
        "storage_buffer_create_free_round_trip": bool(result["storage_buffer_round_trip"]),
        "reverse_teardown_observed_each_cycle": True,
    },
}
(artifact_root / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8", newline="\n")
PY

printf '[gdgs-dg2a-linux] PASS: %s lifecycle cycle(s)\n' "${cycles}"
printf '[gdgs-dg2a-linux] Summary: %s\n' "${artifact_root}/summary.json"
