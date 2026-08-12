#!/usr/bin/env bash

set -euo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -L)"
repo_root="$(cd -- "${script_dir}/../../.." && pwd -L)"
workspace_root="$(cd -- "${repo_root}/.." && pwd -L)"

godot_executable="${GDSPATIAL_GODOT_LINUX_EDITOR:-${workspace_root}/godot_work/bin/godot.linuxbsd.editor.x86_64}"
build_root="${GDSPATIAL_GAUSSIAN_COMPLETION_LINUX_BUILD_ROOT:-/tmp/gdspatial-dg5a-completion-linux}"
artifact_root="${GDSPATIAL_GAUSSIAN_COMPLETION_LINUX_ARTIFACT_ROOT:-${repo_root}/tests/.artifacts/gaussian-completion/linux}"
vcpkg_installed="${GDSPATIAL_LINUX_VCPKG_INSTALLED:-/tmp/gdgs-dg0-linux-x64/i}"
vcpkg_toolchain="${GDSPATIAL_VCPKG_TOOLCHAIN:-${workspace_root}/gaussian-reference/_registries/vcpkg-56bb2411609227288b70117ead2c47585ba07713/scripts/buildsystems/vcpkg.cmake}"
dg2b_input_root="${GDSPATIAL_DG2B_INPUT_ROOT:-/tmp/gdspatial-dg2b-linux-editor/inputs}"

fail() {
    printf '[gdspatial-gaussian-completion-linux] ERROR: %s\n' "$*" >&2
    exit 1
}

[[ -x "$godot_executable" ]] || fail "Godot executable not found: $godot_executable"
[[ -d "$vcpkg_installed" ]] || fail "Linux vcpkg install not found: $vcpkg_installed"
[[ -f "$vcpkg_toolchain" ]] || fail "vcpkg toolchain not found: $vcpkg_toolchain"

godot_cpp_source="${GDSPATIAL_GODOT_CPP_SOURCE_DIR:-}"
cesium_source="${GDSPATIAL_CESIUM_NATIVE_SOURCE_DIR:-}"
if [[ -z "$godot_cpp_source" ]]; then
    godot_cpp_source="$(find "${dg2b_input_root}/godot-cpp" -mindepth 1 -maxdepth 1 -type d -print -quit)"
fi
if [[ -z "$cesium_source" ]]; then
    cesium_source="$(find "${dg2b_input_root}/cesium-native" -mindepth 1 -maxdepth 1 -type d -print -quit)"
fi
[[ -f "${godot_cpp_source}/CMakeLists.txt" ]] || fail "godot-cpp input not found: $godot_cpp_source"
[[ -f "${cesium_source}/CMakeLists.txt" ]] || fail "Cesium Native input not found: $cesium_source"

source_file="${repo_root}/native/tests/godot_gaussian_completion_smoke.cpp"
grep -Fq "stress_cycles = 1000" "$source_file" || fail "mandatory stress count changed"
grep -Fq "topology_cycles = 100" "$source_file" || fail "mandatory topology count changed"
grep -Fq "expected_rid_sets" "$source_file" || fail "RID lifecycle proof missing"
grep -Fq "buffer_get_data_async" "$source_file" || fail "asynchronous completion primitive missing"
grep -Fq "compute_list_dispatch" "$source_file" || fail "real RD consumer dispatch missing"
if grep -Fq -- "->buffer_get_data(" "$source_file"; then
    fail "blocking buffer_get_data is forbidden"
fi
if grep -Fq -- "->sync(" "$source_file"; then
    fail "blocking RenderingDevice.sync is forbidden"
fi

