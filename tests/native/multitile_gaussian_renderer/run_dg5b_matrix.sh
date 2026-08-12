#!/usr/bin/env bash
# DG-5B acceptance matrix, Linux family.
#
# Runs the fixed camera/view stress trace on every Linux row of the DG-2B
# Required matrix - editor, template_debug and template_release - and writes one
# machine-readable per-target report per row.
#
# The contract classifies this family as correctness-only: its device is
# llvmpipe and performance_claim is false. Timings are still recorded, but a
# Linux row is not evidence for performance.
#
# Every row runs the same dispatcher scene selected with --probe, so the three
# rows execute identically and their reports are comparable with the Windows
# family. --headless is deliberately never used: it selects the headless
# display server, which brings up no Vulkan device at all, and a row that never
# obtained one is not evidence for a vulkan_forward_plus profile however clean
# its counters look.
#
# A failing row does not abort the matrix; it is recorded with decision FAIL and
# the run continues, because a partial matrix is worse evidence than a complete
# one with failures marked.
set -o pipefail

GODOT_BIN_ROOT=""
EDITION_ROOT=""
FIXTURE_ROOT=""
DURATION_SECONDS=1800
OUTPUT_ROOT=""
# The Required matrix contract lists both gaussian and complete under
# required_editions. The rows are identical; only the artifact differs.
EDITION="complete"

while [ $# -gt 0 ]; do
  case "$1" in
    --godot-bin-root) GODOT_BIN_ROOT="$2"; shift 2 ;;
    --edition-root) EDITION_ROOT="$2"; shift 2 ;;
    --fixture-root) FIXTURE_ROOT="$2"; shift 2 ;;
    --duration-seconds) DURATION_SECONDS="$2"; shift 2 ;;
    --edition) EDITION="$2"; shift 2 ;;
    --output-root) OUTPUT_ROOT="$2"; shift 2 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

case "$EDITION" in
  complete|gaussian) ;;
  *) echo "unsupported --edition: $EDITION" >&2; exit 2 ;;
esac
LIBRARY_NAME="gdspatial_${EDITION}.so"

if [ -z "$GODOT_BIN_ROOT" ] || [ -z "$EDITION_ROOT" ] || [ -z "$FIXTURE_ROOT" ]; then
  echo "usage: run_dg5b_matrix.sh --godot-bin-root DIR --edition-root FILE --fixture-root DIR" >&2
  exit 2
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../../.." && pwd)"
# Editions must not overwrite each other's rows, or the packet would report
# whichever ran last as if it covered both.
[ -n "$OUTPUT_ROOT" ] || OUTPUT_ROOT="$REPO_ROOT/tests/.artifacts/dg5b-matrix/linux-$EDITION"
TEMPLATE_PROJECT="$REPO_ROOT/tests/native/gaussian_runtime_smoke/project"
ADDONS_SOURCE="$REPO_ROOT/addons"

EDITOR_BIN="$GODOT_BIN_ROOT/godot.linuxbsd.editor.x86_64"
TEMPLATE_DEBUG_BIN="$GODOT_BIN_ROOT/godot.linuxbsd.template_debug.x86_64"
TEMPLATE_RELEASE_BIN="$GODOT_BIN_ROOT/godot.linuxbsd.template_release.x86_64"
for required in "$EDITOR_BIN" "$TEMPLATE_DEBUG_BIN" "$TEMPLATE_RELEASE_BIN"; do
  if [ ! -x "$required" ]; then
    echo "Required Godot binary missing: $required" >&2
    exit 1
  fi
done
if [ ! -f "$EDITION_ROOT" ]; then
  echo "Edition artifact missing: $EDITION_ROOT" >&2
  exit 1
fi
PAGE_A_SOURCE="$FIXTURE_ROOT/14_13479_4529.ply"
if [ ! -f "$PAGE_A_SOURCE" ]; then
  echo "Controlled Page A missing: $PAGE_A_SOURCE" >&2
  exit 1
fi

echo "[dg5b-matrix] repo      = $REPO_ROOT"
echo "[dg5b-matrix] godot bin = $GODOT_BIN_ROOT"
echo "[dg5b-matrix] edition   = $EDITION_ROOT"
echo "[dg5b-matrix] duration  = ${DURATION_SECONDS}s per row"
echo "[dg5b-matrix] output    = $OUTPUT_ROOT"

RUN_PROJECT="$OUTPUT_ROOT/project"
EXPORT_ROOT="$OUTPUT_ROOT/export"
rm -rf "$OUTPUT_ROOT"
mkdir -p "$RUN_PROJECT" "$EXPORT_ROOT"

