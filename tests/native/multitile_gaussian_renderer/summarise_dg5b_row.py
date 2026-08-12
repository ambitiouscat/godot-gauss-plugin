#!/usr/bin/env python3
"""Turn one DG-5B matrix row's output into a machine-readable report.

The acceptance rules here are deliberately identical to the ones in
`run_dg5b_matrix.ps1`. If the two families judged rows differently their
reports would not be comparable. The final Required packet contains both
Editions, so these family rows contribute to one twelve-row matrix.

Exit code 0 means the row passed.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import pathlib
import re
import sys

MARKER = re.compile(
    r"^\[gdspatial-gaussian-stress\] PASS (\{.*\})\s*$", re.MULTILINE
)
VULKAN_BANNER = re.compile(r"Vulkan [0-9]")
VALIDATION_ERROR = re.compile(r"(?m)^ERROR:.*VALIDATION")
SCRIPT_OR_ENGINE_ERROR = re.compile(
    r"(?m)^(?:SCRIPT )?ERROR:(?! Vulkan Debug Report:)"
)


def sha256(path: pathlib.Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--family", required=True)
    parser.add_argument("--target", required=True)
    parser.add_argument("--godot-tag", required=True)
    parser.add_argument("--edition", default="complete")
    parser.add_argument("--exit-code", type=int, required=True)
    parser.add_argument("--elapsed", type=float, required=True)
    parser.add_argument("--requested", type=int, required=True)
    parser.add_argument("--stdout", type=pathlib.Path, required=True)
    parser.add_argument("--stderr", type=pathlib.Path, required=True)
    parser.add_argument("--extension", type=pathlib.Path, required=True)
    parser.add_argument("--addon-tree-sha", required=True)
    parser.add_argument("--scenario-suite", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()

    combined = ""
    for stream in (args.stdout, args.stderr):
        if stream.exists():
            combined += stream.read_text(encoding="utf-8", errors="replace")

    reasons: list[str] = []
    report = None
    scenario_suite = json.loads(
        args.scenario_suite.read_text(encoding="utf-8-sig")
    )
    if scenario_suite.get("decision") != "PASS":
        reasons.append("per-target scenario suite did not pass")

    if args.exit_code != 0:
        reasons.append(f"exit code {args.exit_code}")

    match = MARKER.search(combined)
    if not match:
        reasons.append("no PASS marker")
    else:
        report = json.loads(match.group(1))
        if int(report.get("stale_ready_events", -1)) != 0:
            reasons.append("stale ready events")
        if int(report.get("early_offset_reuse", -1)) != 0:
            reasons.append("early offset reuse")
        if int(report.get("fragmentation_threshold_breaches", -1)) != 0:
            reasons.append("fragmentation breaches")
        if int(report.get("budget_rejections", -1)) != 0:
            reasons.append("budget rejections")
        if int(report.get("fragmented_rejections", -1)) != 0:
            reasons.append("fragmentation rejections")
        if int(report.get("cap_exceedances", -1)) != 0:
            reasons.append("configured cap exceedances")
        if report.get("live_page_count_monotonic_after_warmup"):
            reasons.append("live page count grew monotonically")
        if report.get("live_rid_count_monotonic_after_warmup"):
            reasons.append("live RID count grew monotonically")
        if int(
            report.get("one_byte_reconciliation", {}).get("failures", -1)
        ) != 0:
            reasons.append("reconciliation failures")
        if not report.get("terminal", {}).get("terminal_zero"):
            reasons.append("terminal not zero")
        if report.get("delayed_completions_configured") is not True:
            reasons.append("delayed completions were not configured")
        if int(report.get("retirement_delay_frames", 0)) <= 0:
            reasons.append("retirement completion delay was not positive")
        if int(report.get("teardown_transition_drain_steps", 0)) <= 0:
            reasons.append("post-switch teardown drain was not exercised")
        delayed_proof_observed = report.get(
            "delayed_retirement_proof_observed",
            report.get("teardown_held_proof_observed"),
        )
        if delayed_proof_observed is not True:
            reasons.append("delayed retirement proof was not observed")

        fixtures = report.get("fixtures")
        if not isinstance(fixtures, list):
            reasons.append("stress report fixture list is missing")
        else:
            generated = [
                item
                for item in fixtures
                if isinstance(item, dict)
                and item.get("kind") == "generated_small"
            ]
            page_a = [
                item
                for item in fixtures
                if isinstance(item, dict)
                and item.get("kind") == "local_page_a"
            ]
            expected_page_a = (
                scenario_suite.get("local_fixture_validation", {})
                .get("page_a", {})
            )
            if not generated:
                reasons.append("generated-small stress fixture is missing")
            if len(page_a) != 1:
                reasons.append("digest-bound Page A stress fixture is missing")
            elif (
                page_a[0].get("sha256") != expected_page_a.get("sha256")
                or page_a[0].get("bytes") != expected_page_a.get("bytes")
                or page_a[0].get("point_count")
                != expected_page_a.get("point_count")
            ):
                reasons.append("Page A stress fixture differs from local validation")

        # A row that never obtained a real Vulkan device is not evidence for a
        # vulkan_forward_plus profile, however clean its counters look.
        target = report.get("target", {})
        if not str(target.get("gpu_adapter", "")).strip():
            reasons.append("no GPU adapter reported (dummy rendering driver?)")
        if not str(target.get("gpu_api_version", "")).strip():
            reasons.append("no GPU API version reported")
        if str(target.get("rendering_method", "")) != "forward_plus":
            reasons.append(
                "rendering method was "
                f"{target.get('rendering_method', '')!r}, not forward_plus"
            )
        composition = report.get("edition_composition") or {}
        if composition.get("edition") != args.edition:
            reasons.append("runtime Edition composition differs from requested Edition")
        if composition.get("has_gaussian") is not True:
            reasons.append("runtime Edition has no Gaussian feature")
        expected_mesh = args.edition == "complete"
        if composition.get("has_mesh_3d_tiles") is not expected_mesh:
            reasons.append("runtime Edition Mesh feature set is incorrect")
        if composition.get("bootstrap_running") is not True:
            reasons.append("runtime Edition bootstrap is not running")
        if int(composition.get("cesium_process_owner_count", -1)) != 1:
            reasons.append("runtime Edition does not have exactly one Cesium owner")
        gaussian_singleton = report.get("gaussian_runtime_singleton") or {}
        if (
            gaussian_singleton.get("name") != "GDSpatialGaussianRuntimeInternal"
            or gaussian_singleton.get("present") is not True
        ):
            reasons.append("runtime Edition has no Gaussian arena singleton")
        if float(report.get("elapsed_seconds", -1.0)) + 0.001 < args.requested:
            reasons.append("actual trace was shorter than requested")

    # Kept deliberately identical to the PowerShell runner: if the two families
    # judged validation differently the six-row matrix would be six
    # measurements rather than one.
    #
    # The layer must be proved active, not merely requested. Godot proceeds
    # silently when it is absent, so --gpu-validation on a machine without the
    # layer is a no-op that still reports zero diagnostics.
    if "Khronos Validation Layer Active" not in combined:
        reasons.append("Khronos validation layer did not load")
    # "Vulkan Debug Report:" is the legacy debug_report channel carrying
    # ordinary loader chatter, not a diagnostic. Failing on it is why
    # validation could never be enabled here in the first place.
    if "VUID-" in combined:
        reasons.append("vulkan validation violation (VUID)")
    if VALIDATION_ERROR.search(combined):
        reasons.append("vulkan validation error")
    if SCRIPT_OR_ENGINE_ERROR.search(combined):
        reasons.append("Godot script/engine error")
    if "GDSPATIAL_GAUSSIAN_RUNTIME_LIVE" in combined:
        reasons.append("runtime still live at exit")
    if not VULKAN_BANNER.search(combined):
        reasons.append("no Vulkan device banner in output")

    row = {
        "schema": "gdspatial-gaussian-dg5b-matrix-row-v1",
        "family": args.family,
        "target": args.target,
        "godot_tag": args.godot_tag,
        "edition": args.edition,
        "driver_profile": "vulkan_forward_plus",
        "decision": "PASS" if not reasons else "FAIL",
        "failure_reasons": reasons,
        "exit_code": args.exit_code,
        "wall_clock_secs": round(args.elapsed, 1),
        "requested_secs": args.requested,
        "actual_trace_secs": (
            (report or {}).get("elapsed_seconds")
        ),
        "extension_sha256": sha256(args.extension),
        "addon_tree_sha256": args.addon_tree_sha,
        "validation_layer": {
            "required": "VK_LAYER_KHRONOS_validation",
            "active": "Khronos Validation Layer Active" in combined,
            "violation_count": (
                combined.count("VUID-")
                + len(VALIDATION_ERROR.findall(combined))
            ),
        },
        "raw_trace": {
            "stdout": {
                "path": args.stdout.name,
                "bytes": args.stdout.stat().st_size,
                "sha256": sha256(args.stdout),
            },
            "stderr": {
                "path": args.stderr.name,
                "bytes": args.stderr.stat().st_size,
                "sha256": sha256(args.stderr),
            },
        },
        "scenario_suite_sha256": sha256(args.scenario_suite),
        "scenario_suite_artifact": {
            "path": args.scenario_suite.name,
            "bytes": args.scenario_suite.stat().st_size,
            "sha256": sha256(args.scenario_suite),
        },
        "scenario_suite": scenario_suite,
        "report": report,
    }
    args.output.write_text(
        json.dumps(row, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )
    return 0 if not reasons else 1


if __name__ == "__main__":
    sys.exit(main())
