#!/usr/bin/env python3

"""Tests for the offline coarse aggregation quality spike."""

from __future__ import annotations

import json
from pathlib import Path
import sys
import unittest

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import prototype_coarse_quality as quality  # noqa: E402


class PrototypeCoarseQualityTests(unittest.TestCase):
    def test_repeated_evaluation_is_byte_stable_and_reports_all_metrics(self) -> None:
        records = quality.make_fixture_records(48)
        first = quality.evaluate_quality(
            records, max_chunk_splats=16, fractions=quality.DEFAULT_FRACTIONS
        )
        second = quality.evaluate_quality(
            records, max_chunk_splats=16, fractions=quality.DEFAULT_FRACTIONS
        )
        first_json = json.dumps(first, sort_keys=True, allow_nan=False)
        second_json = json.dumps(second, sort_keys=True, allow_nan=False)
        self.assertEqual(first_json, second_json)
        self.assertEqual(
            [level["fraction"] for level in first["levels"]],
            [0.01, 0.05, 0.25, 0.5, 1.0],
        )
        self.assertFalse(first["recommendation"]["candidate_update"])
        self.assertEqual(first["source_profile"]["property_count"], 17)
        for level in first["levels"]:
            for representation_name in ("subset", "aggregation"):
                metrics = level[representation_name]
                for key in (
                    "position_rms",
                    "coverage_histogram_error",
                    "covariance_inflation_mean",
                    "covariance_inflation_max",
                    "opacity_inflation_mean",
                    "opacity_inflation_max",
                    "storage_multiplier_vs_raw",
                ):
                    self.assertTrue(np.isfinite(metrics[key]), key)
                self.assertGreater(metrics["representation_count"], 0)

    def test_nested_subset_is_prefix_stable_at_1_5_25_percent(self) -> None:
        records = quality.make_fixture_records(48)
        positions = records[:, 0:3]
        one = set(quality.nested_subset_indices(positions, 48, 0.01).tolist())
        five = set(quality.nested_subset_indices(positions, 48, 0.05).tolist())
        twenty_five = set(
            quality.nested_subset_indices(positions, 48, 0.25).tolist()
        )
        self.assertTrue(one)
        self.assertTrue(one.issubset(five))
        self.assertTrue(five.issubset(twenty_five))
        self.assertLess(len(one), len(five))
        self.assertLess(len(five), len(twenty_five))

        report = quality.evaluate_quality(records, max_chunk_splats=48)
        counts = [level["subset"]["representation_count"] for level in report["levels"]]
        self.assertEqual(counts, sorted(counts))
        self.assertEqual(counts, [1, 3, 12, 24, 48])
        self.assertEqual(
            counts,
            [
                level["aggregation"]["representation_count"]
                for level in report["levels"]
            ],
        )

        # At 100% every Morton group has one source splat.  Aggregation then
        # reduces to the same activated source record as the nested subset;
        # this is an explicit boundary check, not an assumption about lower
        # LOD quality.
        full = report["levels"][-1]
        for metric in (
            "position_rms",
            "coverage_histogram_error",
            "covariance_inflation_mean",
            "covariance_inflation_max",
            "opacity_inflation_mean",
            "opacity_inflation_max",
            "storage_multiplier_vs_raw",
        ):
            self.assertAlmostEqual(
                float(full["subset"][metric]),
                float(full["aggregation"][metric]),
                places=12,
                msg=metric,
            )

    def test_activation_and_aggregation_use_source_domains(self) -> None:
        records = np.zeros((2, 17), dtype="<f4")
        records[:, 0:3] = ((0.0, 0.0, 0.0), (2.0, 0.0, 0.0))
        records[:, 9] = (-2.0, -2.0)
        records[:, 10:13] = np.log((1.0, 2.0, 3.0)).astype("<f4")
        half_sqrt = np.float32(np.sqrt(0.5))
        # Graphdeco rotation order is wxyz; this is a 90-degree Z rotation.
        records[:, 13:17] = ((half_sqrt, 0.0, 0.0, half_sqrt),) * 2
        features = quality.activate_records(records)
        aggregate = quality.aggregate_group(features, np.array([0, 1], dtype=np.int64))
        self.assertAlmostEqual(float(features.opacity[0]), 1.0 / (1.0 + np.exp(2.0)), places=8)
        np.testing.assert_allclose(
            features.covariance[0],
            np.diag((4.0, 1.0, 9.0)),
            rtol=2.0e-6,
            atol=2.0e-6,
        )
        self.assertAlmostEqual(aggregate.center[0], 1.0, places=7)
        self.assertGreater(float(np.trace(aggregate.covariance)), float(np.trace(features.covariance[0])))
        expected_coverage = 1.0 - (1.0 - features.opacity[0]) * (1.0 - features.opacity[1])
        self.assertAlmostEqual(aggregate.opacity, float(expected_coverage), places=12)

    def test_nonfinite_wrong_schema_and_invalid_quaternion_fail_closed(self) -> None:
        records = quality.make_fixture_records(8)
        nonfinite = records.copy()
        nonfinite[0, 0] = np.nan
        with self.assertRaises(quality.CoarseQualityError):
            quality.evaluate_quality(nonfinite, max_chunk_splats=4)

        invalid_quaternion = records.copy()
        invalid_quaternion[0, 13:17] = 0.0
        with self.assertRaises(quality.CoarseQualityError):
            quality.activate_records(invalid_quaternion)

        wrong_schema = np.zeros((8, 14), dtype="<f4")
        with self.assertRaises(quality.CoarseQualityError):
            quality.validate_records(wrong_schema)

        overflowing_scale = records.copy()
        overflowing_scale[0, 10] = 10_000.0
        with self.assertRaises(quality.CoarseQualityError):
            quality.activate_records(overflowing_scale)

    def test_invalid_fraction_and_empty_fixture_fail_closed(self) -> None:
        with self.assertRaises(quality.CoarseQualityError):
            quality.make_fixture_records(0)
        records = quality.make_fixture_records(8)
        with self.assertRaises(quality.CoarseQualityError):
            quality.evaluate_quality(records, max_chunk_splats=4, fractions=(0.0,))
        with self.assertRaises(quality.CoarseQualityError):
            quality.evaluate_quality(records, max_chunk_splats=4, fractions=(0.25, 0.25))


if __name__ == "__main__":
    unittest.main()