FIXTURE_VALIDATION="$OUTPUT_ROOT/local-fixture-validation.json"
python3 "$SCRIPT_DIR/validate_local_fixtures.py" \
  --fixture-root "$FIXTURE_ROOT" \
  --output "$FIXTURE_VALIDATION"
if [ $? -ne 0 ]; then
  echo "DG-5B local Page A/39-tile fixture validation failed" >&2
  exit 1
fi

cp -r "$TEMPLATE_PROJECT"/. "$RUN_PROJECT"/
mkdir -p "$RUN_PROJECT/addons"
cp -r "$ADDONS_SOURCE"/. "$RUN_PROJECT/addons"/
cp "$EDITION_ROOT" "$RUN_PROJECT/$LIBRARY_NAME"
mkdir -p "$RUN_PROJECT/dg5b-fixtures"
cp "$PAGE_A_SOURCE" "$RUN_PROJECT/dg5b-fixtures/page_a.ply"
cp "$FIXTURE_ROOT/tileSet.json" "$RUN_PROJECT/dg5b-fixtures/tileSet.json"
cp "$SCRIPT_DIR/fixtures/local-ldg-39-manifest.json" \
  "$RUN_PROJECT/dg5b-fixtures/local-ldg-39-manifest.json"
ADDON_TREE_SHA="$(
  python3 "$SCRIPT_DIR/fingerprint_addon_tree.py" \
    --root "$RUN_PROJECT/addons"
)"
if ! printf '%s' "$ADDON_TREE_SHA" | grep -Eq '^[0-9a-f]{64}$'; then
  echo "DG-5B addon source fingerprint failed" >&2
  exit 1
fi

# The exported product runs its main scene, so the dispatcher must be it.
sed -i 's|run/main_scene="[^"]*"|run/main_scene="res://matrix_main.tscn"|' \
  "$RUN_PROJECT/project.godot"

# The Linux library entry has to exist or the extension never loads. The
# heredoc is unquoted so the Edition under test names the library; there is
# nothing else in it for the shell to expand.
cat > "$RUN_PROJECT/gdspatial.gdextension" <<GDEXT
[configuration]

entry_symbol = "gdspatial_library_init"
compatibility_minimum = "4.3"
reloadable = false

[libraries]

windows.release.x86_64 = "res://gdspatial_${EDITION}.dll"
windows.debug.x86_64 = "res://gdspatial_${EDITION}.dll"
linux.release.x86_64 = "res://${LIBRARY_NAME}"
linux.debug.x86_64 = "res://${LIBRARY_NAME}"
linux.editor.x86_64 = "res://${LIBRARY_NAME}"
GDEXT

# A preset needs the full Godot 4 key set: omitting include_filter or
# exclude_filter aborts the export *after* packing, which reads as success
# until the artifact turns out to be missing.
write_preset() {
  local index="$1" name="$2" export_path="$3"
  cat <<PRESET
[preset.$index]

name="$name"
platform="Linux"
runnable=true
advanced_options=false
dedicated_server=false
custom_features=""
export_filter="all_resources"
include_filter="dg5b-fixtures/*.ply,dg5b-fixtures/*.json"
exclude_filter=""
export_path="$export_path"
encryption_include_filters=""
encryption_exclude_filters=""
seed=0
encrypt_pck=false
encrypt_directory=false
script_export_mode=2

[preset.$index.options]

custom_template/debug="$TEMPLATE_DEBUG_BIN"
custom_template/release="$TEMPLATE_RELEASE_BIN"
debug/export_console_wrapper=0
binary_format/embed_pck=true
texture_format/s3tc_bptc=true
texture_format/etc2_astc=false
binary_format/architecture="x86_64"

PRESET
}

{
  write_preset 0 MatrixDebug "../export/template_debug/dg5b_debug"
  write_preset 1 MatrixRelease "../export/template_release/dg5b_release"
} > "$RUN_PROJECT/export_presets.cfg"

echo "[dg5b-matrix] importing project"
"$EDITOR_BIN" --headless --path "$RUN_PROJECT" --import \
  >"$OUTPUT_ROOT/import-output.log" 2>"$OUTPUT_ROOT/import-error.log"
if [ $? -ne 0 ]; then
  echo "Project import failed" >&2
  exit 1
fi

