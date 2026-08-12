#!/usr/bin/env python3
"""Contract tests for the pure standard-library chunk admission oracle."""

from __future__ import annotations

from pathlib import Path
import sys
import unittest


sys.path.insert(0, str(Path(__file__).resolve().parent))
import prototype_chunk_admission_oracle as oracle  # noqa: E402


def level(
    number: int,
    resident_bytes: int,
    active_splats: int,
    projected_pairs: int,
    priority: float,
    error: float,
) -> oracle.ChunkLevel:
    return oracle.ChunkLevel(
        level=number,
        resident_bytes=resident_bytes,
        active_splats=active_splats,
        projected_pairs=projected_pairs,
        priority=priority,
        error=error,
    )


def chunk(
    chunk_id: str,
    levels: tuple[oracle.ChunkLevel, ...],
    *,
    view_id: str = "main",
) -> oracle.ChunkSpec:
    return oracle.ChunkSpec(chunk_id=chunk_id, levels=levels, view_id=view_id)


def single_budget(
    resident_bytes: int,
    active_splats: int,
    projected_pairs: int,
) -> oracle.DeviceBudget:
    return oracle.DeviceBudget(
        device_resident_bytes=resident_bytes,
        view_budgets={
            "main": oracle.ViewBudget(active_splats, projected_pairs),
        },
    )


