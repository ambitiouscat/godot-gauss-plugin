#!/usr/bin/env python3
"""Validate the DG-5A Section 5 transition-budget fixture."""

from __future__ import annotations

import hashlib
import json
from pathlib import Path


SCRIPT_ROOT = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_ROOT.parents[2]
FIXTURE_ROOT = SCRIPT_ROOT / "fixtures"
TRANSITION_PATH = FIXTURE_ROOT / "transition_budget_manifest.json"
TOPOLOGY_PATH = FIXTURE_ROOT / "topology_manifest.json"
SYNTHETIC_PATH = FIXTURE_ROOT / "synthetic_pages_manifest.json"
PROTOTYPE_HEADER = (
    REPO_ROOT
    / "native"
    / "include"
    / "gdspatial"
    / "experimental"
    / "gaussian_residency_prototype.h"
)


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def stage_values(
    retained: int,
    other: int,
    existing_workspace: int,
    incoming: int,
    staging: int,
    pending: int,
    incremental_workspace: int,
    alignment_and_metadata: int,
) -> dict[str, int]:
    steady = retained + other + existing_workspace
    transition = (
        incoming
        + staging
        + pending
        + incremental_workspace
        + alignment_and_metadata
    )
    return {
        "retained_active_pages": retained,
        "other_non_transition_resident_pages": other,
        "existing_per_view_workspace": existing_workspace,
        "incoming_replacement_pages": incoming,
        "upload_staging_peak": staging,
        "pending_retirement_bytes": pending,
        "incremental_per_view_transition_workspace": incremental_workspace,
        "transition_alignment_and_metadata": alignment_and_metadata,
        "steady_committed": steady,
        "transition_delta": transition,
        "required_peak": steady + transition,
        "world_bytes": retained + other + incoming + staging + pending
        + alignment_and_metadata,
        "view_bytes": existing_workspace + incremental_workspace,
    }


