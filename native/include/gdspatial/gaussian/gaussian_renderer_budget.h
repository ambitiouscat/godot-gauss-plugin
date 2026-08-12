#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace gdspatial::gaussian {

inline constexpr std::size_t gaussian_renderer_budget_required_field_count = 15;
inline constexpr std::size_t gaussian_renderer_budget_page_class_capacity = 11;
inline constexpr std::uint32_t gaussian_renderer_budget_ratio_scale = 1'000'000;

enum class GaussianRendererBudgetResult : std::uint8_t {
    accepted,
    missing_required_field,
    unknown_field,
    duplicate_field,
    auto_forbidden,
    invalid_number,
    zero_forbidden,
    invalid_relationship,
    invalid_page_size_classes,
    arithmetic_overflow,
};

struct GaussianRendererBudgetConfig final {
    std::uint64_t total_device_budget_bytes = 0;
    std::uint64_t resident_bytes = 0;
    std::uint64_t staging_bytes = 0;
    std::uint64_t upload_bytes_per_frame = 0;
    std::uint64_t overlap_pairs_per_view = 0;
    std::uint64_t sort_workspace_bytes_per_view = 0;
    std::uint64_t incremental_transition_workspace_bytes_per_view = 0;
    std::uint64_t transition_reserve_limit_bytes = 0;
    std::uint64_t quarantined_bytes = 0;
    std::uint64_t maximum_page_bytes = 0;
    std::uint32_t maximum_active_views = 0;
    std::uint32_t maximum_pending_uploads = 0;
    std::uint32_t allocation_alignment_bytes = 0;
    std::array<
        std::uint64_t,
        gaussian_renderer_budget_page_class_capacity>
        page_size_classes_bytes{};
    std::uint32_t page_size_class_count = 0;
    std::uint32_t external_fragmentation_ratio_limit_scaled = 0;

    [[nodiscard]] bool operator==(
        const GaussianRendererBudgetConfig&) const noexcept = default;
};

struct GaussianRendererBudgetField final {
    std::string_view name;
    std::string_view value;
};

struct GaussianRendererBudgetParseResult final {
    GaussianRendererBudgetResult result =
        GaussianRendererBudgetResult::invalid_number;
    GaussianRendererBudgetConfig config;
    std::string_view field;

    [[nodiscard]] bool accepted() const noexcept {
        return result == GaussianRendererBudgetResult::accepted;
    }
};

struct GaussianRendererBudgetContract final {
    std::string_view id;
    std::string_view policy_schema;
    std::string_view policy_status;
    std::string_view validation_basis;
    std::string_view required_fields;
    std::uint64_t required_device_memory_floor_bytes;
    bool public_classdb_api;
    bool auto_allowed;
    bool unknown_fields_allowed;
    bool implicit_budget_growth;
    bool transition_reserve_is_additional_physical_memory;
};

[[nodiscard]] const GaussianRendererBudgetConfig&
gaussian_renderer_reference_high_budget() noexcept;

[[nodiscard]] GaussianRendererBudgetResult validate_gaussian_renderer_budget(
    const GaussianRendererBudgetConfig& config) noexcept;

[[nodiscard]] GaussianRendererBudgetParseResult
parse_gaussian_renderer_budget(
    std::span<const GaussianRendererBudgetField> fields) noexcept;

[[nodiscard]] const GaussianRendererBudgetContract&
gaussian_renderer_budget_contract() noexcept;

[[nodiscard]] std::string_view gaussian_renderer_budget_result_name(
    GaussianRendererBudgetResult result) noexcept;

} // namespace gdspatial::gaussian