class PrototypeChunkAdmissionOracleTests(unittest.TestCase):
    def test_near_chunk_can_be_fine_while_far_chunk_stays_coarse(self) -> None:
        chunks = (
            chunk(
                "near",
                (
                    level(0, 20, 10, 10, 0.0, 10.0),
                    level(1, 80, 60, 70, 10.0, 1.0),
                ),
            ),
            chunk(
                "far",
                (
                    level(0, 20, 10, 10, 0.0, 10.0),
                    level(1, 80, 60, 70, 1.0, 1.0),
                ),
            ),
        )
        result = oracle.admit_chunks(chunks, single_budget(100, 100, 100))

        self.assertEqual(result.selected_levels, {"far": 0, "near": 1})
        self.assertEqual(len(result.denials), 1)
        self.assertEqual(result.denials[0].chunk_id, "far")
        self.assertEqual(result.denials[0].from_level, 0)
        self.assertEqual(result.denials[0].to_level, 1)
        self.assertEqual(result.selected_usage.resident_bytes, 100)
        self.assertEqual(
            result.selected_usage.per_view["main"],
            oracle.ViewUsage(70, 80),
        )

    def test_projected_pair_budget_can_reject_when_splat_budget_fits(self) -> None:
        chunks = (
            chunk(
                "a",
                (
                    level(0, 10, 10, 20, 0.0, 10.0),
                    level(1, 110, 110, 90, 2.0, 1.0),
                ),
            ),
            chunk(
                "b",
                (
                    level(0, 10, 10, 20, 0.0, 10.0),
                    level(1, 110, 110, 90, 1.0, 1.0),
                ),
            ),
        )
        result = oracle.admit_chunks(chunks, single_budget(1_000, 1_000, 150))

        self.assertEqual(result.selected_levels, {"a": 1, "b": 0})
        self.assertEqual(
            result.denials[0].denial_reasons,
            ("view['main'].projected_pairs",),
        )
        self.assertEqual(
            result.device_usage.per_view["main"].active_splats,
            120,
        )
        self.assertEqual(result.device_usage.per_view["main"].projected_pairs, 110)

    def test_repeated_or_reordered_input_has_the_same_result(self) -> None:
        chunks = (
            chunk(
                "z",
                (
                    level(0, 10, 1, 2, 0.0, 9.0),
                    level(1, 30, 3, 7, 4.0, 2.0),
                ),
            ),
            chunk(
                "a",
                (
                    level(0, 10, 1, 2, 0.0, 9.0),
                    level(1, 30, 3, 7, 4.0, 2.0),
                ),
            ),
        )
        budget = single_budget(40, 10, 20)
        first = oracle.admit_chunks(chunks, budget)
        second = oracle.admit_chunks(tuple(reversed(chunks)), budget)

        self.assertEqual(first, second)
        self.assertEqual(first.decision_order, (("a", 1), ("z", 1)))

    def test_equal_priority_uses_chunk_id_then_level_as_tie_breaker(self) -> None:
        chunks = (
            chunk(
                "b",
                (
                    level(0, 10, 1, 1, 0.0, 10.0),
                    level(1, 20, 2, 2, 5.0, 1.0),
                ),
            ),
            chunk(
                "a",
                (
                    level(0, 10, 1, 1, 0.0, 10.0),
                    level(1, 20, 2, 2, 5.0, 1.0),
                ),
            ),
        )
        result = oracle.admit_chunks(chunks, single_budget(30, 3, 3))

        self.assertEqual(result.decision_order, (("a", 1), ("b", 1)))
        self.assertEqual(result.selected_levels, {"a": 1, "b": 0})

    def test_two_views_have_independent_pair_capacity_but_share_device_bytes(self) -> None:
        chunks = (
            chunk(
                "building",
                (
                    level(0, 40, 30, 30, 0.0, 10.0),
                    level(1, 90, 90, 90, 2.0, 1.0),
                ),
                view_id="left",
            ),
            chunk(
                "building",
                (
                    level(0, 40, 30, 30, 0.0, 10.0),
                    level(1, 90, 90, 90, 1.0, 1.0),
                ),
                view_id="right",
            ),
        )
        budget = oracle.DeviceBudget(
            device_resident_bytes=170,
            view_budgets={
                "left": oracle.ViewBudget(100, 100),
                "right": oracle.ViewBudget(100, 100),
            },
        )
        result = oracle.admit_chunks(chunks, budget)

        # Each view can use its own 100-pair capacity.  The second upgrade is
        # denied only because both views share the 170-byte device ceiling.
        self.assertEqual(
            result.selected_by_identity[("left", "building")].level,
            1,
        )
        self.assertEqual(
            result.selected_by_identity[("right", "building")].level,
            0,
        )
        self.assertEqual(result.denials[0].denial_reasons, ("device.resident_bytes",))
        self.assertEqual(result.device_usage.resident_bytes, 130)
        self.assertEqual(result.device_usage.per_view["left"], oracle.ViewUsage(90, 90))
        self.assertEqual(result.device_usage.per_view["right"], oracle.ViewUsage(30, 30))

    def test_existing_device_and_per_view_reservations_are_subtracted(self) -> None:
        chunks = (
            chunk(
                "building",
                (
                    level(0, 40, 30, 30, 0.0, 10.0),
                    level(1, 90, 90, 90, 2.0, 1.0),
                ),
                view_id="left",
            ),
            chunk(
                "building",
                (
                    level(0, 40, 30, 30, 0.0, 10.0),
                    level(1, 90, 90, 90, 1.0, 1.0),
                ),
                view_id="right",
            ),
        )
        budget = oracle.DeviceBudget(
            device_resident_bytes=220,
            view_budgets={
                "left": oracle.ViewBudget(100, 100),
                "right": oracle.ViewBudget(100, 100),
            },
        )
        reservation = oracle.ExistingReservation(
            device_resident_bytes=20,
            per_view={
                "left": oracle.ViewUsage(10, 10),
                "right": oracle.ViewUsage(10, 10),
            },
        )
        result = oracle.admit_chunks(
            chunks,
            budget,
            existing_reservation=reservation,
        )

        self.assertEqual(result.available_budget.device_resident_bytes, 200)
        self.assertEqual(
            result.available_budget.view_budgets["left"],
            oracle.ViewBudget(90, 90),
        )
        self.assertEqual(result.device_usage.device_resident_bytes, 200)
        self.assertEqual(result.remaining_budget.device_resident_bytes, 20)
        self.assertEqual(
            result.device_usage.per_view["left"],
            oracle.ViewUsage(100, 100),
        )
        self.assertEqual(
            result.device_usage.per_view["right"],
            oracle.ViewUsage(100, 100),
        )
        self.assertEqual(
            result.selected_by_identity[("left", "building")].level,
            1,
        )
        self.assertEqual(
            result.selected_by_identity[("right", "building")].level,
            1,
        )

    def test_device_coarse_over_budget_is_an_explicit_failure(self) -> None:
        chunks = (
            chunk("a", (level(0, 60, 1, 1, 0.0, 10.0),)),
            chunk("b", (level(0, 60, 1, 1, 0.0, 10.0),)),
        )

        with self.assertRaises(oracle.CoarseBudgetError) as context:
            oracle.admit_chunks(chunks, single_budget(100, 100, 100))

        self.assertEqual(context.exception.coarse_resident_bytes, 120)
        self.assertEqual(context.exception.overflow, ("device.resident_bytes",))

    def test_view_coarse_over_budget_is_an_explicit_failure(self) -> None:
        candidate = chunk("single", (level(0, 10, 60, 60, 0.0, 10.0),))

        with self.assertRaises(oracle.CoarseBudgetError) as context:
            oracle.admit_chunks(
                (candidate,),
                single_budget(100, 50, 50),
            )

        self.assertEqual(
            context.exception.overflow,
            ("view['main'].active_splats", "view['main'].projected_pairs"),
        )

    def test_denied_level_does_not_allow_a_later_level_to_leapfrog(self) -> None:
        candidate = chunk(
            "single",
            (
                level(0, 10, 10, 10, 0.0, 10.0),
                level(1, 110, 110, 110, 1.0, 5.0),
                level(2, 120, 120, 120, 100.0, 1.0),
            ),
        )
        result = oracle.admit_chunks((candidate,), single_budget(100, 100, 100))

        self.assertEqual(result.selected_levels, {"single": 0})
        self.assertEqual(result.decision_order, (("single", 1),))
        self.assertEqual(result.denials[0].to_level, 1)

    def test_level_metadata_exposes_resources_priority_and_error(self) -> None:
        current = level(0, 8, 4, 7, 3.5, 12.25)
        self.assertEqual(current.resources, oracle.ChunkUsage(8, 4, 7))
        self.assertEqual(current.priority, 3.5)
        self.assertEqual(current.error, 12.25)


if __name__ == "__main__":
    unittest.main()