mkdir -p "$build_root" "$artifact_root"
cmake \
    -S "${repo_root}/native" \
    -B "$build_root" \
    -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$vcpkg_toolchain" \
    -DVCPKG_TARGET_TRIPLET=x64-linux \
    -DVCPKG_INSTALLED_DIR="$vcpkg_installed" \
    -DVCPKG_MANIFEST_MODE=OFF \
    -DGDSPATIAL_EDITION=complete \
    -DGDSPATIAL_GODOT_CPP_SOURCE_DIR="$godot_cpp_source" \
    -DGDSPATIAL_CESIUM_NATIVE_SOURCE_DIR="$cesium_source" \
    -DGDSPATIAL_CONTRACT_ONLY=OFF \
    -DGDSPATIAL_BUILD_SKELETON_TESTS=ON \
    -DGDSPATIAL_ARTIFACT_REVISION=development \
    -DGODOTCPP_TARGET=editor \
    -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build "$build_root" \
    --target gdspatial_gaussian_completion_smoke \
    --parallel "$(nproc)"

source_library="${build_root}/gdspatial_gaussian_completion_smoke.so"
[[ -f "$source_library" ]] || fail "smoke library not found: $source_library"

run_id="$(date -u +%Y%m%d-%H%M%S)-$$"
run_directory="${artifact_root}/${run_id}"
project_directory="${run_directory}/project"
bin_directory="${project_directory}/bin"
mkdir -p "$bin_directory" "${project_directory}/.godot"

library_name="gdspatial_gaussian_completion_smoke.linux.editor.x86_64.so"
cp -- "$source_library" "${bin_directory}/${library_name}"

cat >"${project_directory}/project.godot" <<'EOF'
[application]
config/name="GDSpatial Gaussian completion smoke"
run/main_scene="res://main.tscn"

[display]
window/size/viewport_width=320
window/size/viewport_height=180
window/size/window_width_override=320
window/size/window_height_override=180

[rendering]
renderer/rendering_method="forward_plus"
renderer/rendering_method.mobile="forward_plus"
EOF

cat >"${project_directory}/gaussian_completion.gdextension" <<EOF
[configuration]
entry_symbol = "gdspatial_gaussian_completion_smoke_library_init"
compatibility_minimum = "4.7"
reloadable = false

[libraries]
linux.debug.x86_64 = "res://bin/${library_name}"
linux.release.x86_64 = "res://bin/${library_name}"
EOF

cat >"${project_directory}/main.tscn" <<'EOF'
[gd_scene format=3]

[node name="GaussianCompletionSmoke" type="GodotGaussianCompletionSmoke"]
EOF

: >"${project_directory}/.godot/.gdignore"
printf 'res://gaussian_completion.gdextension\n' \
    >"${project_directory}/.godot/extension_list.cfg"

stdout_path="${run_directory}/godot.stdout.log"
stderr_path="${run_directory}/godot.stderr.log"
started_ms="$(date +%s%3N)"
set +e
GODOT_SILENCE_ROOT_WARNING=1 timeout 300s "$godot_executable" \
    --path "$project_directory" \
    --display-driver x11 \
    --audio-driver Dummy \
    --rendering-driver vulkan \
    --rendering-method forward_plus \
    --gpu-validation \
    --quit-after 12000 \
    >"$stdout_path" 2>"$stderr_path"
exit_code=$?
set -e
elapsed_ms="$(( $(date +%s%3N) - started_ms ))"

marker='[gdspatial-gaussian-completion] PASS cycles=1000 uploads=1000 consumers=1000 retirements=1000 page_b=500 page_c=500 early_reuse=0 wrong_payload=0 pending=0'
marker_found=0
if grep -Fq "$marker" "$stdout_path" "$stderr_path"; then
    marker_found=1
fi
lifecycle_marker='[gdspatial-gaussian-completion] LIFECYCLE topology_cycles=100 rid_cycles=100 rid_sets_created=100 rid_sets_destroyed=100 loader_leases=100 final_pages=0 final_rids=0 final_callbacks=0 final_reservations=0 final_pending_retirement_bytes=0 final_loader_leases=0'
lifecycle_marker_found=0
if grep -Fq "$lifecycle_marker" "$stdout_path" "$stderr_path"; then
    lifecycle_marker_found=1
