#!/usr/bin/env python3
"""Evaluate one DG-5B Vulkan scenario process and preserve its JSON evidence."""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import sys


VULKAN_BANNER = re.compile(r"Vulkan [0-9]")
VALIDATION_ERROR = re.compile(r"(?m)^ERROR:.*VALIDATION")
SCRIPT_OR_ENGINE_ERROR = re.compile(
    r"(?m)^(?:SCRIPT )?ERROR:(?! Vulkan Debug Report:)"
)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--scenario", required=True)
    parser.add_argument("--fixture-class", action="append", default=[])
    parser.add_argument("--probe", required=True)
    parser.add_argument("--marker", required=True)
    parser.add_argument("--exit-code", type=int, required=True)
    parser.add_argument("--stdout", type=Path, required=True)
    parser.add_argument("--stderr", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()

    combined = ""
    for stream in (args.stdout, args.stderr):
        if stream.exists():
            combined += stream.read_text(encoding="utf-8", errors="replace")

    reasons: list[str] = []
    if args.exit_code != 0:
        reasons.append(f"exit code {args.exit_code}")
    marker = re.compile(
        rf"^{re.escape(args.marker)}(\{{.*\}})\s*$", re.MULTILINE
    )
    match = marker.search(combined)
    payload = None
    if match is None:
        reasons.append("JSON PASS marker missing")
    else:
        try:
            payload = json.loads(match.group(1))
        except json.JSONDecodeError:
            reasons.append("JSON PASS marker payload is invalid")

    if "Khronos Validation Layer Active" not in combined:
        reasons.append("Khronos validation layer did not load")
    if not VULKAN_BANNER.search(combined):
        reasons.append("no Vulkan device banner in output")
    if "VUID-" in combined:
        reasons.append("Vulkan validation VUID")
    if VALIDATION_ERROR.search(combined):
        reasons.append("Vulkan validation error")
    if SCRIPT_OR_ENGINE_ERROR.search(combined):
        reasons.append("Godot script/engine error")
    if "GDSPATIAL_GAUSSIAN_RUNTIME_LIVE" in combined:
        reasons.append("runtime still live at exit")

    result = {
        "schema_version": "gdspatial-dg5b-target-scenario-v1",
        "scenario": args.scenario,
        "fixture_classes": args.fixture_class,
        "probe": args.probe,
        "marker": args.marker,
        "decision": "PASS" if not reasons else "FAIL",
        "failure_reasons": reasons,
        "exit_code": args.exit_code,
        "stdout": {
            "path": args.stdout.name,
            "bytes": args.stdout.stat().st_size if args.stdout.exists() else 0,
            "sha256": sha256(args.stdout) if args.stdout.exists() else "",
        },
        "stderr": {
            "path": args.stderr.name,
            "bytes": args.stderr.stat().st_size if args.stderr.exists() else 0,
            "sha256": sha256(args.stderr) if args.stderr.exists() else "",
        },
        "payload": payload,
    }
    args.output.write_text(
        json.dumps(result, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    return 0 if not reasons else 1


if __name__ == "__main__":
    raise SystemExit(main())
