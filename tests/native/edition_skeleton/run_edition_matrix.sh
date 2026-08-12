#!/usr/bin/env bash

set -Eeuo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd -- "${script_dir}/../../.." && pwd)"
workspace_root="$(cd -- "${repo_root}/.." && pwd)"

editor="${GDSPATIAL_GODOT_LINUX_EDITOR:-${workspace_root}/godot_work/bin/godot.linuxbsd.editor.x86_64}"
template_debug="${GDSPATIAL_GODOT_LINUX_TEMPLATE_DEBUG:-${workspace_root}/godot_work/bin/godot.linuxbsd.template_debug.x86_64}"
template_release="${GDSPATIAL_GODOT_LINUX_TEMPLATE_RELEASE:-${workspace_root}/godot_work/bin/godot.linuxbsd.template_release.x86_64}"
artifact_root="${GDSPATIAL_LINUX_ARTIFACT_ROOT:-${workspace_root}/g/build/linux-edition-artifacts}"
output_directory="${GDSPATIAL_LINUX_MATRIX_OUTPUT:-${repo_root}/tests/.artifacts/linux-edition-matrix}"
display_driver="${GDSPATIAL_LINUX_DISPLAY_DRIVER:-x11}"
cycles=3
timeout_seconds=120
rows=()
editions=()

usage() {
    cat <<'EOF'
Usage: run_edition_matrix.sh [options]

Runs fresh-process Linux editor/template_debug/template_release smoke cycles
against Gaussian, 3D Tiles, and Complete Edition binaries.

Options:
  --row ID                    Select one row; repeat for more rows
  --edition ID                Select one Edition; repeat for more Editions
  --editor PATH               Godot Linux editor
  --template-debug PATH       Godot Linux template_debug
  --template-release PATH     Godot Linux template_release
  --artifact-root PATH        Root produced by build_linux_editions.sh
  --output PATH               Persistent logs and summary
  --display-driver NAME       Display driver (default: x11)
  --cycles COUNT              Fresh processes per combination (default: 3)
  --timeout-seconds COUNT     Per-process/export timeout (default: 120)

Row IDs:
  linux_x86_64_editor_release
  linux_x86_64_template_debug
  linux_x86_64_template_release
EOF
}

fail() {
    printf '[gdspatial-linux-matrix] ERROR: %s\n' "$*" >&2
    exit 1
}