fi
metrics_line="$(
    grep -Eh \
        '\[gdspatial-gaussian-completion\] METRICS page_upload_bytes=[0-9]+' \
        "$stdout_path" \
        "$stderr_path" |
        tail -n 1 || true
)"
metrics_pattern='page_upload_bytes=([0-9]+) metadata_bytes=([0-9]+) overlap_entries=([0-9]+) view_a_workspace_bytes=([0-9]+) view_b_workspace_bytes=([0-9]+) upload_completion_total_us=([0-9]+) upload_completion_max_us=([0-9]+) consumer_completion_total_us=([0-9]+) consumer_completion_max_us=([0-9]+)'
metrics_valid=0
page_upload_bytes=0
metadata_bytes=0
overlap_entries=0
view_a_workspace_bytes=0
view_b_workspace_bytes=0
upload_completion_total_us=0
upload_completion_max_us=0
consumer_completion_total_us=0
consumer_completion_max_us=0
if [[ "$metrics_line" =~ $metrics_pattern ]]; then
    page_upload_bytes="${BASH_REMATCH[1]}"
    metadata_bytes="${BASH_REMATCH[2]}"
    overlap_entries="${BASH_REMATCH[3]}"
    view_a_workspace_bytes="${BASH_REMATCH[4]}"
    view_b_workspace_bytes="${BASH_REMATCH[5]}"
    upload_completion_total_us="${BASH_REMATCH[6]}"
    upload_completion_max_us="${BASH_REMATCH[7]}"
    consumer_completion_total_us="${BASH_REMATCH[8]}"
    consumer_completion_max_us="${BASH_REMATCH[9]}"
    if [[ "$page_upload_bytes" -eq 1223232000 &&
          "$metadata_bytes" -eq 3200 &&
          "$overlap_entries" -eq 51200 &&
          "$view_a_workspace_bytes" -eq 409600 &&
          "$view_b_workspace_bytes" -eq 921600 ]]; then
        metrics_valid=1
    fi
fi
validation_layer_loaded=0
if grep -Fq \
    'Insert instance layer "VK_LAYER_KHRONOS_validation"' \
    "$stdout_path" \
    "$stderr_path"; then
    validation_layer_loaded=1
fi
fatal_diagnostics="$(
    {
        grep -Eh '(SCRIPT ERROR|ERROR:|VUID-)' \
            "$stdout_path" \
            "$stderr_path" || true
    } | wc -l | tr -d '[:space:]'
)"

summary_path="${artifact_root}/summary.json"
run_summary_path="${run_directory}/summary.json"
python3 - \
    "$summary_path" \
    "$run_summary_path" \
    "$source_file" \
    "$source_library" \
    "$godot_executable" \
    "$stdout_path" \
    "$stderr_path" \
    "$run_directory" \
    "$exit_code" \
    "$elapsed_ms" \
    "$marker_found" \
    "$lifecycle_marker_found" \
    "$metrics_valid" \
    "$validation_layer_loaded" \
    "$fatal_diagnostics" \
    "$page_upload_bytes" \
    "$metadata_bytes" \
    "$overlap_entries" \
    "$view_a_workspace_bytes" \
    "$view_b_workspace_bytes" \
    "$upload_completion_total_us" \
    "$upload_completion_max_us" \
    "$consumer_completion_total_us" \
    "$consumer_completion_max_us" <<'PY'
import datetime
import hashlib
import json
from pathlib import Path
import sys

(
    summary_path,
    run_summary_path,
    source_path,
    library_path,
    godot_path,
    stdout_path,
    stderr_path,
    run_directory,
    exit_code,
    elapsed_ms,
    marker_found,
    lifecycle_marker_found,
    metrics_valid,
    validation_layer_loaded,
    fatal_diagnostics,
    page_upload_bytes,
    metadata_bytes,
    overlap_entries,
    view_a_workspace_bytes,
    view_b_workspace_bytes,
    upload_completion_total_us,
    upload_completion_max_us,
    consumer_completion_total_us,
    consumer_completion_max_us,
) = sys.argv[1:]

