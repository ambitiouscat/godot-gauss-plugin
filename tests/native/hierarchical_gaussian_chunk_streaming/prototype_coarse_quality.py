#!/usr/bin/env python3
"""Offline quality spike for coarse Gaussian aggregation.

This module is deliberately separate from the chunk builder and the runtime.
It answers one narrow question: for the same Morton spatial chunk and the same
target count, how does a deterministic nested subset compare with a Gaussian
that is aggregated from each contiguous Morton group?

The aggregation is a measurement aid only.  It does not write a production
payload, change the v4 candidate, or copy code from an external renderer.  The
source profile is the locked Graphdeco/Legacy-LDG binary little-endian PLY
profile: 17 float properties in the exact order declared below.  Source-domain
activation is intentional: opacity is a sigmoid of its logit, scale is the
exponential of its log-scale, and rotation is a normalized ``wxyz`` quaternion.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
import math
from pathlib import Path
import sys
from typing import Any, Iterable, Sequence

import numpy as np


PROPERTY_NAMES: tuple[str, ...] = (
    "x",
    "y",
    "z",
    "nx",
    "ny",
    "nz",
    "f_dc_0",
    "f_dc_1",
    "f_dc_2",
    "opacity",
    "scale_0",
    "scale_1",
    "scale_2",
    "rot_0",
    "rot_1",
    "rot_2",
    "rot_3",
)
SOURCE_FLOATS = len(PROPERTY_NAMES)
SOURCE_RECORD_BYTES = SOURCE_FLOATS * 4
MORTON_BITS = 21
DEFAULT_FRACTIONS: tuple[float, ...] = (0.01, 0.05, 0.25, 0.50, 1.00)
COMPACT_RECORD_BYTES = 16 * 4
HISTOGRAM_BINS = 16
MAX_HEADER_BYTES = 1024 * 1024
MAX_NEAREST_PAIRS = 25_000_000


class CoarseQualityError(ValueError):
    """Raised when the quality spike cannot safely evaluate its input."""


@dataclass(frozen=True)
class ActivatedFeatures:
    positions: np.ndarray
    covariance: np.ndarray
    opacity: np.ndarray
    dc: np.ndarray


@dataclass(frozen=True)
class Aggregate:
    center: np.ndarray
    covariance: np.ndarray
    opacity: float
    dc: np.ndarray


def _require_finite(value: np.ndarray, description: str) -> None:
    if not bool(np.isfinite(value).all()):
        raise CoarseQualityError(f"{description} contains a non-finite value")


def _stable_sigmoid(logits: np.ndarray) -> np.ndarray:
    """Evaluate sigmoid without an avoidable exponential overflow."""

    values = np.asarray(logits, dtype=np.float64)
    result = np.empty_like(values)
    non_negative = values >= 0.0
    with np.errstate(over="ignore", invalid="ignore", divide="ignore"):
        result[non_negative] = 1.0 / (1.0 + np.exp(-values[non_negative]))
        negative_exp = np.exp(values[~non_negative])
        result[~non_negative] = negative_exp / (1.0 + negative_exp)
    _require_finite(result, "activated opacity")
    if bool(np.any(result < 0.0)) or bool(np.any(result > 1.0)):
        raise CoarseQualityError("activated opacity is outside [0, 1]")
    return result


def _rotation_covariance(quaternion_wxyz: np.ndarray, scales: np.ndarray) -> np.ndarray:
    """Return ``R diag(scale**2) R^T`` for normalized wxyz quaternions."""

    quaternion = np.asarray(quaternion_wxyz, dtype=np.float64)
    norm = np.sqrt(np.sum(quaternion * quaternion, axis=1))
    _require_finite(norm, "quaternion norm")
    if bool(np.any(norm <= 1.0e-12)):
        raise CoarseQualityError("rotation quaternion has zero or invalid length")
    quaternion = quaternion / norm[:, None]
    qw, qx, qy, qz = quaternion.T

    rotation = np.empty((len(quaternion), 3, 3), dtype=np.float64)
    rotation[:, 0, 0] = 1.0 - 2.0 * (qy * qy + qz * qz)
    rotation[:, 0, 1] = 2.0 * (qx * qy - qz * qw)
    rotation[:, 0, 2] = 2.0 * (qx * qz + qy * qw)
    rotation[:, 1, 0] = 2.0 * (qx * qy + qz * qw)
    rotation[:, 1, 1] = 1.0 - 2.0 * (qx * qx + qz * qz)
    rotation[:, 1, 2] = 2.0 * (qy * qz - qx * qw)
    rotation[:, 2, 0] = 2.0 * (qx * qz - qy * qw)
    rotation[:, 2, 1] = 2.0 * (qy * qz + qx * qw)
    rotation[:, 2, 2] = 1.0 - 2.0 * (qx * qx + qy * qy)
    covariance = np.einsum(
        "nra,na,nca->nrc",
        rotation,
        scales * scales,
        rotation,
        optimize=False,
    )
    covariance = 0.5 * (covariance + np.swapaxes(covariance, 1, 2))
    _require_finite(covariance, "source covariance")
    return covariance


def validate_records(records: np.ndarray) -> np.ndarray:
    """Validate and normalize the locked 17-float source profile.

    The returned array is a read-only view where possible.  In particular,
    this rejects an accidentally supplied 14-property or reordered fixture
    before any quality numbers are produced.
    """

    values = np.asarray(records)
    if values.ndim != 2 or values.shape[1] != SOURCE_FLOATS:
        raise CoarseQualityError(
            "source must have exactly 17 float properties in the Legacy LDG order"
        )
    if values.dtype.kind != "f":
        raise CoarseQualityError("source properties must be floating-point values")
    # Own the normalized copy so this validator never changes the caller's
    # writability flags while making its internal view read-only.
    values = np.array(values, dtype=np.float64, copy=True)
    _require_finite(values, "source records")
    # Exp is part of the Graphdeco source-domain activation.  Check it here so
    # malformed scale logits fail closed instead of contaminating metrics.
    with np.errstate(over="ignore", invalid="ignore"):
        scales = np.exp(values[:, 10:13])
    _require_finite(scales, "activated scale")
    if bool(np.any(scales <= 0.0)):
        raise CoarseQualityError("activated scale is non-positive")
    # Validate wxyz now, independently of the covariance conversion below.
    quaternion_norm = np.sqrt(np.sum(values[:, 13:17] ** 2, axis=1))
    _require_finite(quaternion_norm, "quaternion norm")
    if bool(np.any(quaternion_norm <= 1.0e-12)):
        raise CoarseQualityError("rotation quaternion has zero or invalid length")
    values.setflags(write=False)
    return values


def activate_records(records: np.ndarray) -> ActivatedFeatures:
    """Activate the source domains and build per-splat covariance matrices."""

    values = validate_records(records)
    with np.errstate(over="ignore", invalid="ignore"):
        scales = np.exp(values[:, 10:13])
    opacity = _stable_sigmoid(values[:, 9])
    covariance = _rotation_covariance(values[:, 13:17], scales)
    features = ActivatedFeatures(
        positions=np.asarray(values[:, 0:3], dtype=np.float64),
        covariance=covariance,
        opacity=opacity,
        dc=np.asarray(values[:, 6:9], dtype=np.float64),
    )
    _require_finite(features.positions, "source position")
    _require_finite(features.dc, "source DC")
    return features


def _morton_order(positions: np.ndarray) -> np.ndarray:
    """Return a stable 3D Morton order independent of the production builder."""

    values = np.asarray(positions, dtype=np.float64)
    if values.ndim != 2 or values.shape[1] != 3 or len(values) == 0:
        raise CoarseQualityError("positions must be a non-empty N x 3 array")
    _require_finite(values, "positions")
    minimum = values.min(axis=0)
    maximum = values.max(axis=0)
    extent = maximum - minimum
    quantized = np.zeros(values.shape, dtype=np.uint32)
    non_degenerate = extent > 0.0
    if bool(np.any(non_degenerate)):
        scale = ((1 << MORTON_BITS) - 1) / extent[non_degenerate]
        quantized[:, non_degenerate] = np.rint(
            (values[:, non_degenerate] - minimum[non_degenerate]) * scale
        ).astype(np.uint32)
    quantized = np.clip(quantized, 0, (1 << MORTON_BITS) - 1)
    codes = np.zeros(len(values), dtype=np.uint64)
    for bit in range(MORTON_BITS):
        shift = 3 * bit
        codes |= ((quantized[:, 0].astype(np.uint64) >> bit) & 1) << shift
        codes |= ((quantized[:, 1].astype(np.uint64) >> bit) & 1) << (shift + 1)
        codes |= ((quantized[:, 2].astype(np.uint64) >> bit) & 1) << (shift + 2)
    return np.argsort(codes, kind="stable").astype(np.int64, copy=False)


def _van_der_corput_order(count: int) -> np.ndarray:
    if count <= 0:
        raise CoarseQualityError("chunk must contain at least one source splat")
    bits = max(1, (count - 1).bit_length())
    indices = np.arange(count, dtype=np.uint64)
    reversed_bits = np.zeros(count, dtype=np.uint64)
    for bit in range(bits):
        reversed_bits = (reversed_bits << 1) | ((indices >> bit) & 1)
    return np.argsort(reversed_bits, kind="stable").astype(np.int64, copy=False)


def _lod_count(source_count: int, fraction: float) -> int:
    if source_count <= 0 or not math.isfinite(fraction) or not 0.0 < fraction <= 1.0:
        raise CoarseQualityError("LOD fraction must be finite and in (0, 1]")
    return min(source_count, max(1, int(math.ceil(source_count * fraction))))


def nested_subset_indices(
    positions: np.ndarray,
    max_chunk_splats: int,
    fraction: float,
) -> np.ndarray:
    """Return the builder-compatible nested subset as source row indices."""

    if max_chunk_splats <= 0:
        raise CoarseQualityError("max_chunk_splats must be positive")
    values = np.asarray(positions, dtype=np.float64)
    order = _morton_order(values)
    selected: list[np.ndarray] = []
    for start in range(0, len(order), max_chunk_splats):
        chunk = order[start : start + max_chunk_splats]
        priority = chunk[_van_der_corput_order(len(chunk))]
        selected.append(priority[: _lod_count(len(chunk), fraction)])
    return np.concatenate(selected).astype(np.int64, copy=False)


def _coverage_opacity(opacity: np.ndarray) -> float:
    values = np.clip(np.asarray(opacity, dtype=np.float64), 0.0, 1.0)
    _require_finite(values, "group opacity")
    if len(values) == 0:
        raise CoarseQualityError("cannot aggregate an empty group")
    with np.errstate(divide="ignore", invalid="ignore", over="ignore"):
        log_survival = np.sum(np.log1p(-values), dtype=np.float64)
    if math.isinf(float(log_survival)) and log_survival < 0.0:
        return 1.0
    result = float(-np.expm1(log_survival))
    if not math.isfinite(result):
        raise CoarseQualityError("coverage opacity became non-finite")
    return min(1.0, max(0.0, result))


def aggregate_group(features: ActivatedFeatures, indices: np.ndarray) -> Aggregate:
    """Aggregate one contiguous Morton group with an explicit coverage rule."""

    indices = np.asarray(indices, dtype=np.int64)
    if indices.ndim != 1 or len(indices) == 0:
        raise CoarseQualityError("aggregation group must be non-empty")
    weights = np.asarray(features.opacity[indices], dtype=np.float64)
    # Very small sigmoid values can underflow to zero in a valid source.  The
    # fallback is deterministic and only affects the center weights; coverage
    # still uses the exact activated opacity above.
    weight_sum = float(np.sum(weights, dtype=np.float64))
    if not math.isfinite(weight_sum) or weight_sum <= 1.0e-30:
        weights = np.ones(len(indices), dtype=np.float64)
        weight_sum = float(len(indices))
    normalized = weights / weight_sum
    positions = features.positions[indices]
    center = np.sum(normalized[:, None] * positions, axis=0, dtype=np.float64)
    offsets = positions - center
    scatter = np.einsum(
        "n,nr,nc->rc", normalized, offsets, offsets, optimize=False
    )
    source_covariance = features.covariance[indices]
    covariance = np.sum(
        normalized[:, None, None] * source_covariance, axis=0, dtype=np.float64
    )
    covariance = covariance + scatter
    covariance = 0.5 * (covariance + covariance.T)
    dc = np.sum(normalized[:, None] * features.dc[indices], axis=0, dtype=np.float64)
    opacity = _coverage_opacity(features.opacity[indices])
    _require_finite(center, "aggregate center")
    _require_finite(covariance, "aggregate covariance")
    _require_finite(dc, "aggregate DC")
    return Aggregate(center, covariance, opacity, dc)


def _histogram_error(source: np.ndarray, represented: np.ndarray) -> float:
    source_hist, _ = np.histogram(source, bins=HISTOGRAM_BINS, range=(0.0, 1.0))
    represented_hist, _ = np.histogram(
        represented, bins=HISTOGRAM_BINS, range=(0.0, 1.0)
    )
    source_total = int(source_hist.sum())
    represented_total = int(represented_hist.sum())
    if source_total <= 0 or represented_total <= 0:
        raise CoarseQualityError("coverage histogram has no finite samples")
    source_probability = source_hist.astype(np.float64) / source_total
    represented_probability = represented_hist.astype(np.float64) / represented_total
    # Half-L1 is a bounded [0, 1] distribution distance.
    return float(0.5 * np.abs(source_probability - represented_probability).sum())


def _nearest_centers(points: np.ndarray, centers: np.ndarray) -> np.ndarray:
    if len(centers) == 0:
        raise CoarseQualityError("representation has no centers")
    if len(points) * len(centers) > MAX_NEAREST_PAIRS:
        raise CoarseQualityError(
            "quality spike fixture is too large for deterministic nearest-center metrics"
        )
    distances = points[:, None, :] - centers[None, :, :]
    squared = np.sum(distances * distances, axis=2, dtype=np.float64)
    _require_finite(squared, "nearest-center distance")
    return np.argmin(squared, axis=1).astype(np.int64, copy=False)


def _empty_accumulator() -> dict[str, float | int]:
    return {
        "source_count": 0,
        "representation_count": 0,
        "position_squared_error": 0.0,
        "coverage_histogram_error_weight": 0.0,
        "covariance_ratio_sum": 0.0,
        "covariance_ratio_max": 0.0,
        "opacity_ratio_sum": 0.0,
        "opacity_ratio_max": 0.0,
        "raw_bytes": 0,
        "representation_bytes": 0,
    }


def _finalize_metrics(accumulator: dict[str, float | int]) -> dict[str, float | int]:
    source_count = int(accumulator["source_count"])
    if source_count <= 0:
        raise CoarseQualityError("cannot finalize empty quality metrics")
    representation_count = int(accumulator["representation_count"])
    position_rms = math.sqrt(
        float(accumulator["position_squared_error"]) / source_count
    )
    coverage_error = float(accumulator["coverage_histogram_error_weight"]) / source_count
    covariance_mean = float(accumulator["covariance_ratio_sum"]) / source_count
    opacity_mean = float(accumulator["opacity_ratio_sum"]) / source_count
    raw_bytes = int(accumulator["raw_bytes"])
    representation_bytes = int(accumulator["representation_bytes"])
    if raw_bytes <= 0:
        raise CoarseQualityError("raw storage is empty")
    return {
        "source_count": source_count,
        "representation_count": representation_count,
        "position_rms": position_rms,
        "coverage_histogram_error": coverage_error,
        "covariance_inflation_mean": covariance_mean,
        "covariance_inflation_max": float(accumulator["covariance_ratio_max"]),
        "opacity_inflation_mean": opacity_mean,
        "opacity_inflation_max": float(accumulator["opacity_ratio_max"]),
        "raw_bytes": raw_bytes,
        "representation_bytes": representation_bytes,
        "storage_multiplier_vs_raw": representation_bytes / raw_bytes,
        "storage_multiplier_vs_same_count_subset": 1.0,
    }


def _evaluate_representation(
    features: ActivatedFeatures,
    ordered_indices: np.ndarray,
    max_chunk_splats: int,
    fraction: float,
    *,
    aggregation: bool,
) -> dict[str, float | int]:
    accumulator = _empty_accumulator()
    for start in range(0, len(ordered_indices), max_chunk_splats):
        chunk = ordered_indices[start : start + max_chunk_splats]
        priority = chunk[_van_der_corput_order(len(chunk))]
        selected = priority[: _lod_count(len(chunk), fraction)]
        # ``chunk`` is already in Morton order.  Split it into target_count
        # contiguous groups; this is the independent aggregation partition.
        target_count = len(selected)
        local_groups = [
            group.astype(np.int64, copy=False)
            for group in np.array_split(np.arange(len(chunk), dtype=np.int64), target_count)
            if len(group)
        ]
        if aggregation:
            # Use the group-local source rows for group aggregation, then pass
            # source rows in the same local order to the metric helper.
            aggregate_groups = [chunk[group] for group in local_groups]
            # The helper's aggregation mode is represented by a dedicated
            # function below; keeping the two paths separate makes the metric
            # semantics auditable.
            _accumulate_aggregation_level(
                accumulator, features, chunk, selected, aggregate_groups
            )
        else:
            aggregate_groups = [chunk[group] for group in local_groups]
            _accumulate_subset_level(accumulator, features, chunk, selected, aggregate_groups)
    return _finalize_metrics(accumulator)


def _accumulate_subset_level(
    accumulator: dict[str, float | int],
    features: ActivatedFeatures,
    source_indices: np.ndarray,
    selected_indices: np.ndarray,
    aggregate_groups: Sequence[np.ndarray],
) -> None:
    del aggregate_groups
    source_positions = features.positions[source_indices]
    source_opacity = features.opacity[source_indices]
    source_covariance = features.covariance[source_indices]
    selected_positions = features.positions[selected_indices]
    selected_opacity = features.opacity[selected_indices]
    selected_covariance = features.covariance[selected_indices]
    nearest = _nearest_centers(source_positions, selected_positions)
    represented_position_error = np.sum(
        (source_positions - selected_positions[nearest]) ** 2,
        axis=1,
        dtype=np.float64,
    )
    represented_opacity = selected_opacity[nearest]
    represented_covariance = selected_covariance[nearest]
    _accumulate_metric_values(
        accumulator,
        source_opacity,
        source_covariance,
        represented_opacity,
        represented_covariance,
        represented_position_error,
        len(selected_indices),
    )


def _accumulate_aggregation_level(
    accumulator: dict[str, float | int],
    features: ActivatedFeatures,
    source_indices: np.ndarray,
    selected_indices: np.ndarray,
    aggregate_groups: Sequence[np.ndarray],
) -> None:
    del selected_indices
    source_positions = features.positions[source_indices]
    source_opacity = features.opacity[source_indices]
    source_covariance = features.covariance[source_indices]
    aggregate_values = [aggregate_group(features, group) for group in aggregate_groups]
    aggregate_positions = np.stack([value.center for value in aggregate_values])
    aggregate_opacity = np.asarray([value.opacity for value in aggregate_values])
    aggregate_covariance = np.stack([value.covariance for value in aggregate_values])
    group_for_source = np.empty(len(source_indices), dtype=np.int64)
    for group_id, group in enumerate(aggregate_groups):
        # ``group`` carries source row indices; convert it back to local rows.
        local_rows = np.flatnonzero(np.isin(source_indices, group))
        group_for_source[local_rows] = group_id
    represented_position_error = np.sum(
        (source_positions - aggregate_positions[group_for_source]) ** 2,
        axis=1,
        dtype=np.float64,
    )
    _accumulate_metric_values(
        accumulator,
        source_opacity,
        source_covariance,
        aggregate_opacity[group_for_source],
        aggregate_covariance[group_for_source],
        represented_position_error,
        len(aggregate_values),
    )


def _accumulate_metric_values(
    accumulator: dict[str, float | int],
    source_opacity: np.ndarray,
    source_covariance: np.ndarray,
    represented_opacity: np.ndarray,
    represented_covariance: np.ndarray,
    represented_position_error: np.ndarray,
    representation_count: int,
) -> None:
    source_trace = np.trace(source_covariance, axis1=1, axis2=2)
    represented_trace = np.trace(represented_covariance, axis1=1, axis2=2)
    covariance_ratio = represented_trace / np.maximum(source_trace, 1.0e-30)
    opacity_ratio = represented_opacity / np.maximum(source_opacity, 1.0e-30)
    _require_finite(covariance_ratio, "covariance inflation")
    _require_finite(opacity_ratio, "opacity inflation")
    histogram_error = _histogram_error(source_opacity, represented_opacity)
    source_count = len(source_opacity)
    accumulator["source_count"] = int(accumulator["source_count"]) + source_count
    accumulator["representation_count"] = int(accumulator["representation_count"]) + representation_count
    accumulator["position_squared_error"] = float(accumulator["position_squared_error"]) + float(
        np.sum(represented_position_error, dtype=np.float64)
    )
    accumulator["coverage_histogram_error_weight"] = float(
        accumulator["coverage_histogram_error_weight"]
    ) + histogram_error * source_count
    accumulator["covariance_ratio_sum"] = float(accumulator["covariance_ratio_sum"]) + float(
        np.sum(covariance_ratio, dtype=np.float64)
    )
    accumulator["covariance_ratio_max"] = max(
        float(accumulator["covariance_ratio_max"]), float(np.max(covariance_ratio))
    )
    accumulator["opacity_ratio_sum"] = float(accumulator["opacity_ratio_sum"]) + float(
        np.sum(opacity_ratio, dtype=np.float64)
    )
    accumulator["opacity_ratio_max"] = max(
        float(accumulator["opacity_ratio_max"]), float(np.max(opacity_ratio))
    )
    accumulator["raw_bytes"] = int(accumulator["raw_bytes"]) + source_count * SOURCE_RECORD_BYTES
    accumulator["representation_bytes"] = int(accumulator["representation_bytes"]) + (
        representation_count * COMPACT_RECORD_BYTES
    )


def evaluate_quality(
    records: np.ndarray,
    *,
    max_chunk_splats: int = 64,
    fractions: Iterable[float] = DEFAULT_FRACTIONS,
) -> dict[str, Any]:
    """Compare nested subset and aggregation at deterministic LOD fractions."""

    if max_chunk_splats <= 0:
        raise CoarseQualityError("max_chunk_splats must be positive")
    values = validate_records(records)
    features = activate_records(values)
    fractions_tuple = tuple(float(value) for value in fractions)
    if not fractions_tuple:
        raise CoarseQualityError("at least one LOD fraction is required")
    if len(set(fractions_tuple)) != len(fractions_tuple):
        raise CoarseQualityError("LOD fractions must be unique")
    ordered_indices = _morton_order(features.positions)
    levels: list[dict[str, Any]] = []
    for fraction in fractions_tuple:
        subset = _evaluate_representation(
            features, ordered_indices, max_chunk_splats, fraction, aggregation=False
        )
        aggregation = _evaluate_representation(
            features, ordered_indices, max_chunk_splats, fraction, aggregation=True
        )
        levels.append(
            {
                "fraction": fraction,
                "subset": subset,
                "aggregation": aggregation,
                "delta": {
                    "position_rms_ratio_aggregation_over_subset": aggregation[
                        "position_rms"
                    ]
                    / max(float(subset["position_rms"]), 1.0e-30),
                },
            }
        )
    # This is a research recommendation, not an automatic profile change.  A
    # coarse aggregation is attractive only when it does not materially worsen
    # position and coverage error on the supplied fixture.
    acceptable = all(
        float(level["aggregation"]["position_rms"])
        <= 1.5 * max(float(level["subset"]["position_rms"]), 1.0e-30)
        and float(level["aggregation"]["coverage_histogram_error"])
        <= float(level["subset"]["coverage_histogram_error"]) + 0.10
        for level in levels
    )
    recommendation = {
        "decision": (
            "research_aggregation_as_optional_coarse_mode"
            if acceptable
            else "retain_nested_subset_for_v4_coarse_levels"
        ),
        "candidate_update": False,
        "reason": (
            "aggregation is within the spike thresholds"
            if acceptable
            else "aggregation exceeds one or more spike thresholds"
        ),
        "thresholds": {
            "position_rms_ratio_max": 1.5,
            "coverage_histogram_error_additive_max": 0.10,
        },
    }
    return {
        "schema": "gdgs.gaussian.coarse_quality_spike.v1",
        "source_profile": {
            "property_names": list(PROPERTY_NAMES),
            "property_count": SOURCE_FLOATS,
            "source_record_bytes": SOURCE_RECORD_BYTES,
            "activation": "sigmoid(opacity), exp(log-scale), normalized wxyz quaternion",
        },
        "chunking": {
            "order": "stable_3d_morton",
            "max_chunk_splats": max_chunk_splats,
            "grouping": "contiguous_chunk_local_morton_groups",
        },
        "aggregation_rule": {
            "center": "activated-opacity-weighted center",
            "covariance": "weighted mean source covariance plus weighted center scatter",
            "opacity": "1-product(1-activated_opacity)",
            "dc": "activated-opacity-weighted DC mean",
        },
        "levels": levels,
        "recommendation": recommendation,
    }


def make_fixture_records(count: int = 48) -> np.ndarray:
    """Create a deterministic small fixture for CLI and unit tests."""

    if count <= 0:
        raise CoarseQualityError("fixture count must be positive")
    records = np.zeros((count, SOURCE_FLOATS), dtype="<f4")
    index = np.arange(count, dtype=np.float32)
    records[:, 0] = (index * 1.37) % 11.0
    records[:, 1] = (index * 2.11) % 7.0
    records[:, 2] = (index * 0.173) % 5.0
    records[:, 6:9] = np.stack(
        (0.1 + index * 0.01, 0.2 + index * 0.02, 0.3 + index * 0.03), axis=1
    )
    records[:, 9] = -1.0 + 0.03 * index
    records[:, 10:13] = np.stack(
        (
            np.log(0.5 + 0.01 * index),
            np.log(0.7 + 0.005 * index),
            np.log(0.9 + 0.002 * index),
        ),
        axis=1,
    )
    angle = 0.02 * index
    records[:, 13] = np.cos(angle / 2.0)
    records[:, 14] = 0.0
    records[:, 15] = 0.0
    records[:, 16] = np.sin(angle / 2.0)
    return records


def _header_end(data: bytes) -> int:
    marker = b"end_header"
    marker_start = data.find(marker)
    if marker_start < 0:
        raise CoarseQualityError("PLY header is missing end_header")
    marker_end = marker_start + len(marker)
    newline_end = data.find(b"\n", marker_end)
    if newline_end < 0 or data[marker_end:newline_end].replace(b"\r", b""):
        raise CoarseQualityError("PLY end_header is malformed")
    return newline_end + 1


def load_fixture_ply(path: Path) -> np.ndarray:
    """Load only the locked small binary PLY profile for a quality report."""

    data = Path(path).read_bytes()
    header_bytes = _header_end(data)
    if header_bytes > MAX_HEADER_BYTES:
        raise CoarseQualityError("PLY header exceeds the quality-spike bound")
    try:
        header = data[:header_bytes].decode("ascii")
    except UnicodeDecodeError as error:
        raise CoarseQualityError("PLY header is not ASCII") from error
    lines = [line.rstrip("\r") for line in header.split("\n")]
    if not lines or lines[0] != "ply":
        raise CoarseQualityError("PLY magic mismatch")
    format_line = "format binary_little_endian 1.0"
    if format_line not in lines:
        raise CoarseQualityError("only binary_little_endian PLY 1.0 is supported")
    element_lines = [line.split() for line in lines if line.startswith("element ")]
    if len(element_lines) != 1 or len(element_lines[0]) != 3 or element_lines[0][1] != "vertex":
        raise CoarseQualityError("PLY must contain one vertex element")
    try:
        count = int(element_lines[0][2], 10)
    except ValueError as error:
        raise CoarseQualityError("PLY vertex count is not an integer") from error
    property_names = [
        parts[2]
        for parts in (line.split() for line in lines)
        if len(parts) == 3 and parts[0] == "property" and parts[1] == "float"
    ]
    if tuple(property_names) != PROPERTY_NAMES:
        raise CoarseQualityError("PLY does not match the exact 17-float profile")
    if count <= 0:
        raise CoarseQualityError("PLY vertex count must be positive")
    expected = header_bytes + count * SOURCE_RECORD_BYTES
    if len(data) != expected:
        raise CoarseQualityError("PLY payload length is inconsistent with its header")
    records = np.frombuffer(
        data, dtype=np.dtype("<f4"), count=count * SOURCE_FLOATS, offset=header_bytes
    ).reshape((count, SOURCE_FLOATS))
    # Copy so the returned fixture is not a read-only view into immutable bytes
    # when callers intentionally corrupt it to test fail-closed behavior.
    return np.array(records, dtype="<f4", copy=True)


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", nargs="?", type=Path, help="small binary PLY fixture")
    parser.add_argument(
        "--fixture-count",
        type=int,
        default=None,
        help="use an in-memory deterministic fixture instead of a PLY path",
    )
    parser.add_argument("--max-chunk-splats", type=int, default=64)
    return parser


def main(argv: Sequence[str] | None = None) -> int:
    args = _build_parser().parse_args(argv)
    try:
        if args.fixture_count is not None:
            if args.source is not None:
                raise CoarseQualityError("choose a PLY source or --fixture-count, not both")
            records = make_fixture_records(args.fixture_count)
        elif args.source is not None:
            records = load_fixture_ply(args.source)
        else:
            raise CoarseQualityError("provide a PLY fixture or --fixture-count")
        report = evaluate_quality(records, max_chunk_splats=args.max_chunk_splats)
    except (CoarseQualityError, OSError, ValueError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 2
    print(json.dumps(report, ensure_ascii=False, sort_keys=True, indent=2, allow_nan=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
