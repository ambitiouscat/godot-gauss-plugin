#!/usr/bin/env python3

import json
from pathlib import Path


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def main() -> None:
    repo = Path(__file__).resolve().parents[3]
    evidence_path = (
        repo
        / "openspec"
        / "changes"
        / "add-hierarchical-gaussian-chunk-streaming"
        / "evidence"
        / "committed-camera-pair-overflow-2026-08-08.json"
    )
    evidence = json.loads(evidence_path.read_text(encoding="utf-8"))
    require(
        evidence.get("schema")
        == "gdgs-committed-camera-pair-overflow-baseline-v1",
        "unexpected baseline schema",
    )

    samples = evidence.get("samples", [])
    require(len(samples) >= 2, "at least two observed overflow samples are required")
    for sample in samples:
        requested = int(sample.get("requested_pairs", 0))
        capacity = int(sample.get("pair_capacity", 0))
        dropped = int(sample.get("dropped_pairs", -1))
        require(requested > capacity > 0, f"{sample.get('sample')}: no overflow")
        require(dropped == requested, f"{sample.get('sample')}: not an all-pair drop")
        require(
            int(sample.get("candidate_count", -1)) == 0,
            f"{sample.get('sample')}: failure was not committed-only",
        )
        require(
            sample.get("error_id") == "GDGS_PAIR_CAPACITY_EXCEEDED",
            f"{sample.get('sample')}: unexpected error id",
        )
        require(
            sample.get("presented_frame_updated") is False,
            f"{sample.get('sample')}: image was not retained",
        )

    renderer_path = (
        repo
        / "addons"
        / "gdgs"
        / "runtime"
        / "render"
        / "gaussian_paged_renderer.gd"
    )
    renderer = renderer_path.read_text(encoding="utf-8")
    committed_branch = renderer.index('call(&"is_committed_view_state", state)')
    uncommitted_call = renderer.index("return _advance_uncommitted_candidate(", committed_branch)
    committed_render = renderer.index("var complete_admission := _render_reference_batches(", uncommitted_call)
    require(
        committed_branch < uncommitted_call < committed_render,
        "committed and uncommitted dispatch topology changed",
    )

    uncommitted_start = renderer.index("func _advance_uncommitted_candidate(")
    next_function = renderer.index("\nfunc ", uncommitted_start + 6)
    uncommitted_body = renderer[uncommitted_start:next_function]
    require(
        '"defer_candidate_pair_capacity_retry"' in uncommitted_body,
        "candidate retry hold is no longer in the uncommitted path",
    )
    require(
        renderer.count('"defer_candidate_pair_capacity_retry"') == 1,
        "baseline expects no committed-path retry hold",
    )

    speculative_start = renderer.index("func _render_reference_batches_speculative(")
    speculative_end = renderer.index("\nfunc ", speculative_start + 6)
    speculative_body = renderer[speculative_start:speculative_end]
    require(
        "for batch_index in batches.size():" in speculative_body,
        "committed speculative path no longer submits the full batch list",
    )

    batch_start = renderer.index("func _build_reference_batches(")
    batch_end = renderer.index("\nfunc ", batch_start + 6)
    batch_body = renderer[batch_start:batch_end]
    require(
        "if state.page_tile_compositor_enabled:" in batch_body
        and '"point_count": point_count' in batch_body,
        "full physical-page batch characterization changed",
    )

    print(
        "PASS committed-camera overflow baseline: "
        f"{len(samples)} samples, committed full-batch path, "
        "uncommitted-only retry hold"
    )


if __name__ == "__main__":
    main()
