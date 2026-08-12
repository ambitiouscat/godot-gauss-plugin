#!/usr/bin/env python3
"""Aggregate DG-5B matrix rows into one family summary."""

from __future__ import annotations

import argparse
import json
import pathlib
import sys


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--family", required=True)
    parser.add_argument("--edition", default="complete")
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("rows", nargs="+", type=pathlib.Path)
    args = parser.parse_args()

    rows = []
    for path in args.rows:
        if not path.exists():
            rows.append(
                {
                    "schema": "gdspatial-gaussian-dg5b-matrix-row-v1",
                    "family": args.family,
                    "decision": "FAIL",
                    "failure_reasons": [f"row report missing: {path.name}"],
                }
            )
            continue
        rows.append(json.loads(path.read_text(encoding="utf-8")))

    passed = sum(1 for row in rows if row.get("decision") == "PASS")
    summary = {
        "schema": "gdspatial-gaussian-dg5b-matrix-family-v1",
        "family": args.family,
        "edition": args.edition,
        "rows_total": len(rows),
        "rows_passed": passed,
        "family_passed": passed == len(rows) and len(rows) > 0,
        "rows": rows,
    }
    args.output.write_text(
        json.dumps(summary, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
    )
    print(
        f"[gdspatial-gaussian-dg5b-family] {args.family} "
        f"{passed}/{len(rows)}"
    )
    return 0 if summary["family_passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
