#pragma once

#include <gdspatial/gaussian/gaussian_renderer_budget.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial::gaussian {

inline constexpr std::size_t gaussian_device_arena_max_identity_bytes = 256;

enum class GaussianDeviceArenaResult : std::uint8_t {
    accepted,
    invalid_identity,
    invalid_budget_configuration,
    invalid_page_definition,
    invalid_staging_request,
    invalid_submission_id,
    arithmetic_overflow,
    page_exceeds_maximum,
    duplicate_conflict,
    unknown_page,
    unknown_staging_reservation,
    generation_mismatch,
    page_not_active,
    reference_owner_exists,
    reference_owner_missing,
    reference_still_live,
    budget_exceeded,
    quarantine_exceeded,
    arena_fragmented,
};

enum class GaussianArenaOwnerKind : std::uint8_t {
    world,
    view,
};

enum class GaussianArenaPageState : std::uint8_t {
    active,
    quarantined,
};

struct GaussianArenaPageIdentity final {
    std::string content_identity;
    std::string content_hash;
    std::uint32_t layout_version = 0;
    std::uint32_t shader_version = 0;

    [[nodiscard]] bool operator==(
        const GaussianArenaPageIdentity&) const noexcept = default;
    [[nodiscard]] bool operator<(
        const GaussianArenaPageIdentity& other) const noexcept;
};

struct GaussianArenaPageDefinition final {
    GaussianArenaPageIdentity identity;
    std::uint64_t unaligned_bytes = 0;
};

class GaussianArenaPageHandle final {
public:
    GaussianArenaPageHandle(
        std::uint64_t allocation_id,
        std::uint64_t generation,
        std::uint64_t byte_offset,
        std::uint64_t class_bytes,
        std::uint64_t unaligned_bytes,
        std::uint32_t size_class_index,
        GaussianArenaPageIdentity identity);

    [[nodiscard]] std::uint64_t allocation_id() const noexcept;
    [[nodiscard]] std::uint64_t generation() const noexcept;
    [[nodiscard]] std::uint64_t byte_offset() const noexcept;
    [[nodiscard]] std::uint64_t class_bytes() const noexcept;
    [[nodiscard]] std::uint64_t unaligned_bytes() const noexcept;
    [[nodiscard]] std::uint32_t size_class_index() const noexcept;
    [[nodiscard]] const GaussianArenaPageIdentity& identity()
        const noexcept;

private:
    std::uint64_t allocation_id_;
    std::uint64_t generation_;
    std::uint64_t byte_offset_;
    std::uint64_t class_bytes_;
    std::uint64_t unaligned_bytes_;
    std::uint32_t size_class_index_;
    GaussianArenaPageIdentity identity_;
};

struct GaussianArenaAdmissionResult final {
    GaussianDeviceArenaResult result =
        GaussianDeviceArenaResult::invalid_page_definition;
    std::shared_ptr<const GaussianArenaPageHandle> handle;

    [[nodiscard]] bool accepted() const noexcept;
};

struct GaussianArenaGroupPreflightResult final {
    GaussianDeviceArenaResult result =
        GaussianDeviceArenaResult::invalid_page_definition;
    std::uint64_t requested_page_count = 0;
    std::uint64_t incoming_page_count = 0;
    std::uint64_t incoming_class_bytes = 0;
    std::uint64_t projected_total_free_bytes = 0;
    std::uint64_t projected_largest_free_block_bytes = 0;

    [[nodiscard]] bool accepted() const noexcept;
};

struct GaussianArenaStagingReservation final {
    std::uint64_t token = 0;
    std::uint64_t byte_offset = 0;
    std::uint64_t aligned_bytes = 0;
};

struct GaussianArenaStagingResult final {
    GaussianDeviceArenaResult result =
        GaussianDeviceArenaResult::invalid_staging_request;
    GaussianArenaStagingReservation reservation;

    [[nodiscard]] bool accepted() const noexcept;
};

struct GaussianArenaCompletionResult final {
    GaussianDeviceArenaResult result =
        GaussianDeviceArenaResult::invalid_submission_id;
    std::uint64_t freed_pages = 0;
    std::uint64_t freed_bytes = 0;

    [[nodiscard]] bool accepted() const noexcept;
};

struct GaussianArenaPageSnapshot final {
    bool found = false;
    GaussianArenaPageState state = GaussianArenaPageState::active;
    std::shared_ptr<const GaussianArenaPageHandle> handle;
    std::uint64_t unaligned_bytes = 0;
    std::uint64_t class_bytes = 0;
    std::uint64_t world_reference_count = 0;
    std::uint64_t view_reference_count = 0;
    std::uint64_t last_gpu_submission_id = 0;
    std::uint64_t upload_count = 0;
    std::uint64_t upload_bytes = 0;
};

struct GaussianDeviceArenaSnapshot final {
    std::uint64_t resident_capacity_bytes = 0;
    std::uint64_t staging_capacity_bytes = 0;
    std::uint64_t quarantine_capacity_bytes = 0;
    std::uint32_t allocation_alignment_bytes = 0;
    std::uint32_t size_class_count = 0;

    std::uint64_t active_pages = 0;
    std::uint64_t quarantined_pages = 0;
    std::uint64_t active_bytes = 0;
    std::uint64_t quarantined_bytes = 0;
    std::uint64_t total_reference_count = 0;

    std::uint64_t total_free_bytes = 0;
    std::uint64_t largest_free_block_bytes = 0;
    std::uint64_t free_block_count = 0;
    std::uint32_t external_fragmentation_ratio_scaled = 0;
    std::uint32_t external_fragmentation_ratio_limit_scaled = 0;
    std::uint64_t fragmentation_threshold_breach_count = 0;
    bool fragmentation_threshold_breached = false;

