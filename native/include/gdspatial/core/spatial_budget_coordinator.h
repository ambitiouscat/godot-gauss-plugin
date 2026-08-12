#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>

namespace gdspatial {

enum class SpatialBudgetCategory : std::uint8_t {
    physical_gpu,
    staging_upload,
    decoded_cpu,
    transition,
    view_workspace,
};

enum class SpatialBudgetFailureMode : std::uint8_t {
    throttle,
    deny_feature,
    fail_root,
};

enum class SpatialBudgetResult : std::uint8_t {
    accepted,
    shared,
    committed,
    retirement_started,
    released,
    cancelled,
    already_registered,
    throttled,
    feature_denied,
    budget_exceeded,
    invalid_configuration,
    invalid_owner,
    invalid_request,
    invalid_transition,
    identity_conflict,
    live_allocations,
    not_found,
};

struct SpatialBudgetConfig final {
    std::uint64_t device_gpu_bytes = 0;
    std::uint64_t device_staging_bytes = 0;
    std::uint64_t world_decoded_bytes = 0;
    std::uint64_t world_transition_bytes = 0;
    std::uint64_t view_workspace_bytes = 0;
    std::uint64_t cesium_maximum_cached_bytes = 0;
    std::uint32_t maximum_simultaneous_tile_loads = 0;
};

struct SpatialBudgetRequest final {
    SpatialBudgetCategory category = SpatialBudgetCategory::decoded_cpu;
    std::uint64_t owner_id = 0;
    std::uint64_t bytes = 0;
    SpatialBudgetFailureMode failure_mode = SpatialBudgetFailureMode::throttle;
    std::string_view accounting_identity;
};

struct SpatialBudgetTicket final {
    SpatialBudgetResult result = SpatialBudgetResult::invalid_request;
    std::uint64_t ticket_id = 0;
    bool shared_physical_allocation = false;
};

struct SpatialLoadAdmission final {
    SpatialBudgetResult result = SpatialBudgetResult::invalid_request;
    std::uint64_t token = 0;
};

struct SpatialBudgetTotals final {
    std::uint64_t configured = 0;
    std::uint64_t reserved = 0;
    std::uint64_t committed = 0;
    std::uint64_t pending_retirement = 0;
    std::uint64_t peak = 0;
};

struct SpatialWorldBudgetSnapshot final {
    std::uint64_t world_id = 0;
    SpatialBudgetTotals decoded;
    SpatialBudgetTotals transition;
    std::uint64_t view_count = 0;
};

struct SpatialViewBudgetSnapshot final {
    std::uint64_t view_id = 0;
    std::uint64_t world_id = 0;
    SpatialBudgetTotals workspace;
};

struct SpatialBudgetSnapshot final {
    std::uint64_t rendering_device_owner_id = 0;
    std::uint64_t process_raw_configured = 0;
    std::uint64_t process_raw_inflight = 0;
    std::uint64_t process_raw_peak = 0;
    SpatialBudgetTotals physical_gpu;
    SpatialBudgetTotals staging;
    std::uint64_t world_decoded_reserved = 0;
    std::uint64_t world_decoded_committed = 0;
    std::uint64_t world_decoded_pending_retirement = 0;
    std::uint64_t world_transition_reserved = 0;
    std::uint64_t world_transition_committed = 0;
    std::uint64_t world_transition_pending_retirement = 0;
    std::uint64_t view_workspace_reserved = 0;
    std::uint64_t view_workspace_committed = 0;
    std::uint64_t view_workspace_pending_retirement = 0;
    std::uint64_t registered_worlds = 0;
    std::uint64_t registered_views = 0;
    std::uint64_t active_tickets = 0;
    std::uint64_t shared_gpu_allocations = 0;
    std::uint64_t active_loads = 0;
};

struct SpatialBudgetContract final {
    std::string_view id;
    std::string_view hierarchy;
    std::string_view accounting_states;
    std::string_view cesium_option_fields;
    bool cesium_owns_tile_cpu_lifecycle;
    bool core_may_evict_required_tile;
    bool core_may_free_without_owner_retirement;
    bool physical_gpu_charged_once_per_device_identity;
};

class SpatialBudgetCoordinator final {
public:
    SpatialBudgetCoordinator(
        std::uint64_t rendering_device_owner_id,
        SpatialBudgetConfig config);
    ~SpatialBudgetCoordinator();

    SpatialBudgetCoordinator(const SpatialBudgetCoordinator&) = delete;
    SpatialBudgetCoordinator& operator=(const SpatialBudgetCoordinator&) = delete;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] const SpatialBudgetConfig& config() const noexcept;

    [[nodiscard]] SpatialBudgetResult register_world(std::uint64_t world_id);
    [[nodiscard]] SpatialBudgetResult register_view(
        std::uint64_t view_id,
        std::uint64_t world_id);
    [[nodiscard]] SpatialBudgetResult remove_view(std::uint64_t view_id);
    [[nodiscard]] SpatialBudgetResult remove_world(std::uint64_t world_id);

    [[nodiscard]] SpatialLoadAdmission begin_load();
    [[nodiscard]] SpatialBudgetResult finish_load(std::uint64_t token);

    [[nodiscard]] SpatialBudgetTicket reserve(const SpatialBudgetRequest& request);
    [[nodiscard]] SpatialBudgetResult commit(std::uint64_t ticket_id);
    [[nodiscard]] SpatialBudgetResult cancel(std::uint64_t ticket_id);
    [[nodiscard]] SpatialBudgetResult begin_retire(std::uint64_t ticket_id);
    [[nodiscard]] SpatialBudgetResult finish_retire(std::uint64_t ticket_id);

    [[nodiscard]] SpatialBudgetSnapshot snapshot() const;
    [[nodiscard]] std::optional<SpatialWorldBudgetSnapshot>
    world_snapshot(std::uint64_t world_id) const;
    [[nodiscard]] std::optional<SpatialViewBudgetSnapshot>
    view_snapshot(std::uint64_t view_id) const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] const SpatialBudgetContract& spatial_budget_contract() noexcept;

[[nodiscard]] std::string_view spatial_budget_result_name(
    SpatialBudgetResult result) noexcept;

} // namespace gdspatial
