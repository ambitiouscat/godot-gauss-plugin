#!/usr/bin/env bash

set -Eeuo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd -- "${script_dir}/../../.." && pwd)"
workspace_root="$(cd -- "${repo_root}/.." && pwd)"

godot="${GDSPATIAL_GODOT_LINUX_EDITOR:-${workspace_root}/godot_work/bin/godot.linuxbsd.editor.x86_64}"
extension="${GDSPATIAL_MESH_LINUX_EXTENSION:-${workspace_root}/g/build/l-native-editor-complete/gdspatial_complete.so}"
output="${GDSPATIAL_MESH_LINUX_OUTPUT:-${repo_root}/tests/.artifacts/mesh-runtime-matrix-linux}"
churn=100

usage() {
    cat <<'EOF'
Usage: run_linux_matrix.sh [options]

Runs the GLB/B3DM Mesh runtime matrix on Linux/WSLg.

Options:
  --godot PATH       Godot Linux editor executable
  --extension PATH   Complete Edition editor-target shared library
  --output PATH      Persistent logs and machine-readable summary
  --churn COUNT      Load/render/unload cycles per container (default: 100)
EOF
}

while (($# > 0)); do
    case "$1" in
        --godot)
            godot="$2"
            shift 2
            ;;
        --extension)
            extension="$2"
            shift 2
            ;;
        --output)
            output="$2"
            shift 2
            ;;
        --churn)
            churn="$2"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            printf '[gdspatial-mesh-linux] ERROR: unknown argument: %s\n' "$1" >&2
            exit 1
            ;;
    esac
done

[[ "$churn" =~ ^[1-9][0-9]*$ ]] || {
    printf '[gdspatial-mesh-linux] ERROR: --churn must be positive\n' >&2
    exit 1
}
[[ -n "${DISPLAY:-}" || -n "${WAYLAND_DISPLAY:-}" ]] || {
    printf '[gdspatial-mesh-linux] ERROR: DISPLAY/WAYLAND_DISPLAY is unset\n' >&2
    exit 1
}

exec python3 "${script_dir}/run_linux_matrix.py" \
    --repository-root "$repo_root" \
    --godot "$godot" \
    --extension "$extension" \
    --output "$output" \
    --churn "$churn"
