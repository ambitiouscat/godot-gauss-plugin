#!/usr/bin/env python3
"""Deterministic admission oracle for hierarchical Gaussian chunks.

This module is deliberately a pure-Python candidate oracle.  It does not read
the renderer, allocate GPU resources, or partially admit a chunk.  A chunk is
always admitted at one complete cumulative LOD level.  Level zero is the
coarse representation and must be admitted before any upgrade is considered;
later upgrades are exposed one level at a time.

The physical and logical budgets follow the device contract:

``resident_bytes``
    Physical bytes are device-wide.  The selected resident bytes from every
    view are accumulated against one device ceiling.
``active_splats`` and ``projected_pairs``
    These are per-view budgets.  A pair capacity in one view is not spent by
    another view, although both views still spend the shared resident-byte
    budget.

``DeviceBudget`` explicitly carries the device resident-byte ceiling and a
per-view ``ViewBudget`` map.  ``ExistingReservation`` separately carries
existing device bytes and existing usage for each view.  Both are deducted
before the mandatory coarse cut is checked.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import math
from types import MappingProxyType
from typing import Any, Hashable, Iterable, Mapping


RESOURCE_FIELDS: tuple[str, ...] = (
    "resident_bytes",
    "active_splats",
    "projected_pairs",
)
VIEW_RESOURCE_FIELDS: tuple[str, ...] = ("active_splats", "projected_pairs")


class AdmissionError(ValueError):
    """Base class for invalid inputs or fail-closed admission decisions."""


class InvalidChunkError(AdmissionError):
    """Raised when a chunk does not have a valid contiguous LOD ladder."""


class ExistingReservationError(AdmissionError):
    """Raised when an existing reservation exceeds a corresponding budget."""


class MissingViewBudgetError(AdmissionError):
    """Raised when a chunk or reservation has no explicit view budget."""


class CoarseBudgetError(AdmissionError):
    """Raised when the mandatory coarse cut cannot fit available budgets."""

    def __init__(
        self,
        coarse_resident_bytes: int,
        coarse_by_view: Mapping[Hashable, "ViewUsage"],
        available: "DeviceBudget",
        overflow: tuple[str, ...],
    ) -> None:
        self.coarse_resident_bytes = coarse_resident_bytes
        self.coarse_by_view = MappingProxyType(dict(coarse_by_view))
        self.available = available
        self.overflow = overflow
        fields = ", ".join(overflow) if overflow else "unknown resource"
        super().__init__(
            "mandatory coarse chunk cut exceeds available budget: " + fields
        )


def _finite_number(value: Any, field: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise AdmissionError(f"{field} must be a number")
    result = float(value)
    if not math.isfinite(result):
        raise AdmissionError(f"{field} must be finite")
    return result


def _non_negative_integer(value: Any, field: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise AdmissionError(f"{field} must be a non-negative integer")
    if value < 0:
        raise AdmissionError(f"{field} must be a non-negative integer")
    return value


def _hashable(value: Hashable, field: str) -> None:
    try:
        hash(value)
    except TypeError as error:
        raise AdmissionError(f"{field} must be hashable") from error


@dataclass(frozen=True)
class ViewBudget:
    """Hard per-view limits for splats and projected pairs."""

    active_splats: int
    projected_pairs: int

    def __post_init__(self) -> None:
        for field in VIEW_RESOURCE_FIELDS:
            _non_negative_integer(getattr(self, field), field)


@dataclass(frozen=True)
class ViewUsage:
    """Per-view usage or reservation; resident bytes are device-wide."""

    active_splats: int = 0
    projected_pairs: int = 0

    def __post_init__(self) -> None:
        for field in VIEW_RESOURCE_FIELDS:
            _non_negative_integer(getattr(self, field), field)

    def __add__(self, other: "ViewUsage") -> "ViewUsage":
        return ViewUsage(
            active_splats=self.active_splats + other.active_splats,
            projected_pairs=self.projected_pairs + other.projected_pairs,
        )

    def __sub__(self, other: "ViewUsage") -> "ViewUsage":
        values = {
            field: getattr(self, field) - getattr(other, field)
            for field in VIEW_RESOURCE_FIELDS
        }
        if any(value < 0 for value in values.values()):
            raise AdmissionError("view usage subtraction would become negative")
        return ViewUsage(**values)

    def exceeds(self, budget: ViewBudget) -> tuple[str, ...]:
        return tuple(
            field
            for field in VIEW_RESOURCE_FIELDS
            if getattr(self, field) > getattr(budget, field)
        )


@dataclass(frozen=True)
class DeviceBudget:
    """One device-byte ceiling plus explicit per-view logical budgets."""

    device_resident_bytes: int
    view_budgets: Mapping[Hashable, ViewBudget]

    def __post_init__(self) -> None:
        _non_negative_integer(self.device_resident_bytes, "device_resident_bytes")
        normalized: dict[Hashable, ViewBudget] = {}
        for view_id, view_budget in self.view_budgets.items():
            _hashable(view_id, "view_id")
            if not isinstance(view_budget, ViewBudget):
                raise AdmissionError("view_budgets must contain ViewBudget values")
            if view_id in normalized:
                raise AdmissionError(f"duplicate view budget: {view_id!r}")
            normalized[view_id] = view_budget
        object.__setattr__(self, "view_budgets", MappingProxyType(normalized))

    @property
    def resident_bytes(self) -> int:
        """Compatibility/readability alias for the device-wide ceiling."""

        return self.device_resident_bytes


Budget = DeviceBudget


@dataclass(frozen=True)
class ExistingReservation:
    """Existing shared-device bytes and existing per-view logical usage."""

    device_resident_bytes: int = 0
    per_view: Mapping[Hashable, ViewUsage] = field(default_factory=dict)

    def __post_init__(self) -> None:
        _non_negative_integer(self.device_resident_bytes, "device_resident_bytes")
        normalized: dict[Hashable, ViewUsage] = {}
        for view_id, usage in self.per_view.items():
            _hashable(view_id, "view_id")
            if not isinstance(usage, ViewUsage):
                raise AdmissionError("per_view must contain ViewUsage values")
            if view_id in normalized:
                raise AdmissionError(f"duplicate view reservation: {view_id!r}")
            normalized[view_id] = usage
        object.__setattr__(self, "per_view", MappingProxyType(normalized))

    @property
    def resident_bytes(self) -> int:
        """Compatibility/readability alias for the device-wide reservation."""

        return self.device_resident_bytes


Reservation = ExistingReservation


@dataclass(frozen=True)
class DeviceUsage:
    """Aggregate device bytes plus per-view logical usage."""

    device_resident_bytes: int
    per_view: Mapping[Hashable, ViewUsage]

    def __post_init__(self) -> None:
        _non_negative_integer(self.device_resident_bytes, "device_resident_bytes")
        normalized: dict[Hashable, ViewUsage] = {}
        for view_id, usage in self.per_view.items():
            _hashable(view_id, "view_id")
            if not isinstance(usage, ViewUsage):
                raise AdmissionError("per_view must contain ViewUsage values")
            normalized[view_id] = usage
        object.__setattr__(self, "per_view", MappingProxyType(normalized))

    @property
    def resident_bytes(self) -> int:
        """Compatibility/readability alias for aggregate device bytes."""

        return self.device_resident_bytes


@dataclass(frozen=True)
class ChunkUsage:
    """Cumulative resource usage for one complete chunk level."""

    resident_bytes: int
    active_splats: int
    projected_pairs: int

    def __post_init__(self) -> None:
        for field in RESOURCE_FIELDS:
            _non_negative_integer(getattr(self, field), field)

    def __sub__(self, other: "ChunkUsage") -> "ChunkUsage":
        values = {
            field: getattr(self, field) - getattr(other, field)
            for field in RESOURCE_FIELDS
        }
        if any(value < 0 for value in values.values()):
            raise AdmissionError("chunk usage subtraction would become negative")
        return ChunkUsage(**values)


ResourceUsage = ChunkUsage


@dataclass(frozen=True)
class ChunkLevel:
    """One complete cumulative LOD level for a chunk.

    Levels must be numbered from zero (coarse) without gaps.  Resource values
    are cumulative for the whole chunk, not deltas from the previous level.
    Resident bytes are charged to the shared device; the other two counters
    are charged to the chunk's ``view_id`` budget.
    """

    level: int
    resident_bytes: int
    active_splats: int
    projected_pairs: int
    priority: float
    error: float

    def __post_init__(self) -> None:
        _non_negative_integer(self.level, "level")
        for field in RESOURCE_FIELDS:
            _non_negative_integer(getattr(self, field), field)
        _finite_number(self.priority, "priority")
        _finite_number(self.error, "error")
        if self.error < 0:
            raise AdmissionError("error must be non-negative")

    @property
    def resources(self) -> ChunkUsage:
        return ChunkUsage(
            resident_bytes=self.resident_bytes,
            active_splats=self.active_splats,
            projected_pairs=self.projected_pairs,
        )


Level = ChunkLevel


@dataclass(frozen=True)
class ChunkSpec:
    """A chunk and its complete, contiguous coarse-to-fine LOD ladder."""

    chunk_id: Hashable
    levels: tuple[ChunkLevel, ...]
    view_id: Hashable = "default"

    def __post_init__(self) -> None:
        try:
            normalized_levels = tuple(self.levels)
        except TypeError as error:
            raise InvalidChunkError("levels must be an iterable") from error
        object.__setattr__(self, "levels", normalized_levels)
        try:
            hash(self.chunk_id)
            hash(self.view_id)
        except TypeError as error:
            raise InvalidChunkError("chunk_id and view_id must be hashable") from error
        if not self.levels:
            raise InvalidChunkError(f"chunk {self.chunk_id!r} has no LOD levels")
        if any(not isinstance(level, ChunkLevel) for level in self.levels):
            raise InvalidChunkError("levels must contain ChunkLevel values")
        ordered = tuple(sorted(self.levels, key=lambda level: level.level))
        if ordered != self.levels:
            raise InvalidChunkError(
                f"chunk {self.chunk_id!r} levels must be ordered by level"
            )
        expected = tuple(range(len(self.levels)))
        actual = tuple(level.level for level in self.levels)
        if actual != expected:
            raise InvalidChunkError(
                f"chunk {self.chunk_id!r} LOD levels must be contiguous from zero"
            )
        for previous, current in zip(self.levels, self.levels[1:]):
            for field in RESOURCE_FIELDS:
                if getattr(current, field) < getattr(previous, field):
                    raise InvalidChunkError(
                        f"chunk {self.chunk_id!r} {field} decreases between "
                        f"levels {previous.level} and {current.level}"
                    )

    @property
    def identity(self) -> tuple[Hashable, Hashable]:
        return self.view_id, self.chunk_id


Chunk = ChunkSpec


@dataclass(frozen=True)
class SelectedChunk:
    """The complete level selected for one chunk."""

    chunk_id: Hashable
    view_id: Hashable
    selected_level: ChunkLevel

    @property
    def level(self) -> int:
        return self.selected_level.level

    @property
    def resources(self) -> ChunkUsage:
        return self.selected_level.resources


@dataclass(frozen=True)
class UpgradeDecision:
    """One deterministic attempt at the next level of a chunk."""

    chunk_id: Hashable
    view_id: Hashable
    from_level: int
    to_level: int
    priority: float
    error: float
    delta: ChunkUsage
    admitted: bool
    denial_reasons: tuple[str, ...] = ()


@dataclass(frozen=True)
class AdmissionResult:
    """The immutable result of a complete-chunk admission pass."""

    selected: tuple[SelectedChunk, ...]
    denials: tuple[UpgradeDecision, ...]
    decisions: tuple[UpgradeDecision, ...]
    existing_reservation: ExistingReservation
    available_budget: DeviceBudget
    selected_usage: DeviceUsage
    device_usage: DeviceUsage
    remaining_budget: DeviceBudget

    @property
    def selected_levels(self) -> dict[Hashable, int]:
        """Return selected levels keyed by chunk id for single-view tests."""

        return {entry.chunk_id: entry.level for entry in self.selected}

    @property
    def selected_by_identity(self) -> dict[tuple[Hashable, Hashable], SelectedChunk]:
        return {
            (entry.view_id, entry.chunk_id): entry for entry in self.selected
        }

    @property
    def decision_order(self) -> tuple[tuple[Hashable, int], ...]:
        return tuple(
            (decision.chunk_id, decision.to_level) for decision in self.decisions
        )


def _stable_key(value: Hashable) -> tuple[Any, ...]:
    """Make heterogeneous but hashable IDs deterministic without comparison errors."""

    if isinstance(value, bool):
        return (0, int(value))
    if isinstance(value, int):
        return (0, value)
    if isinstance(value, float):
        return (1, value)
    if isinstance(value, str):
        return (2, value)
    return (3, type(value).__module__, type(value).__qualname__, repr(value))


def _candidate_key(chunk: ChunkSpec, level: ChunkLevel) -> tuple[Any, ...]:
    # Priority is descending; chunk_id and level are stable tie-breakers.
    # view_id is only the final disambiguator when two views share a chunk ID.
    return (
        -float(level.priority),
        _stable_key(chunk.chunk_id),
        level.level,
        _stable_key(chunk.view_id),
    )


def _normalize_mapping(
    values: Mapping[Hashable, Any],
    value_type: type[Any],
    field: str,
) -> MappingProxyType:
    normalized: dict[Hashable, Any] = {}
    for key, value in values.items():
        _hashable(key, "view_id")
        if not isinstance(value, value_type):
            raise AdmissionError(f"{field} must contain {value_type.__name__} values")
        if key in normalized:
            raise AdmissionError(f"duplicate {field} key: {key!r}")
        normalized[key] = value
    return MappingProxyType(normalized)


def _coerce_budget(value: DeviceBudget | Mapping[str, Any]) -> DeviceBudget:
    if isinstance(value, DeviceBudget):
        return value
    if isinstance(value, Mapping):
        try:
            return DeviceBudget(
                device_resident_bytes=value["device_resident_bytes"],
                view_budgets=value["view_budgets"],
            )
        except (KeyError, TypeError) as error:
            raise AdmissionError("invalid device budget mapping") from error
    raise AdmissionError("budget must be DeviceBudget or mapping")


def _coerce_reservation(
    value: ExistingReservation | Mapping[str, Any] | None,
) -> ExistingReservation:
    if value is None:
        return ExistingReservation()
    if isinstance(value, ExistingReservation):
        return value
    if isinstance(value, Mapping):
        try:
            return ExistingReservation(
                device_resident_bytes=value.get("device_resident_bytes", 0),
                per_view=value.get("per_view", {}),
            )
        except (AttributeError, TypeError) as error:
            raise AdmissionError("invalid existing reservation mapping") from error
    raise AdmissionError(
        "existing_reservation must be ExistingReservation or mapping"
    )


def _subtract_view_budgets(
    budgets: Mapping[Hashable, ViewBudget],
    reservation: Mapping[Hashable, ViewUsage],
) -> MappingProxyType:
    for view_id in reservation:
        if view_id not in budgets:
            raise MissingViewBudgetError(
                f"existing reservation has no budget for view {view_id!r}"
            )
    available: dict[Hashable, ViewBudget] = {}
    for view_id, budget in budgets.items():
        reserved = reservation.get(view_id, ViewUsage())
        values = {
            field: getattr(budget, field) - getattr(reserved, field)
            for field in VIEW_RESOURCE_FIELDS
        }
        if any(value < 0 for value in values.values()):
            raise ExistingReservationError(
                f"existing reservation exceeds view budget for {view_id!r}"
            )
        available[view_id] = ViewBudget(**values)
    return MappingProxyType(available)


def _sum_view_usage(
    target: dict[Hashable, ViewUsage],
    view_id: Hashable,
    usage: ViewUsage,
) -> None:
    target[view_id] = target.get(view_id, ViewUsage()) + usage


def _coarse_overflow(
    resident_bytes: int,
    by_view: Mapping[Hashable, ViewUsage],
    available: DeviceBudget,
) -> tuple[str, ...]:
    overflow: list[str] = []
    if resident_bytes > available.resident_bytes:
        overflow.append("device.resident_bytes")
    for view_id in sorted(by_view, key=_stable_key):
        view_usage = by_view[view_id]
        view_budget = available.view_budgets[view_id]
        for field in view_usage.exceeds(view_budget):
            overflow.append(f"view[{view_id!r}].{field}")
    return tuple(overflow)


def admit_chunks(
    chunks: Iterable[ChunkSpec],
    budget: DeviceBudget | Mapping[str, Any],
    *,
    existing_reservation: ExistingReservation | Mapping[str, Any] | None = None,
) -> AdmissionResult:
    """Select a deterministic complete chunk cut under device/view budgets.

    All chunks first take level zero.  If that mandatory coarse cut fits after
    subtracting ``existing_reservation`` from the device-byte ceiling and each
    view budget, the oracle repeatedly considers only the next level of each
    chunk.  The eligible frontier is ordered by priority descending, then
    ``chunk_id`` and level, and finally ``view_id`` to disambiguate a shared
    chunk ID.  A denied upgrade is terminal for that chunk during this pass, so
    a higher level can never leap over it.

    Resident bytes are checked against the one shared device ceiling.  Splat
    and projected-pair deltas are checked only against the candidate chunk's
    view budget, allowing two views to consume their own pair capacities while
    still competing for device physical bytes.
    """

    device_budget = _coerce_budget(budget)
    reservation = _coerce_reservation(existing_reservation)
    if reservation.device_resident_bytes > device_budget.device_resident_bytes:
        raise ExistingReservationError(
            "existing device resident-byte reservation exceeds device budget"
        )
    available_device_bytes = (
        device_budget.device_resident_bytes - reservation.device_resident_bytes
    )
    available_views = _subtract_view_budgets(
        device_budget.view_budgets,
        reservation.per_view,
    )
    available_budget = DeviceBudget(
        device_resident_bytes=available_device_bytes,
        view_budgets=available_views,
    )

    normalized = tuple(chunks)
    by_identity: dict[tuple[Hashable, Hashable], ChunkSpec] = {}
    for chunk in normalized:
        if not isinstance(chunk, ChunkSpec):
            raise InvalidChunkError("chunks must contain ChunkSpec values")
        if chunk.view_id not in device_budget.view_budgets:
            raise MissingViewBudgetError(
                f"chunk {chunk.chunk_id!r} has no budget for view {chunk.view_id!r}"
            )
        if chunk.identity in by_identity:
            raise InvalidChunkError(f"duplicate chunk identity: {chunk.identity!r}")
        by_identity[chunk.identity] = chunk
    ordered_chunks = tuple(
        sorted(
            normalized,
            key=lambda chunk: (_stable_key(chunk.chunk_id), _stable_key(chunk.view_id)),
        )
    )

    selected_levels: dict[tuple[Hashable, Hashable], ChunkLevel] = {
        chunk.identity: chunk.levels[0] for chunk in ordered_chunks
    }
    coarse_resident_bytes = sum(
        level.resident_bytes for level in selected_levels.values()
    )
    coarse_by_view: dict[Hashable, ViewUsage] = {}
    for chunk in ordered_chunks:
        level = selected_levels[chunk.identity]
        _sum_view_usage(
            coarse_by_view,
            chunk.view_id,
            ViewUsage(level.active_splats, level.projected_pairs),
        )
    coarse_overflow = _coarse_overflow(
        coarse_resident_bytes,
        coarse_by_view,
        available_budget,
    )
    if coarse_overflow:
        raise CoarseBudgetError(
            coarse_resident_bytes,
            coarse_by_view,
            available_budget,
            coarse_overflow,
        )

    # The frontier stores the next level index for each chunk.  A frontier
    # entry is removed permanently on denial, which preserves the old level.
    frontier: dict[tuple[Hashable, Hashable], int] = {
        chunk.identity: 1
        for chunk in ordered_chunks
        if len(chunk.levels) > 1
    }
    selected_resident_bytes = coarse_resident_bytes
    selected_by_view = dict(coarse_by_view)
    decisions: list[UpgradeDecision] = []

    while frontier:
        candidate_identity, level_index = min(
            frontier.items(),
            key=lambda item: _candidate_key(
                by_identity[item[0]], by_identity[item[0]].levels[item[1]]
            ),
        )
        chunk = by_identity[candidate_identity]
        candidate = chunk.levels[level_index]
        previous = selected_levels[candidate_identity]
        delta = candidate.resources - previous.resources
        projected_resident = selected_resident_bytes + delta.resident_bytes
        current_view_usage = selected_by_view.get(chunk.view_id, ViewUsage())
        projected_view = current_view_usage + ViewUsage(
            delta.active_splats,
            delta.projected_pairs,
        )
        denial_reasons: list[str] = []
        if (
            reservation.device_resident_bytes + projected_resident
            > device_budget.device_resident_bytes
        ):
            denial_reasons.append("device.resident_bytes")
        view_budget = device_budget.view_budgets[chunk.view_id]
        view_reservation = reservation.per_view.get(chunk.view_id, ViewUsage())
        if view_reservation.active_splats + projected_view.active_splats > view_budget.active_splats:
            denial_reasons.append(f"view[{chunk.view_id!r}].active_splats")
        if view_reservation.projected_pairs + projected_view.projected_pairs > view_budget.projected_pairs:
            denial_reasons.append(f"view[{chunk.view_id!r}].projected_pairs")
        admitted = not denial_reasons
        decision = UpgradeDecision(
            chunk_id=chunk.chunk_id,
            view_id=chunk.view_id,
            from_level=previous.level,
            to_level=candidate.level,
            priority=candidate.priority,
            error=candidate.error,
            delta=delta,
            admitted=admitted,
            denial_reasons=tuple(denial_reasons),
        )
        decisions.append(decision)
        del frontier[candidate_identity]
        if not admitted:
            continue
        selected_levels[candidate_identity] = candidate
        selected_resident_bytes = projected_resident
        selected_by_view[chunk.view_id] = projected_view
        if level_index + 1 < len(chunk.levels):
            frontier[candidate_identity] = level_index + 1

    selected = tuple(
        SelectedChunk(
            chunk_id=chunk.chunk_id,
            view_id=chunk.view_id,
            selected_level=selected_levels[chunk.identity],
        )
        for chunk in ordered_chunks
    )
    selected_usage = DeviceUsage(selected_resident_bytes, selected_by_view)
    device_by_view: dict[Hashable, ViewUsage] = dict(reservation.per_view)
    for view_id, usage in selected_by_view.items():
        _sum_view_usage(device_by_view, view_id, usage)
    device_usage = DeviceUsage(
        reservation.device_resident_bytes + selected_resident_bytes,
        device_by_view,
    )
    remaining_views = _subtract_view_budgets(
        device_budget.view_budgets,
        device_by_view,
    )
    remaining_budget = DeviceBudget(
        device_budget.device_resident_bytes - device_usage.device_resident_bytes,
        remaining_views,
    )
    denials = tuple(decision for decision in decisions if not decision.admitted)
    return AdmissionResult(
        selected=selected,
        denials=denials,
        decisions=tuple(decisions),
        existing_reservation=reservation,
        available_budget=available_budget,
        selected_usage=selected_usage,
        device_usage=device_usage,
        remaining_budget=remaining_budget,
    )


def select_chunks(
    chunks: Iterable[ChunkSpec],
    budget: DeviceBudget | Mapping[str, Any],
    *,
    existing_reservation: ExistingReservation | Mapping[str, Any] | None = None,
) -> AdmissionResult:
    """Spelling for callers that treat the oracle as a chunk selector."""

    return admit_chunks(
        chunks,
        budget,
        existing_reservation=existing_reservation,
    )


__all__ = [
    "AdmissionError",
    "AdmissionResult",
    "Budget",
    "Chunk",
    "ChunkLevel",
    "ChunkSpec",
    "ChunkUsage",
    "CoarseBudgetError",
    "DeviceBudget",
    "DeviceUsage",
    "ExistingReservation",
    "ExistingReservationError",
    "InvalidChunkError",
    "Level",
    "MissingViewBudgetError",
    "Reservation",
    "ResourceUsage",
    "SelectedChunk",
    "UpgradeDecision",
    "ViewBudget",
    "ViewUsage",
    "admit_chunks",
    "select_chunks",
]