for target in template_debug template_release; do
  mkdir -p "$EXPORT_ROOT/$target"
  if [ "$target" = "template_debug" ]; then
    preset=MatrixDebug; flag=--export-debug; out="../export/template_debug/dg5b_debug"
  else
    preset=MatrixRelease; flag=--export-release; out="../export/template_release/dg5b_release"
  fi
  echo "[dg5b-matrix] exporting $target"
  "$EDITOR_BIN" --headless --path "$RUN_PROJECT" "$flag" "$preset" "$out" \
    >"$OUTPUT_ROOT/export-$target-output.log" \
    2>"$OUTPUT_ROOT/export-$target-error.log"
  if [ $? -ne 0 ]; then
    echo "Export for $target failed" >&2
    exit 1
  fi
  cp "$EDITION_ROOT" "$EXPORT_ROOT/$target/$LIBRARY_NAME"
done

run_scenario() {
  local scenario="$1" fixture_class="$2" probe="$3" marker="$4"
  shift 4
  local stdout="$OUTPUT_ROOT/scenario-$target-$scenario-output.log"
  local stderr="$OUTPUT_ROOT/scenario-$target-$scenario-error.log"
  local report="$OUTPUT_ROOT/scenario-$target-$scenario.json"
  echo "[dg5b-matrix] scenario $target/$scenario"
  if [ "$target" = "editor" ]; then
    "$EDITOR_BIN" --path "$RUN_PROJECT" \
      --audio-driver Dummy --gpu-validation --rendering-driver vulkan \
      --rendering-method forward_plus res://matrix_main.tscn \
      --quit-after 3000 -- --probe="$probe" "$@" \
      >"$stdout" 2>"$stderr"
  else
    "$ROW_EXE" --audio-driver Dummy --gpu-validation \
      --rendering-driver vulkan --rendering-method forward_plus \
      --quit-after 3000 -- --probe="$probe" "$@" \
      >"$stdout" 2>"$stderr"
  fi
  local process_exit=$?
  python3 "$SCRIPT_DIR/summarise_dg5b_scenario.py" \
    --scenario "$scenario" --fixture-class "$fixture_class" \
    --probe "$probe" --marker "$marker" --exit-code "$process_exit" \
    --stdout "$stdout" --stderr "$stderr" --output "$report"
  SCENARIO_REPORTS+=("$report")
}

PASSED=0
TOTAL=0
ROW_FILES=""