    std::uint64_t allocation_count = 0;
    std::uint64_t retired_page_count = 0;
    std::uint64_t upload_count = 0;
    std::uint64_t upload_bytes = 0;
    std::uint64_t budget_rejection_count = 0;
    std::uint64_t fragmented_rejection_count = 0;
    std::uint64_t completion_watermark = 0;

    std::array<
        std::uint64_t,
        gaussian_renderer_budget_page_class_capacity>
        active_pages_per_class{};
    std::array<
        std::uint64_t,
        gaussian_renderer_budget_page_class_capacity>
        active_bytes_per_class{};

    std::uint64_t staging_committed_bytes = 0;
    std::uint64_t staging_peak_bytes = 0;
    std::uint64_t staging_reservation_count = 0;
    std::uint64_t staging_allocation_count = 0;
    std::uint64_t staging_free_bytes = 0;
    std::uint64_t staging_largest_free_block_bytes = 0;
    std::uint64_t staging_budget_rejection_count = 0;
    std::uint64_t staging_fragmented_rejection_count = 0;
};

struct GaussianDeviceArenaCreation;

[[nodiscard]] GaussianDeviceArenaCreation create_gaussian_device_arena(
    std::string device_identity,
    const GaussianRendererBudgetConfig& config);

class GaussianDeviceArena final {
public:
    ~GaussianDeviceArena();

    GaussianDeviceArena(const GaussianDeviceArena&) = delete;
    GaussianDeviceArena& operator=(const GaussianDeviceArena&) = delete;
    GaussianDeviceArena(GaussianDeviceArena&&) = delete;
    GaussianDeviceArena& operator=(GaussianDeviceArena&&) = delete;

    [[nodiscard]] std::string_view device_identity() const noexcept;
    [[nodiscard]] const GaussianRendererBudgetConfig& budget()
        const noexcept;

    [[nodiscard]] GaussianArenaAdmissionResult admit_page(
        const GaussianArenaPageDefinition& definition);
    // Simulates one complete candidate group against a private free-list
    // snapshot. It never allocates, relocates, compacts, or changes page
    // topology. A successful preflight can be followed immediately by the
    // corresponding admissions on the serialized render-thread owner.
    [[nodiscard]] GaussianArenaGroupPreflightResult preflight_pages(
        const std::vector<GaussianArenaPageDefinition>& definitions);
    [[nodiscard]] GaussianDeviceArenaResult add_reference(
        GaussianArenaOwnerKind owner_kind,
        std::string_view owner_identity,
        const std::shared_ptr<const GaussianArenaPageHandle>& handle);
    [[nodiscard]] GaussianDeviceArenaResult remove_reference(
        GaussianArenaOwnerKind owner_kind,
        std::string_view owner_identity,
        const std::shared_ptr<const GaussianArenaPageHandle>& handle);

    [[nodiscard]] GaussianDeviceArenaResult retire_page(
        const std::shared_ptr<const GaussianArenaPageHandle>& handle,
        std::uint64_t last_gpu_submission_id);
    // Rolls back an admitted page that never reached a GPU submission. This
    // path is only for physical allocation/upload setup failure; submitted
    // pages must use completion-based retirement.
    [[nodiscard]] GaussianDeviceArenaResult discard_unsubmitted_page(
        const std::shared_ptr<const GaussianArenaPageHandle>& handle);
    [[nodiscard]] GaussianArenaCompletionResult complete_retirements_up_to(
        std::uint64_t completed_submission_id);

    // Shutdown primitives (frozen lifecycle order):
    // invalidate_owner_generations before retire_pages_after_completion.
    [[nodiscard]] std::uint64_t clear_all_references() noexcept;
    // Retires every active page, draining quarantine at the completion
    // watermark between batches so the quarantine cap is never exceeded.
    // Requires references cleared first.
    [[nodiscard]] GaussianDeviceArenaResult retire_all_pages_for_shutdown(
        std::uint64_t last_gpu_submission_id,
        std::uint64_t completion_watermark);

    [[nodiscard]] GaussianArenaStagingResult allocate_staging(
        std::uint64_t unaligned_bytes);
    [[nodiscard]] GaussianDeviceArenaResult release_staging(
        std::uint64_t token);

    [[nodiscard]] GaussianArenaPageSnapshot page_snapshot(
        const GaussianArenaPageIdentity& identity) const;
    [[nodiscard]] GaussianDeviceArenaSnapshot snapshot() const noexcept;
    [[nodiscard]] bool empty() const noexcept;

private:
    friend struct GaussianDeviceArenaCreation;
    friend GaussianDeviceArenaCreation create_gaussian_device_arena(
        std::string device_identity,
        const GaussianRendererBudgetConfig& config);

    class Impl;
    explicit GaussianDeviceArena(std::unique_ptr<Impl> impl) noexcept;

    std::unique_ptr<Impl> impl_;
};

struct GaussianDeviceArenaCreation final {
    GaussianDeviceArenaResult result =
        GaussianDeviceArenaResult::invalid_budget_configuration;
    std::unique_ptr<GaussianDeviceArena> arena;

    [[nodiscard]] bool accepted() const noexcept;
};

[[nodiscard]] GaussianDeviceArenaCreation create_gaussian_device_arena(
    std::string device_identity,
    const GaussianRendererBudgetConfig& config);

[[nodiscard]] std::string_view gaussian_device_arena_result_name(
    GaussianDeviceArenaResult result) noexcept;

} // namespace gdspatial::gaussian
