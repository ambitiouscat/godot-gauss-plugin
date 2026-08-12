#!/usr/bin/env python3
"""Print the measured Task 5.7 boundary as one Godot user argument per line."""

from __future__ import annotations

import json
from pathlib import Path
import sys


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: extract_dg5b_budget_args.py SCENARIO_REPORT", file=sys.stderr)
        return 2
    report = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8-sig"))
    if report.get("decision") != "PASS":
        return 1
    measured = (report.get("payload") or {}).get("measured") or {}
    fields = (
        ("peak", "required_device_peak"),
        ("reserve", "required_transition_reserve"),
        ("resident", "pool_resident_bytes"),
        ("staging", "pool_staging_bytes"),
        ("quarantine", "pool_quarantined_bytes"),
        ("workspace", "pool_workspace_bytes"),
    )
    for option, field in fields:
        value = measured.get(field)
        if not isinstance(value, int) or value <= 0:
            return 1
        print(f"--{option}={value}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
