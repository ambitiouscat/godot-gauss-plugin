#!/usr/bin/env python3
"""Assemble and gate the per-target DG-5B scenario suite."""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import sys


REQUIRED_SCENARIOS = (
    "projection_8k",
    "projection_ultrawide",
    "concurrent_two_world_two_view",
    "multiview",
    "delayed_completion",
    "fragmentation",
    "budget_measure",
    "budget_exact",
    "budget_total_minus_one",
    "budget_reserve_minus_one",
    "device_rebuild",
    "device_stable_unsupported",
)

REQUIRED_FIXTURE_CLASSES = (
    "8k_and_ultrawide",
    "two_world_two_view",
    "delayed_completion",
    "fragmentation",
    "one_byte_budget_boundaries",
    "device_loss_or_stable_unsupported",
)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def load(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8-sig"))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--family", required=True)
    parser.add_argument("--target", required=True)
    parser.add_argument("--edition", required=True)
    parser.add_argument("--fixture-validation", required=True, type=Path)
    parser.add_argument("--scenario-report", action="append", type=Path, default=[])
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()

    reasons: list[str] = []
    fixture = load(args.fixture_validation)
    if fixture.get("result") != "PASS":
        reasons.append("local Page A/39-tile fixture validation did not pass")

    scenarios: dict[str, dict] = {}
    for path in args.scenario_report:
        record = load(path)
        identity = str(record.get("scenario", ""))
        if not identity:
            reasons.append(f"scenario report has no identity: {path}")
            continue
        if identity in scenarios:
            reasons.append(f"duplicate scenario report: {identity}")
            continue
        scenarios[identity] = record
        if record.get("decision") != "PASS":
            reasons.append(f"scenario failed: {identity}")

    for identity in REQUIRED_SCENARIOS:
        if identity not in scenarios:
            reasons.append(f"required scenario is missing: {identity}")
    covered = {
        fixture_class
        for record in scenarios.values()
        for fixture_class in record.get("fixture_classes", [])
    }
    for fixture_class in REQUIRED_FIXTURE_CLASSES:
        if fixture_class not in covered:
            reasons.append(f"fixture class is not covered: {fixture_class}")

    result = {
        "schema_version": "gdspatial-dg5b-target-scenario-suite-v1",
        "family": args.family,
        "target": args.target,
        "edition": args.edition,
        "decision": "PASS" if not reasons else "FAIL",
        "failure_reasons": reasons,
        "local_fixture_validation": {
            "result": fixture.get("result"),
            "baseline_sha256": fixture.get("baseline_sha256"),
            "fixture_identity_sha256": fixture.get("fixture_identity_sha256"),
            "tileset_sha256": (fixture.get("tileset") or {}).get("sha256"),
            "content_files": (fixture.get("totals") or {}).get("content_files"),
            "source_bytes": (fixture.get("totals") or {}).get("source_bytes"),
            "point_count": (fixture.get("totals") or {}).get("point_count"),
            "page_a": fixture.get("page_a_binding"),
            "streaming_or_normalization_claim": fixture.get(
                "streaming_or_normalization_claim"
            ),
            "report_path": args.fixture_validation.name,
            "report_bytes": args.fixture_validation.stat().st_size,
            "report_sha256": sha256(args.fixture_validation),
        },
        "covered_fixture_classes": sorted(covered),
        "required_scenarios": list(REQUIRED_SCENARIOS),
        "scenarios": scenarios,
    }
    args.output.write_text(
        json.dumps(result, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    return 0 if not reasons else 1


if __name__ == "__main__":
    raise SystemExit(main())