while (($# > 0)); do
    case "$1" in
        --row)
            (($# >= 2)) || fail "--row requires a value"
            rows+=("$2")
            shift 2
            ;;
        --edition)
            (($# >= 2)) || fail "--edition requires a value"
            editions+=("$2")
            shift 2
            ;;
        --editor)
            (($# >= 2)) || fail "--editor requires a path"
            editor="$2"
            shift 2
            ;;
        --template-debug)
            (($# >= 2)) || fail "--template-debug requires a path"
            template_debug="$2"
            shift 2
            ;;
        --template-release)
            (($# >= 2)) || fail "--template-release requires a path"
            template_release="$2"
            shift 2
            ;;
        --artifact-root)
            (($# >= 2)) || fail "--artifact-root requires a path"
            artifact_root="$2"
            shift 2
            ;;
        --output)
            (($# >= 2)) || fail "--output requires a path"
            output_directory="$2"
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
        --timeout-seconds)
            (($# >= 2)) || fail "--timeout-seconds requires a count"
            timeout_seconds="$2"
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

[[ "$cycles" =~ ^[1-9][0-9]*$ ]] || fail "--cycles must be positive"
[[ "$timeout_seconds" =~ ^[1-9][0-9]*$ ]] || fail "--timeout-seconds must be positive"
command -v python3 >/dev/null || fail "python3 is required"
[[ -n "${DISPLAY:-}" ]] || fail "DISPLAY is unset; the Vulkan smoke requires WSLg/X11"

python_args=(
    "$repo_root"
    "$editor"
    "$template_debug"
    "$template_release"
    "$artifact_root"
    "$output_directory"
    "$display_driver"
    "$cycles"
    "$timeout_seconds"
)
python3 - "${python_args[@]}" \
    "$(IFS=,; printf '%s' "${rows[*]-}")" \
    "$(IFS=,; printf '%s' "${editions[*]-}")" <<'PY'
import hashlib
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import time

(
    repo_root_value,
    editor_value,
    template_debug_value,
    template_release_value,
    artifact_root_value,
    output_value,
    display_driver,
    cycles_value,
    timeout_value,
    selected_rows_value,
    selected_editions_value,
) = sys.argv[1:]

repo_root = pathlib.Path(repo_root_value).resolve()
artifact_root = pathlib.Path(artifact_root_value).resolve()
output_root = pathlib.Path(output_value).resolve()
cycles = int(cycles_value)
timeout_seconds = int(timeout_value)

all_rows = {
    "linux_x86_64_editor_release": {
        "binary_tag": "linux.editor.x86_64",
        "executable": pathlib.Path(editor_value).resolve(),
        "target": "editor",
        "static_memory_tracking_expected": True,
        "max_extension_bytes": 268435456,
    },
    "linux_x86_64_template_debug": {
        "binary_tag": "linux.debug.x86_64",
        "executable": pathlib.Path(template_debug_value).resolve(),
        "target": "template_debug",
        "static_memory_tracking_expected": True,
        "max_extension_bytes": 536870912,
    },
    "linux_x86_64_template_release": {
        "binary_tag": "linux.release.x86_64",
        "executable": pathlib.Path(template_release_value).resolve(),
        "target": "template_release",
        "static_memory_tracking_expected": False,
        "max_extension_bytes": 268435456,
    },
}
all_editions = {
    "gaussian": {"has_gaussian": True, "has_mesh_3d_tiles": False},
    "3d_tiles": {"has_gaussian": False, "has_mesh_3d_tiles": True},
    "complete": {"has_gaussian": True, "has_mesh_3d_tiles": True},
}

selected_rows = (
    selected_rows_value.split(",") if selected_rows_value else list(all_rows)
)
selected_editions = (
    selected_editions_value.split(",")
    if selected_editions_value
    else list(all_editions)
)
unknown_rows = sorted(set(selected_rows) - set(all_rows))
unknown_editions = sorted(set(selected_editions) - set(all_editions))
if unknown_rows:
    raise SystemExit(f"unknown row(s): {', '.join(unknown_rows)}")
if unknown_editions:
    raise SystemExit(f"unknown Edition(s): {', '.join(unknown_editions)}")

for row in all_rows.values():
    if not row["executable"].is_file():
        raise SystemExit(f"Godot host is missing: {row['executable']}")
    if not os.access(row["executable"], os.X_OK):
        raise SystemExit(f"Godot host is not executable: {row['executable']}")

for row in all_rows.values():
    for edition in all_editions:
        binary = artifact_root / row["target"] / edition / f"gdspatial_{edition}.so"
        if not binary.is_file():
            raise SystemExit(f"Edition binary is missing: {binary}")
        if binary.stat().st_size > row["max_extension_bytes"]:
            raise SystemExit(f"Edition binary exceeds size ceiling: {binary}")

output_root.mkdir(parents=True, exist_ok=True)
if "gaussian-reference" in str(output_root).lower() or "digitalearth-dev" in str(output_root).lower():
    raise SystemExit("matrix output may not enter a reference checkout")

windows_runner = repo_root / "tests/native/edition_skeleton/run_windows_edition_matrix.ps1"
runner_text = windows_runner.read_text(encoding="utf-8").replace("\r\n", "\n")
start_marker = 'Write-Utf8File -Path (Join-Path $projectDirectory "main.gd") -Content @"\n'
start = runner_text.find(start_marker)
if start < 0:
    raise SystemExit("could not locate authoritative matrix GDScript start marker")
start += len(start_marker)
end = runner_text.find('\n"@\n', start)
if end < 0:
    raise SystemExit("could not locate authoritative matrix GDScript end marker")
gdscript_template = runner_text[start:end]

fatal_pattern = re.compile(r"(?m)(SCRIPT ERROR|ERROR:|VUID-)")

def sha256(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()

def maximum_required_glibc(path: pathlib.Path) -> str:
    completed = subprocess.run(
        ["readelf", "--version-info", str(path)],
        capture_output=True,
        text=True,
        errors="replace",
    )
    if completed.returncode != 0:
        raise SystemExit(f"readelf failed for Godot host: {path}")
    versions = {
        tuple(int(part) for part in value.split("."))
        for value in re.findall(r"GLIBC_([0-9]+\.[0-9]+)", completed.stdout)
    }
    if not versions:
        raise SystemExit(f"Godot host has no glibc symbol baseline: {path}")
    maximum = max(versions)
    if maximum > (2, 38):
        raise SystemExit(
            f"Godot host exceeds the frozen GLIBC_2.38 baseline: {path}"
        )
    return "GLIBC_" + ".".join(str(part) for part in maximum)

def write(path: pathlib.Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", newline="\n")

def process_memory(pid: int) -> tuple[int, int]:
    status = pathlib.Path(f"/proc/{pid}/status")
    if not status.is_file():
        return 0, 0
    values = {}
    for line in status.read_text(encoding="utf-8", errors="replace").splitlines():
        if ":" not in line:
            continue
        key, value = line.split(":", 1)
        match = re.search(r"(\d+)", value)
        if match:
            values[key] = int(match.group(1)) * 1024
    return values.get("VmRSS", 0), values.get("RssAnon", 0)

def run_checked(
    command: list[str],
    cwd: pathlib.Path,
    stdout_path: pathlib.Path,
    stderr_path: pathlib.Path,
) -> tuple[int, str]:
    started = time.monotonic()
    try:
        completed = subprocess.run(
            command,
            cwd=cwd,
            capture_output=True,
            text=True,
            errors="replace",
            timeout=timeout_seconds,
            env={**os.environ, "GODOT_SILENCE_ROOT_WARNING": "1"},
        )
    except subprocess.TimeoutExpired as error:
        write(stdout_path, error.stdout or "")
        write(stderr_path, error.stderr or "")
        raise SystemExit(f"timed out: {' '.join(command)}") from error
    write(stdout_path, completed.stdout)
    write(stderr_path, completed.stderr)
    combined = completed.stdout + "\n" + completed.stderr
    if completed.returncode != 0 or fatal_pattern.search(combined):
        print(combined[-12000:], file=sys.stderr)
        raise SystemExit(f"command failed: {' '.join(command)}")
    return int((time.monotonic() - started) * 1000), combined

host_evidence = {}
for row_id, row in all_rows.items():
    host_evidence[row_id] = {
        "path": str(row["executable"]),
        "bytes": row["executable"].stat().st_size,
        "sha256": sha256(row["executable"]),
        "maximum_required_glibc_symbol": maximum_required_glibc(
            row["executable"]
        ),
        "version": subprocess.check_output(
            [str(row["executable"]), "--version"],
            text=True,
            env={**os.environ, "GODOT_SILENCE_ROOT_WARNING": "1"},
        ).strip(),
    }

results = []
for row_id in selected_rows:
    row = all_rows[row_id]
    for edition in selected_editions:
        edition_contract = all_editions[edition]
        project = output_root / row_id / edition
        if project.exists():
            shutil.rmtree(project)
        bin_directory = project / "bin"
        bin_directory.mkdir(parents=True)

        mappings = []
        for binary_row in all_rows.values():
            source = (
                artifact_root
                / binary_row["target"]
                / edition
                / f"gdspatial_{edition}.so"
            )
            packaged_name = f"gdspatial_{edition}.{binary_row['binary_tag']}.so"
            shutil.copy2(source, bin_directory / packaged_name)
            mappings.append(
                f'{binary_row["binary_tag"]} = "res://bin/{packaged_name}"'
            )

        write(
            project / "project.godot",
            f"""[application]
config/name="GDSpatial {row_id} {edition} matrix smoke"
run/main_scene="res://main.tscn"

[display]
window/size/viewport_width=320
window/size/viewport_height=180
window/size/window_width_override=320
window/size/window_height_override=180

[rendering]
renderer/rendering_method="gl_compatibility"
renderer/rendering_method.mobile="gl_compatibility"
""",
        )
        write(
            project / "gdspatial.gdextension",
            """[configuration]
entry_symbol = "gdspatial_library_init"
compatibility_minimum = "4.7"
reloadable = false

[libraries]
"""
            + "\n".join(mappings)
            + "\n",
        )
        gdscript = (
            gdscript_template
            .replace("$($edition.id)", edition)
            .replace("$($row.id)", row_id)
            .replace(
                "$expectedGaussian",
                "true" if edition_contract["has_gaussian"] else "false",
            )
            .replace(
                "$expectedMesh",
                "true" if edition_contract["has_mesh_3d_tiles"] else "false",
            )
            .replace(
                "gdspatial-windows-edition-row-smoke-v1",
                "gdspatial-linux-edition-row-smoke-v1",
            )
        )
        if "$(" in gdscript or "$expected" in gdscript:
            raise SystemExit("unexpanded matrix GDScript placeholder remains")
        write(project / "main.gd", gdscript)
        write(
            project / "main.tscn",
            """[gd_scene load_steps=2 format=3]

[ext_resource path="res://main.gd" type="Script" id="1"]

[node name="EditionMatrixSmoke" type="Node3D"]
script = ExtResource("1")
""",
        )
        write(project / ".godot/.gdignore", "")
        write(project / ".godot/extension_list.cfg", "res://gdspatial.gdextension\n")

        runtime_executable = row["executable"]
        runtime_working_directory = project
        runtime_pack = None
        export_evidence = None
        if row["target"] != "editor":
            write(
                project / "export_presets.cfg",
                """[preset.0]

name="GDSpatial Matrix"
platform="Linux"
runnable=true
dedicated_server=false
advanced_options=false
custom_features=""
export_filter="all_resources"
include_filter=""
exclude_filter=""
export_path="build/gdspatial-matrix.x86_64"
patches=PackedStringArray()
encryption_include_filters=""
encryption_exclude_filters=""
seed=0
encrypt_pck=false
encrypt_directory=false
script_export_mode=2

[preset.0.options]

custom_template/debug=""
custom_template/release=""
binary_format/architecture="x86_64"
binary_format/embed_pck=false
texture_format/s3tc_bptc=true
texture_format/etc2_astc=false
""",
            )
            runtime_working_directory = output_root / "_runtime" / row_id / edition
            if runtime_working_directory.exists():
                shutil.rmtree(runtime_working_directory)
            runtime_working_directory.mkdir(parents=True)
            runtime_executable = runtime_working_directory / row["executable"].name
            shutil.copy2(row["executable"], runtime_executable)
            runtime_executable.chmod(runtime_executable.stat().st_mode | 0o111)
            runtime_pack = runtime_working_directory / (
                row["executable"].name + ".pck"
            )
            shutil.copytree(bin_directory, runtime_working_directory / "bin")
            export_stdout = project / "export.stdout.log"
            export_stderr = project / "export.stderr.log"
            export_duration_ms, _ = run_checked(
                [
                    str(all_rows["linux_x86_64_editor_release"]["executable"]),
                    "--headless",
                    "--path",
                    str(project),
                    "--export-pack",
                    "GDSpatial Matrix",
                    str(runtime_pack),
                ],
                project,
                export_stdout,
                export_stderr,
            )
            if not runtime_pack.is_file():
                raise SystemExit(f"export did not produce PCK: {runtime_pack}")
            export_evidence = {
                "duration_ms": export_duration_ms,
                "pack_sha256": sha256(runtime_pack),
                "pack_bytes": runtime_pack.stat().st_size,
                "stdout_sha256": sha256(export_stdout),
                "stderr_sha256": sha256(export_stderr),
            }

        for cycle in range(1, cycles + 1):
            result_path = runtime_working_directory / "matrix-result.json"
            result_path.unlink(missing_ok=True)
            stdout_path = project / f"cycle-{cycle}.stdout.log"
            stderr_path = project / f"cycle-{cycle}.stderr.log"
            godot_log_path = project / f"cycle-{cycle}.godot.log"
            godot_log_path.unlink(missing_ok=True)
            command = [
                str(runtime_executable),
                "--display-driver",
                display_driver,
                "--audio-driver",
                "Dummy",
                "--rendering-driver",
                "vulkan",
                "--rendering-method",
                "forward_plus",
                "--gpu-validation",
                "--quit-after",
                "1200",
                "--log-file",
                str(godot_log_path),
            ]
            started = time.monotonic()
            process = subprocess.Popen(
                command,
                cwd=runtime_working_directory,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                errors="replace",
                env={**os.environ, "GODOT_SILENCE_ROOT_WARNING": "1"},
            )
            peak_rss = 0
            peak_private = 0
            result_observed_ms = None
            while process.poll() is None:
                rss, private = process_memory(process.pid)
                peak_rss = max(peak_rss, rss)
                peak_private = max(peak_private, private)
                elapsed_ms = int((time.monotonic() - started) * 1000)
                if result_observed_ms is None and result_path.is_file():
                    result_observed_ms = elapsed_ms
                if elapsed_ms >= timeout_seconds * 1000:
                    process.kill()
                    process.wait()
                    raise SystemExit(f"timed out: {row_id}/{edition}/cycle-{cycle}")
                time.sleep(0.025)
            stdout, stderr = process.communicate()
            duration_ms = int((time.monotonic() - started) * 1000)
            if result_observed_ms is None and result_path.is_file():
                result_observed_ms = duration_ms
            write(stdout_path, stdout)
            write(stderr_path, stderr)
            godot_log = (
                godot_log_path.read_text(encoding="utf-8", errors="replace")
                if godot_log_path.is_file()
                else ""
            )
            combined = stdout + "\n" + stderr + "\n" + godot_log
            fatal_diagnostics = len(fatal_pattern.findall(combined))
            payload = (
                json.loads(result_path.read_text(encoding="utf-8"))
                if result_path.is_file()
                else None
            )
            static_available = bool(
                payload and payload.get("static_memory_measurement_available")
            )
            if row["static_memory_tracking_expected"]:
                static_memory_passed = bool(
                    static_available
                    and int(payload["baseline_static_memory_usage_bytes"]) > 0
                    and int(payload["static_memory_peak_usage_bytes"]) > 0
                )
            else:
                static_memory_passed = bool(
                    payload
                    and (
                        (
                            static_available
                            and int(payload["static_memory_peak_usage_bytes"]) > 0
                        )
                        or (
                            not static_available
                            and int(payload["baseline_static_memory_usage_bytes"]) == 0
                            and int(payload["static_memory_usage_bytes"]) == 0
                            and int(payload["static_memory_peak_usage_bytes"]) == 0
                        )
                    )
                )
            metrics_passed = bool(
                payload
                and static_memory_passed
                and peak_rss > 0
                and peak_private > 0
                and int(payload["test_duration_ms"]) >= 0
                and int(payload["registered_extension_type_count"]) == 8
                and int(payload["registered_public_extension_type_count"]) == 7
                and int(payload["registered_internal_extension_type_count"]) == 1
                and int(payload["registered_extension_singleton_count"]) == 0
                and payload["scene_binding_round_trip"] is True
            )
            marker = (
                f"[gdspatial-edition-matrix] PASS row={row_id} edition={edition}"
            )
            passed = bool(
                process.returncode == 0
                and fatal_diagnostics == 0
                and payload
                and payload.get("ok") is True
                and metrics_passed
                and marker in combined
            )
            test_duration_ms = int(payload["test_duration_ms"]) if payload else 0
            active = payload.get("contract_snapshot", {}) if payload else {}
            extension = (
                bin_directory
                / f"gdspatial_{edition}.{row['binary_tag']}.so"
            )
            record = {
                "row": row_id,
                "edition": edition,
                "cycle": cycle,
                "result": "PASS" if passed else "FAIL",
                "exit_code": process.returncode,
                "duration_ms": duration_ms,
                "startup_duration_ms": (
                    max(0, result_observed_ms - test_duration_ms)
                    if result_observed_ms is not None
                    else -1
                ),
                "test_duration_ms": test_duration_ms,
                "shutdown_duration_ms": (
                    max(0, duration_ms - result_observed_ms)
                    if result_observed_ms is not None
                    else -1
                ),
                "baseline_static_memory_usage_bytes": (
                    int(payload["baseline_static_memory_usage_bytes"])
                    if payload
                    else -1
                ),
                "final_static_memory_usage_bytes": (
                    int(payload["static_memory_usage_bytes"]) if payload else -1
                ),
                "static_memory_peak_usage_bytes": (
                    int(payload["static_memory_peak_usage_bytes"]) if payload else -1
                ),
                "static_memory_measurement_available": static_available,
                "static_memory_tracking_expected": row[
                    "static_memory_tracking_expected"
                ],
                "peak_process_working_set_bytes": peak_rss,
                "peak_process_private_memory_bytes": peak_private,
                "registered_extension_types": (
                    payload["registered_extension_types"] if payload else []
                ),
                "registered_extension_type_count": (
                    int(payload["registered_extension_type_count"]) if payload else 0
                ),
                "registered_public_extension_type_count": (
                    int(payload["registered_public_extension_type_count"])
                    if payload
                    else 0
                ),
                "registered_internal_extension_type_count": (
                    int(payload["registered_internal_extension_type_count"])
                    if payload
                    else 0
                ),
                "registered_extension_singleton_count": (
                    int(payload["registered_extension_singleton_count"])
                    if payload
                    else 0
                ),
                "classdb_total_count": (
                    int(payload["classdb_total_count"]) if payload else 0
                ),
                "engine_singleton_total_count": (
                    int(payload["engine_singleton_total_count"]) if payload else 0
                ),
                "fatal_diagnostics": fatal_diagnostics,
                "class_registration": bool(
                    payload and payload.get("class_registration")
                ),
                "restart_only_policy": bool(
                    payload and payload.get("restart_only_policy")
                ),
                "compositor_callbacks": (
                    int(payload["compositor_callbacks"]) if payload else 0
                ),
                "rendering_device_available": bool(
                    payload and payload.get("rendering_device_available")
                ),
                "render_thread_confirmed": bool(
                    payload and payload.get("render_thread_confirmed")
                ),
                "storage_buffer_round_trip": bool(
                    payload and payload.get("storage_buffer_round_trip")
                ),
                "scene_binding_round_trip": bool(
                    payload and payload.get("scene_binding_round_trip")
                ),
                "active_worker": int(active.get("active_worker", -1)),
                "active_main": int(active.get("active_main", -1)),
                "active_render": int(active.get("active_render", -1)),
                "active_rendering_device_resources": int(
                    active.get("active_rendering_device_resources", -1)
                ),
                "host_sha256": host_evidence[row_id]["sha256"],
                "runtime_executable": str(runtime_executable),
                "export": export_evidence,
                "extension_path": str(extension),
                "extension_sha256": sha256(extension),
                "stdout_sha256": sha256(stdout_path),
                "stderr_sha256": sha256(stderr_path),
                "godot_log_sha256": (
                    sha256(godot_log_path) if godot_log_path.is_file() else None
                ),
            }
            results.append(record)
            if not passed:
                print(combined[-16000:], file=sys.stderr)
                write(
                    output_root / "summary.partial.json",
                    json.dumps(
                        {
                            "schema_version": "gdspatial-linux-edition-matrix-v1",
                            "result": "FAIL",
                            "runs": results,
                        },
                        indent=2,
                    )
                    + "\n",
                )
                raise SystemExit(f"failed: {row_id}/{edition}/cycle-{cycle}")
            print(
                f"[gdspatial-linux-matrix] PASS {row_id}/{edition}/cycle-{cycle}",
                flush=True,
            )

device_lines = []
for path in output_root.glob("**/cycle-*.godot.log"):
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        if "Using " in line and ("Device #" in line or "llvmpipe" in line):
            device_lines.append(line.strip())

summary = {
    "schema_version": "gdspatial-linux-edition-matrix-v1",
    "result": "PASS",
    "fresh_process_count": len(results),
    "cycles_per_combination": cycles,
    "selected_rows": selected_rows,
    "selected_editions": selected_editions,
    "display_driver": display_driver,
    "renderer": "Forward+ Vulkan RD",
    "gpu_validation": True,
    "hosts": host_evidence,
    "device_observations": sorted(set(device_lines)),
    "runs": results,
}
write(output_root / "summary.json", json.dumps(summary, indent=2) + "\n")
print(f"[gdspatial-linux-matrix] PASS: {len(results)} fresh process(es)")
print(f"[gdspatial-linux-matrix] Summary: {output_root / 'summary.json'}")
PY