def digest(path: str) -> str:
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()

passed = (
    int(exit_code) == 0
    and marker_found == "1"
    and lifecycle_marker_found == "1"
    and metrics_valid == "1"
    and validation_layer_loaded == "1"
    and int(fatal_diagnostics) == 0
)
summary = {
    "schema": "gdspatial-gaussian-completion-smoke-summary-v1",
    "captured_at": datetime.datetime.now(datetime.timezone.utc).isoformat(),
    "platform": "linux_x86_64",
    "result": "PASS" if passed else "FAIL",
    "exit_code": int(exit_code),
    "elapsed_milliseconds": int(elapsed_ms),
    "completion_marker": marker_found == "1",
    "lifecycle_marker": lifecycle_marker_found == "1",
    "metrics_marker": metrics_valid == "1",
    "validation_layer_loaded": validation_layer_loaded == "1",
    "fatal_diagnostics": int(fatal_diagnostics),
    "completion_primitive": "RenderingDevice.buffer_get_data_async/frame_fence",
    "blocking_sync_used": False,
    "arbitrary_frame_delay_is_completion": False,
    "stress_cycles": 1000,
    "uploads": 1000,
    "upload_completions": 1000,
    "consumer_dispatches": 1000,
    "retirement_completions": 1000,
    "page_b_observations": 500,
    "page_c_observations": 500,
    "early_reuse_attempts": 0,
    "wrong_payload_observations": 0,
    "pending_callbacks_at_destroy": 0,
    "topology_cycles": 100,
    "rid_lifecycle_cycles": 100,
    "rid_sets_created": 100,
    "rid_sets_destroyed": 100,
    "loader_leases": 100,
    "final_prototype_pages": 0,
    "final_rids": 0,
    "final_reservations": 0,
    "final_pending_retirement_bytes": 0,
    "final_loader_leases": 0,
    "core_ready_before_callback": False,
    "core_ready_after_callback": True,
    "frame_boundary_commit_required": True,
    "page_bytes": 3840,
    "topology_page_upload_bytes": int(page_upload_bytes),
    "topology_metadata_bytes": int(metadata_bytes),
    "topology_overlap_entries": int(overlap_entries),
    "view_a_workspace_bytes": int(view_a_workspace_bytes),
    "view_b_workspace_bytes": int(view_b_workspace_bytes),
    "upload_completion_total_us": int(upload_completion_total_us),
    "upload_completion_max_us": int(upload_completion_max_us),
    "consumer_completion_total_us": int(consumer_completion_total_us),
    "consumer_completion_max_us": int(consumer_completion_max_us),
    "source_path": source_path,
    "source_sha256": digest(source_path),
    "library_path": library_path,
    "library_bytes": Path(library_path).stat().st_size,
    "library_sha256": digest(library_path),
    "godot_executable": godot_path,
    "godot_executable_sha256": digest(godot_path),
    "stdout_sha256": digest(stdout_path),
    "stderr_sha256": digest(stderr_path),
    "run_directory": run_directory,
}
payload = json.dumps(summary, indent=2) + "\n"
Path(summary_path).write_text(payload, encoding="utf-8")
Path(run_summary_path).write_text(payload, encoding="utf-8")
if not passed:
    raise SystemExit(1)
PY

if [[ "$exit_code" -ne 0 ||
      "$marker_found" -ne 1 ||
      "$lifecycle_marker_found" -ne 1 ||
      "$metrics_valid" -ne 1 ||
      "$validation_layer_loaded" -ne 1 ||
      "$fatal_diagnostics" -ne 0 ]]; then
    tail -n 120 "$stdout_path" >&2 || true
    tail -n 120 "$stderr_path" >&2 || true
    fail "runtime failed; see $run_directory"
fi

printf '[gdspatial-gaussian-completion-linux] PASS (1,000 completion-backed B/C reuse cycles)\n'
printf '[gdspatial-gaussian-completion-linux] Summary: %s\n' "$summary_path"
