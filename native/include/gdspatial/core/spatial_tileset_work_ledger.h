#pragma once

#include <gdspatial/core/bootstrap_lifecycle.h>
#include <gdspatial/core/spatial_tileset_lifecycle.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace gdspatial {

enum class SpatialTilesetWorkResult : std::uint8_t {
    configured,
    admitted,
    advanced,
    completed,
    cancelled,
    shutdown_started,
    drain_advanced,
    drained,
    already_configured,
    already_cancelled,
    already_stopping,
    invalid_owner,
    invalid_generation,
    invalid_tag,
    admission_closed,
    duplicate_content,
    serial_exhausted,
    not_found,
    ticket_mismatch,
    invalid_transition,
    drain_pending,
    invalid_state,
};

enum class SpatialTilesetDrainBarrier : std::uint8_t {
    none,
    worker,
    main,
    render,
    rendering_device_resource,
    drained,
};

struct SpatialTilesetWorkTicket final {
    SpatialTilesetOwnerId tileset_owner_id = 0;
    SpatialGeneration tileset_generation = 0;
    std::uint64_t serial = 0;
    WorkLane lane = WorkLane::worker;
    SpatialContentOwnerTag content;

    [[nodiscard]] bool valid() const noexcept;
};

struct SpatialTilesetWorkTransition final {
    SpatialTilesetWorkResult result = SpatialTilesetWorkResult::invalid_state;
    SpatialTilesetWorkTicket ticket;
    bool publication_allowed = false;
};

struct SpatialTilesetWorkSnapshot final {
    SpatialTilesetOwnerId tileset_owner_id = 0;
    SpatialGeneration tileset_generation = 0;
    bool configured = false;
    bool accepting_work = false;
    bool generation_invalidated = false;
    bool safe_to_release = false;
    SpatialTilesetDrainBarrier drain_barrier = SpatialTilesetDrainBarrier::none;
    std::array<std::size_t, 4> active_by_lane{};
    std::size_t active_work = 0;
    std::uint64_t admitted_work = 0;
    std::uint64_t advanced_work = 0;
    std::uint64_t completed_work = 0;
    std::uint64_t logical_cancellations = 0;
    std::uint64_t invalidated_work = 0;
    std::uint64_t suppressed_completions = 0;
    std::uint64_t rejected_callbacks = 0;
};

struct SpatialTilesetWorkLedgerIdentity final {
    std::string_view id;
    bool owns_threads = true;
    bool owns_payload_state = true;
};

// Tracks callback ownership through worker, main, render and RenderingDevice
// resource lanes. It intentionally does not own threads, payloads, Cesium
// selection state or a decoded-tile cache. The caller performs the actual work
// and must complete every admitted ticket before releasing the tileset owner.
class SpatialTilesetWorkLedger final {
public:
    explicit SpatialTilesetWorkLedger(SpatialTilesetOwnerId tileset_owner_id);

    SpatialTilesetWorkLedger(const SpatialTilesetWorkLedger&) = delete;
    SpatialTilesetWorkLedger& operator=(const SpatialTilesetWorkLedger&) = delete;

    [[nodiscard]] SpatialTilesetWorkResult configure_generation(
        SpatialGeneration tileset_generation);
    [[nodiscard]] SpatialTilesetWorkTransition admit_worker(
        const SpatialContentOwnerTag& content);
    [[nodiscard]] SpatialTilesetWorkTransition advance(
        const SpatialTilesetWorkTicket& ticket,
        WorkLane next_lane);
    [[nodiscard]] SpatialTilesetWorkResult complete(
        const SpatialTilesetWorkTicket& ticket);
    [[nodiscard]] SpatialTilesetWorkResult cancel_content(
        const SpatialContentOwnerTag& content);
    [[nodiscard]] SpatialTilesetWorkResult begin_shutdown(
        SpatialGeneration tileset_generation);
    [[nodiscard]] SpatialTilesetWorkResult advance_shutdown_barrier();
    [[nodiscard]] bool owns_ticket(const SpatialTilesetWorkTicket& ticket) const;
    // Advisory only. Publication must still use SpatialReadinessOverlay's
    // atomic generation transition; callers must not authorize publication
    // from a prior boolean observation.
    [[nodiscard]] bool accepts_publication(
        const SpatialTilesetWorkTicket& ticket) const;
    [[nodiscard]] SpatialTilesetWorkSnapshot snapshot() const;

private:
    struct ActiveWork final {
        SpatialContentOwnerTag content;
        WorkLane lane = WorkLane::worker;
        bool publication_allowed = true;
    };

    [[nodiscard]] static std::size_t lane_index(WorkLane lane) noexcept;
    [[nodiscard]] static bool is_next_lane(WorkLane current, WorkLane next) noexcept;
    [[nodiscard]] bool ticket_matches_locked(
        const SpatialTilesetWorkTicket& ticket,
        const ActiveWork& work) const noexcept;
    [[nodiscard]] SpatialTilesetWorkTicket make_ticket_locked(
        std::uint64_t serial,
        const ActiveWork& work) const noexcept;

    mutable std::mutex mutex_;
    SpatialTilesetOwnerId tileset_owner_id_ = 0;
    SpatialGeneration tileset_generation_ = 0;
    std::uint64_t next_serial_ = 1;
    bool accepting_work_ = false;
    bool generation_invalidated_ = false;
    SpatialTilesetDrainBarrier drain_barrier_ = SpatialTilesetDrainBarrier::none;
    std::array<std::size_t, 4> active_by_lane_{};
    std::unordered_map<std::uint64_t, ActiveWork> active_;
    std::uint64_t admitted_work_ = 0;
    std::uint64_t advanced_work_ = 0;
    std::uint64_t completed_work_ = 0;
    std::uint64_t logical_cancellations_ = 0;
    std::uint64_t invalidated_work_ = 0;
    std::uint64_t suppressed_completions_ = 0;
    std::uint64_t rejected_callbacks_ = 0;
};

[[nodiscard]] const SpatialTilesetWorkLedgerIdentity&
spatial_tileset_work_ledger_identity() noexcept;

} // namespace gdspatial