def main() -> None:
    transition = json.loads(TRANSITION_PATH.read_text(encoding="utf-8"))
    topology = json.loads(TOPOLOGY_PATH.read_text(encoding="utf-8"))
    synthetic = json.loads(SYNTHETIC_PATH.read_text(encoding="utf-8"))
    header = PROTOTYPE_HEADER.read_text(encoding="utf-8")

    require(
        transition["schema_version"]
        == "gdspatial-gaussian-transition-budget-v1",
        "unexpected transition-budget schema",
    )
    model = transition["accounting_model"]
    require(
        all(
            model[key]
            for key in (
                "categories_are_mutually_exclusive_per_stage",
                "configured_transition_reserve_is_a_ceiling_not_physical_bytes",
                "required_device_peak_is_maximum_stage_required_peak",
                "required_transition_reserve_is_maximum_stage_transition_delta",
                "stage_maxima_may_occur_at_different_lifecycle_points",
            )
        ),
        "accounting model invariants are incomplete",
    )

    measured = transition["measurements"]
    page_a = topology["pages"]["page_a"]
    page_b = topology["pages"]["page_b"]
    views = topology["views"]
    coverage = synthetic["coverage_oracle"]
    require(
        measured["retained_page_a_aligned_bytes"]
        == page_a["aligned_bytes"],
        "Page A bytes diverged from the topology fixture",
    )
    require(
        measured["incoming_page_b_unaligned_bytes"]
        == page_b["unaligned_bytes"]
        and measured["incoming_page_b_aligned_bytes"]
        == page_b["aligned_bytes"]
        and measured["incoming_page_b_alignment_waste_bytes"]
        == page_b["alignment_waste_bytes"],
        "Page B bytes diverged from the topology fixture",
    )
    require(
        measured["view_a_existing_workspace_bytes"]
        == views[0]["prototype_workspace_bytes"]
        and measured["view_b_existing_workspace_bytes"]
        == views[1]["prototype_workspace_bytes"],
        "existing view workspaces diverged from the topology fixture",
    )
    require(
        measured["overlap_entries_per_view"]
        == coverage["expected_overlap_entries"],
        "overlap entries diverged from the synthetic coverage oracle",
    )
    require(
        measured["incremental_workspace_bytes_per_view"]
        == measured["overlap_entries_per_view"]
        * measured["overlap_pair_bytes"]
        and measured["incremental_workspace_total_bytes"]
        == 2 * measured["incremental_workspace_bytes_per_view"],
        "incremental per-view workspace formula is inconsistent",
    )
    require(
        "kGaussianPrototypeMetadataRecordBytes = 32" in header
        and measured["transition_metadata_record_bytes"] == 32,
        "metadata record bytes diverged from the residency prototype",
    )

    retained = measured["retained_page_a_aligned_bytes"]
    incoming_unaligned = measured["incoming_page_b_unaligned_bytes"]
    incoming_aligned = measured["incoming_page_b_aligned_bytes"]
    existing_workspace = (
        measured["view_a_existing_workspace_bytes"]
        + measured["view_b_existing_workspace_bytes"]
    )
    incremental_workspace = measured[
        "incremental_workspace_total_bytes"
    ]
    metadata = measured["transition_metadata_record_bytes"]
    alignment = measured["incoming_page_b_alignment_waste_bytes"]
    staging = measured["upload_staging_peak_bytes"]
    expected = {
        "baseline": stage_values(
            retained, 0, existing_workspace, 0, 0, 0, 0, 0
        ),
        "pre_switch": stage_values(
            retained,
            0,
            existing_workspace,
            incoming_unaligned,
            staging,
            0,
            incremental_workspace,
            alignment + metadata,
        ),
        "post_switch": stage_values(
            incoming_aligned,
            0,
            existing_workspace,
            0,
            0,
            retained,
            0,
            0,
        ),
        "settled": stage_values(
            incoming_aligned,
            0,
            existing_workspace,
            0,
            0,
            0,
            0,
            0,
        ),
    }
    stages = {stage["name"]: stage for stage in transition["stages"]}
    require(set(stages) == set(expected), "stage set is incomplete")
    category_keys = (
        "retained_active_pages",
        "other_non_transition_resident_pages",
        "existing_per_view_workspace",
        "incoming_replacement_pages",
        "upload_staging_peak",
        "pending_retirement_bytes",
        "incremental_per_view_transition_workspace",
        "transition_alignment_and_metadata",
    )
    view_categories = {
        "existing_per_view_workspace",
        "incremental_per_view_transition_workspace",
    }
    for name, expected_values in expected.items():
        actual = stages[name]
        for key, value in expected_values.items():
            require(
                actual[key] == value,
                f"{name}.{key}: expected {value}, got {actual[key]}",
            )
        require(
            actual["world_bytes"] + actual["view_bytes"]
            == actual["required_peak"],
            f"{name}: owner totals do not close",
        )
        entries = actual["entries"]
        identities = [entry["identity"] for entry in entries]
        require(
            len(identities) == len(set(identities)),
            f"{name}: one identity appears in multiple categories",
        )
        require(
            all(
                entry["identity"]
                and entry["bytes"] > 0
                and entry["category"] in category_keys
                for entry in entries
            ),
            f"{name}: invalid category membership",
        )
        for category in category_keys:
            require(
                sum(
                    entry["bytes"]
                    for entry in entries
                    if entry["category"] == category
                )
                == actual[category],
                f"{name}: entries do not close category {category}",
            )
        require(
            sum(
                entry["bytes"]
                for entry in entries
                if entry["category"] in view_categories
            )
            == actual["view_bytes"],
            f"{name}: view membership does not close",
        )
        require(
            sum(
                entry["bytes"]
                for entry in entries
                if entry["category"] not in view_categories
            )
            == actual["world_bytes"],
            f"{name}: world membership does not close",
        )

    required_device_peak = max(
        stage["required_peak"] for stage in stages.values()
    )
    required_transition_reserve = max(
        stage["transition_delta"] for stage in stages.values()
    )
    boundary = transition["admission_boundaries"]
    require(
        boundary["required_device_peak_bytes"] == required_device_peak
        and boundary["required_transition_reserve_bytes"]
        == required_transition_reserve,
        "configured exact boundaries do not match stage maxima",
    )
    require(
        boundary["total_budget_minus_one_bytes"]
        == required_device_peak - 1
        and boundary["transition_reserve_minus_one_bytes"]
        == required_transition_reserve - 1,
        "minus-one boundaries are incorrect",
    )
    require(
        boundary["exact_limits_result"] == "ACCEPTED"
        and boundary["total_budget_minus_one_result"]
        == "BUDGET_EXCEEDED"
        and boundary["transition_reserve_minus_one_result"]
        == "BUDGET_EXCEEDED",
        "stable boundary outcomes are incorrect",
    )
    require(
        stages["pre_switch"]["required_peak"] == required_device_peak
        and stages["post_switch"]["transition_delta"]
        == required_transition_reserve,
        "independent maxima no longer occur at the documented stages",
    )

    print(
        json.dumps(
            {
                "ok": True,
                "schema": transition["schema_version"],
                "required_device_peak_bytes": required_device_peak,
                "required_transition_reserve_bytes": (
                    required_transition_reserve
                ),
                "pre_switch_transition_delta_bytes": stages[
                    "pre_switch"
                ]["transition_delta"],
                "post_switch_required_peak_bytes": stages[
                    "post_switch"
                ]["required_peak"],
                "fixture_sha256": sha256(TRANSITION_PATH),
                "topology_sha256": sha256(TOPOLOGY_PATH),
                "synthetic_pages_sha256": sha256(SYNTHETIC_PATH),
            },
            sort_keys=True,
        )
    )


if __name__ == "__main__":
    main()