for target in editor template_debug template_release; do
  TOTAL=$((TOTAL + 1))
  case "$target" in
    editor) tag="linux.editor.x86_64" ;;
    template_debug) tag="linux.debug.x86_64" ;;
    template_release) tag="linux.release.x86_64" ;;
  esac

  if [ "$target" = "editor" ]; then
    ROW_EXE="$EDITOR_BIN"
  elif [ "$target" = "template_debug" ]; then
    ROW_EXE="$EXPORT_ROOT/$target/dg5b_debug"
  else
    ROW_EXE="$EXPORT_ROOT/$target/dg5b_release"
  fi
  chmod +x "$ROW_EXE" 2>/dev/null

  SCENARIO_REPORTS=()
  run_scenario projection_8k 8k_and_ultrawide \
    paged_projection_safety_probe \
    "[gdspatial-gaussian-paged-projection] PASS " \
    --scenario=8k --size=7680x4320 \
    --output=user://dg5b-projection-8k.json
  run_scenario projection_ultrawide 8k_and_ultrawide \
    paged_projection_safety_probe \
    "[gdspatial-gaussian-paged-projection] PASS " \
    --scenario=ultrawide --size=11520x2160 \
    --output=user://dg5b-projection-ultrawide.json
  run_scenario concurrent_two_world_two_view two_world_two_view \
    paged_concurrent_transition_probe \
    "[gdspatial-gaussian-concurrent-transition] PASS "
  run_scenario multiview two_world_two_view \
    paged_multiview_probe \
    "[gdspatial-gaussian-multiview] PASS "
  run_scenario delayed_completion delayed_completion \
    paged_replacement_delayed_probe \
    "[gdspatial-gaussian-replacement-fallback] PASS "
  run_scenario fragmentation fragmentation \
    paged_fragmentation_probe \
    "[gdspatial-gaussian-paged-fragmentation] PASS "

  run_scenario budget_measure one_byte_budget_boundaries \
    paged_budget_boundary_measure_probe \
    "[gdspatial-gaussian-budget-boundary] PASS "
  MEASURE_REPORT="$OUTPUT_ROOT/scenario-$target-budget_measure.json"
  BUDGET_ARGS=()
  while IFS= read -r budget_arg; do
    BUDGET_ARGS+=("$budget_arg")
  done < <(
    python3 "$SCRIPT_DIR/extract_dg5b_budget_args.py" "$MEASURE_REPORT"
  )
  run_scenario budget_exact one_byte_budget_boundaries \
    paged_budget_boundary_exact_probe \
    "[gdspatial-gaussian-budget-boundary] PASS " "${BUDGET_ARGS[@]}"
  run_scenario budget_total_minus_one one_byte_budget_boundaries \
    paged_budget_boundary_total_minus_probe \
    "[gdspatial-gaussian-budget-boundary] PASS " "${BUDGET_ARGS[@]}"
  run_scenario budget_reserve_minus_one one_byte_budget_boundaries \
    paged_budget_boundary_reserve_minus_probe \
    "[gdspatial-gaussian-budget-boundary] PASS " "${BUDGET_ARGS[@]}"
  run_scenario device_rebuild device_loss_or_stable_unsupported \
    paged_device_failure_rebuild_probe \
    "[gdspatial-gaussian-device-failure] PASS "
  run_scenario device_stable_unsupported \
    device_loss_or_stable_unsupported \
    paged_device_failure_fatal_probe \
    "[gdspatial-gaussian-device-failure] PASS "

  SCENARIO_SUITE="$OUTPUT_ROOT/scenario-suite-linux-$target.json"
  SUITE_ARGS=()
  for scenario_report in "${SCENARIO_REPORTS[@]}"; do
    SUITE_ARGS+=(--scenario-report "$scenario_report")
  done
  python3 "$SCRIPT_DIR/build_dg5b_scenario_suite.py" \
    --family linux_x86_64 --target "$target" --edition "$EDITION" \
    --fixture-validation "$FIXTURE_VALIDATION" \
    "${SUITE_ARGS[@]}" --output "$SCENARIO_SUITE"

  echo "[dg5b-matrix] running row $target for ${DURATION_SECONDS}s"
  STDOUT="$OUTPUT_ROOT/row-$target-output.log"
  STDERR="$OUTPUT_ROOT/row-$target-error.log"
  STARTED=$(date +%s)

  if [ "$target" = "editor" ]; then
    "$EDITOR_BIN" --path "$RUN_PROJECT" \
      --audio-driver Dummy --gpu-validation --rendering-driver vulkan \
      --rendering-method forward_plus \
      res://matrix_main.tscn \
      -- --probe=paged_stress_probe --duration="$DURATION_SECONDS" \
      --row="linux-$target" \
      --page-a=res://dg5b-fixtures/page_a.ply \
      >"$STDOUT" 2>"$STDERR"
  else
    "$ROW_EXE" --audio-driver Dummy --gpu-validation --rendering-driver vulkan \
      --rendering-method forward_plus \
      -- --probe=paged_stress_probe --duration="$DURATION_SECONDS" \
      --row="linux-$target" \
      --page-a=res://dg5b-fixtures/page_a.ply \
      >"$STDOUT" 2>"$STDERR"
  fi
  EXIT_CODE=$?
  ELAPSED=$(( $(date +%s) - STARTED ))

  ROW_JSON="$OUTPUT_ROOT/dg5b-row-linux-$target.json"
  python3 "$SCRIPT_DIR/summarise_dg5b_row.py" \
    --family linux_x86_64 --target "$target" --godot-tag "$tag" \
    --edition "$EDITION" \
    --exit-code "$EXIT_CODE" --elapsed "$ELAPSED" \
    --requested "$DURATION_SECONDS" \
    --stdout "$STDOUT" --stderr "$STDERR" \
    --extension "$EDITION_ROOT" \
    --addon-tree-sha "$ADDON_TREE_SHA" \
    --scenario-suite "$SCENARIO_SUITE" --output "$ROW_JSON"
  RC=$?
  ROW_FILES="$ROW_FILES $ROW_JSON"
  if [ $RC -eq 0 ]; then
    PASSED=$((PASSED + 1))
    echo "[dg5b-matrix] row $target -> PASS ($ROW_JSON)"
  else
    echo "[dg5b-matrix] row $target -> FAIL ($ROW_JSON)"
  fi
done

SUMMARY="$OUTPUT_ROOT/dg5b-matrix-linux.json"
python3 "$SCRIPT_DIR/summarise_dg5b_family.py" \
  --family linux_x86_64 --edition "$EDITION" --output "$SUMMARY" $ROW_FILES

echo "[gdspatial-gaussian-dg5b-matrix] linux_x86_64 $PASSED/$TOTAL summary=$SUMMARY"
if [ "$PASSED" -ne "$TOTAL" ]; then
  echo "Linux DG-5B matrix incomplete: $PASSED of $TOTAL rows passed." >&2
  exit 1
fi
