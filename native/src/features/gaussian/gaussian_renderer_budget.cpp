#include <gdspatial/gaussian/gaussian_renderer_budget.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <string_view>

namespace gdspatial::gaussian {
namespace {

enum class FieldIndex : std::size_t {
    total_device_budget_bytes,
    resident_bytes,
    staging_bytes,
    upload_bytes_per_frame,
    overlap_pairs_per_view,
    sort_workspace_bytes_per_view,
    incremental_transition_workspace_bytes_per_view,
    transition_reserve_limit_bytes,
    quarantined_bytes,
    maximum_page_bytes,
    maximum_active_views,
    maximum_pending_uploads,
    allocation_alignment_bytes,
    page_size_classes_bytes,
    external_fragmentation_ratio_limit,
    count,
};

constexpr std::array<std::string_view, gaussian_renderer_budget_required_field_count>
    required_fields = {
        "total_device_budget_bytes",
        "resident_bytes",
        "staging_bytes",
        "upload_bytes_per_frame",
        "overlap_pairs_per_view",
        "sort_workspace_bytes_per_view",
        "incremental_transition_workspace_bytes_per_view",
        "transition_reserve_limit_bytes",
        "quarantined_bytes",
        "maximum_page_bytes",
        "maximum_active_views",
        "maximum_pending_uploads",
        "allocation_alignment_bytes",
        "page_size_classes_bytes",
        "external_fragmentation_ratio_limit",
};

static_assert(
    static_cast<std::size_t>(FieldIndex::count) == required_fields.size());

[[nodiscard]] bool checked_add(
    std::uint64_t left,
    std::uint64_t right,
    std::uint64_t& result) noexcept {
    if (left > std::numeric_limits<std::uint64_t>::max() - right) {
        return false;
    }
    result = left + right;
    return true;
}

[[nodiscard]] bool checked_multiply(
    std::uint64_t left,
    std::uint64_t right,
    std::uint64_t& result) noexcept {
    if (left != 0 &&
        right > std::numeric_limits<std::uint64_t>::max() / left) {
        return false;
    }
    result = left * right;
    return true;
}

[[nodiscard]] bool is_power_of_two(std::uint64_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

[[nodiscard]] bool parse_u64(
    std::string_view value,
    std::uint64_t& parsed) noexcept {
    if (value.empty()) {
        return false;
    }
    const char* const begin = value.data();
    const char* const end = begin + value.size();
    const std::from_chars_result result =
        std::from_chars(begin, end, parsed, 10);
    return result.ec == std::errc{} && result.ptr == end;
}

[[nodiscard]] bool parse_ratio_scaled(
    std::string_view value,
    std::uint32_t& parsed) noexcept {
    constexpr std::size_t maximum_fraction_digits = 6;
    if (value.size() < 3 || value[0] != '0' || value[1] != '.') {
        return false;
    }
    const std::string_view fraction = value.substr(2);
    if (fraction.empty() || fraction.size() > maximum_fraction_digits) {
        return false;
    }

    std::uint32_t accumulator = 0;
    for (const char character : fraction) {
        if (character < '0' || character > '9') {
            return false;
        }
        accumulator =
            accumulator * 10 + static_cast<std::uint32_t>(character - '0');
    }
    for (std::size_t index = fraction.size();
         index < maximum_fraction_digits;
         ++index) {
        accumulator *= 10;
    }
    parsed = accumulator;
    return true;
}

[[nodiscard]] bool parse_page_classes(
    std::string_view value,
    GaussianRendererBudgetConfig& config) noexcept {
    if (value.empty()) {
        return false;
    }

    std::size_t offset = 0;
    std::uint32_t count = 0;
    while (offset < value.size()) {
        if (count >= gaussian_renderer_budget_page_class_capacity) {
            return false;
        }
        const std::size_t comma = value.find(',', offset);
        const std::size_t end =
            comma == std::string_view::npos ? value.size() : comma;
        if (end == offset) {
            return false;
        }
        std::uint64_t parsed = 0;
        if (!parse_u64(value.substr(offset, end - offset), parsed) ||
            parsed == 0) {
            return false;
        }
        config.page_size_classes_bytes[count++] = parsed;
        if (comma == std::string_view::npos) {
            offset = value.size();
        } else {
            offset = comma + 1;
            if (offset == value.size()) {
                return false;
            }
        }
    }
    config.page_size_class_count = count;
    return count != 0;
}

[[nodiscard]] std::size_t field_index(std::string_view name) noexcept {
    const auto found =
        std::find(required_fields.begin(), required_fields.end(), name);
    return found == required_fields.end()
               ? required_fields.size()
               : static_cast<std::size_t>(
                     std::distance(required_fields.begin(), found));
}

[[nodiscard]] GaussianRendererBudgetParseResult failure(
    GaussianRendererBudgetResult result,
    std::string_view field) noexcept {
    return {result, {}, field};
}

[[nodiscard]] GaussianRendererBudgetResult validate_page_classes(
    const GaussianRendererBudgetConfig& config) noexcept {
    if (config.page_size_class_count == 0 ||
        config.page_size_class_count >
            gaussian_renderer_budget_page_class_capacity ||
        !is_power_of_two(config.allocation_alignment_bytes)) {
        return GaussianRendererBudgetResult::invalid_page_size_classes;
    }

    std::uint64_t previous = 0;
    for (std::uint32_t index = 0;
         index < config.page_size_class_count;
         ++index) {
        const std::uint64_t page_class =
            config.page_size_classes_bytes[index];
        if (!is_power_of_two(page_class) || page_class <= previous ||
            page_class % config.allocation_alignment_bytes != 0) {
            return GaussianRendererBudgetResult::invalid_page_size_classes;
        }
        previous = page_class;
    }
    if (previous != config.maximum_page_bytes) {
        return GaussianRendererBudgetResult::invalid_page_size_classes;
    }
    for (std::size_t index = config.page_size_class_count;
         index < config.page_size_classes_bytes.size();
         ++index) {
        if (config.page_size_classes_bytes[index] != 0) {
            return GaussianRendererBudgetResult::invalid_page_size_classes;
        }
    }
    return GaussianRendererBudgetResult::accepted;
}

} // namespace

const GaussianRendererBudgetConfig&
gaussian_renderer_reference_high_budget() noexcept {
    static constexpr GaussianRendererBudgetConfig config{
        6'442'450'944,
        3'221'225'472,
        268'435'456,
        67'108'864,
        8'388'608,
        536'870'912,
        16'777'216,
        1'073'741'824,
        536'870'912,
        268'435'456,
        2,
        16,
        256,
        {
            262'144,
            524'288,
            1'048'576,
            2'097'152,
            4'194'304,
            8'388'608,
            16'777'216,
            33'554'432,
            67'108'864,
            134'217'728,
            268'435'456,
        },
        11,
        500'000,
    };
    return config;
}

GaussianRendererBudgetResult validate_gaussian_renderer_budget(
    const GaussianRendererBudgetConfig& config) noexcept {
    if (config.total_device_budget_bytes == 0 || config.resident_bytes == 0 ||
        config.staging_bytes == 0 || config.upload_bytes_per_frame == 0 ||
        config.overlap_pairs_per_view == 0 ||
        config.sort_workspace_bytes_per_view == 0 ||
        config.incremental_transition_workspace_bytes_per_view == 0 ||
        config.transition_reserve_limit_bytes == 0 ||
        config.quarantined_bytes == 0 || config.maximum_page_bytes == 0 ||
        config.maximum_active_views == 0 ||
        config.maximum_pending_uploads == 0 ||
        config.allocation_alignment_bytes == 0 ||
        config.external_fragmentation_ratio_limit_scaled == 0) {
        return GaussianRendererBudgetResult::zero_forbidden;
    }
    if (config.external_fragmentation_ratio_limit_scaled >=
        gaussian_renderer_budget_ratio_scale) {
        return GaussianRendererBudgetResult::invalid_relationship;
    }

    const GaussianRendererBudgetResult page_class_result =
        validate_page_classes(config);
    if (page_class_result != GaussianRendererBudgetResult::accepted) {
        return page_class_result;
    }

    if (config.upload_bytes_per_frame > config.staging_bytes ||
        config.maximum_page_bytes > config.staging_bytes ||
        config.maximum_page_bytes > config.resident_bytes ||
        config.transition_reserve_limit_bytes >
            config.total_device_budget_bytes) {
        return GaussianRendererBudgetResult::invalid_relationship;
    }

    std::uint64_t all_view_workspace = 0;
    std::uint64_t incremental_transition_workspace = 0;
    if (!checked_multiply(
            config.maximum_active_views,
            config.sort_workspace_bytes_per_view,
            all_view_workspace) ||
        !checked_multiply(
            config.maximum_active_views,
            config.incremental_transition_workspace_bytes_per_view,
            incremental_transition_workspace)) {
        return GaussianRendererBudgetResult::arithmetic_overflow;
    }
    if (incremental_transition_workspace >
        config.transition_reserve_limit_bytes) {
        return GaussianRendererBudgetResult::invalid_relationship;
    }

    std::uint64_t subtotal = 0;
    if (!checked_add(config.resident_bytes, config.staging_bytes, subtotal) ||
        !checked_add(subtotal, all_view_workspace, subtotal) ||
        !checked_add(subtotal, config.quarantined_bytes, subtotal)) {
        return GaussianRendererBudgetResult::arithmetic_overflow;
    }
    if (subtotal > config.total_device_budget_bytes) {
        return GaussianRendererBudgetResult::invalid_relationship;
    }
    return GaussianRendererBudgetResult::accepted;
}

GaussianRendererBudgetParseResult parse_gaussian_renderer_budget(
    std::span<const GaussianRendererBudgetField> fields) noexcept {
    std::array<bool, gaussian_renderer_budget_required_field_count> seen{};
    GaussianRendererBudgetConfig config;

    for (const GaussianRendererBudgetField& field : fields) {
        const std::size_t index = field_index(field.name);
        if (index == required_fields.size()) {
            return failure(
                GaussianRendererBudgetResult::unknown_field, field.name);
        }
        if (seen[index]) {
            return failure(
                GaussianRendererBudgetResult::duplicate_field, field.name);
        }
        seen[index] = true;
        if (field.value == "auto") {
            return failure(
                GaussianRendererBudgetResult::auto_forbidden, field.name);
        }
        if (field.value == "0") {
            return failure(
                GaussianRendererBudgetResult::zero_forbidden, field.name);
        }

        std::uint64_t parsed = 0;
        const FieldIndex typed_index = static_cast<FieldIndex>(index);
        if (typed_index == FieldIndex::page_size_classes_bytes) {
            if (!parse_page_classes(field.value, config)) {
                return failure(
                    GaussianRendererBudgetResult::invalid_page_size_classes,
                    field.name);
            }
            continue;
        }
        if (typed_index ==
            FieldIndex::external_fragmentation_ratio_limit) {
            std::uint32_t ratio = 0;
            if (!parse_ratio_scaled(field.value, ratio)) {
                return failure(
                    GaussianRendererBudgetResult::invalid_number, field.name);
            }
            if (ratio == 0) {
                return failure(
                    GaussianRendererBudgetResult::zero_forbidden, field.name);
            }
            config.external_fragmentation_ratio_limit_scaled = ratio;
            continue;
        }
        if (!parse_u64(field.value, parsed)) {
            return failure(
                GaussianRendererBudgetResult::invalid_number, field.name);
        }
        if (parsed == 0) {
            return failure(
                GaussianRendererBudgetResult::zero_forbidden, field.name);
        }

        switch (typed_index) {
        case FieldIndex::total_device_budget_bytes:
            config.total_device_budget_bytes = parsed;
            break;
        case FieldIndex::resident_bytes:
            config.resident_bytes = parsed;
            break;
        case FieldIndex::staging_bytes:
            config.staging_bytes = parsed;
            break;
        case FieldIndex::upload_bytes_per_frame:
            config.upload_bytes_per_frame = parsed;
            break;
        case FieldIndex::overlap_pairs_per_view:
            config.overlap_pairs_per_view = parsed;
            break;
        case FieldIndex::sort_workspace_bytes_per_view:
            config.sort_workspace_bytes_per_view = parsed;
            break;
        case FieldIndex::incremental_transition_workspace_bytes_per_view:
            config.incremental_transition_workspace_bytes_per_view = parsed;
            break;
        case FieldIndex::transition_reserve_limit_bytes:
            config.transition_reserve_limit_bytes = parsed;
            break;
        case FieldIndex::quarantined_bytes:
            config.quarantined_bytes = parsed;
            break;
        case FieldIndex::maximum_page_bytes:
            config.maximum_page_bytes = parsed;
            break;
        case FieldIndex::maximum_active_views:
            if (parsed > std::numeric_limits<std::uint32_t>::max()) {
                return failure(
                    GaussianRendererBudgetResult::invalid_number, field.name);
            }
            config.maximum_active_views =
                static_cast<std::uint32_t>(parsed);
            break;
        case FieldIndex::maximum_pending_uploads:
            if (parsed > std::numeric_limits<std::uint32_t>::max()) {
                return failure(
                    GaussianRendererBudgetResult::invalid_number, field.name);
            }
            config.maximum_pending_uploads =
                static_cast<std::uint32_t>(parsed);
            break;
        case FieldIndex::allocation_alignment_bytes:
            if (parsed > std::numeric_limits<std::uint32_t>::max()) {
                return failure(
                    GaussianRendererBudgetResult::invalid_number, field.name);
            }
            config.allocation_alignment_bytes =
                static_cast<std::uint32_t>(parsed);
            break;
        case FieldIndex::page_size_classes_bytes:
        case FieldIndex::external_fragmentation_ratio_limit:
        case FieldIndex::count:
            return failure(
                GaussianRendererBudgetResult::invalid_number, field.name);
        }
    }

    for (std::size_t index = 0; index < seen.size(); ++index) {
        if (!seen[index]) {
            return failure(
                GaussianRendererBudgetResult::missing_required_field,
                required_fields[index]);
        }
    }

    const GaussianRendererBudgetResult result =
        validate_gaussian_renderer_budget(config);
    if (result != GaussianRendererBudgetResult::accepted) {
        return failure(result, {});
    }
    return {GaussianRendererBudgetResult::accepted, config, {}};
}

const GaussianRendererBudgetContract&
gaussian_renderer_budget_contract() noexcept {
    static constexpr GaussianRendererBudgetContract contract{
        "gdspatial.gaussian.multitile_budget.reference_high.v1",
        "gdspatial-gaussian-multitile-budget-policy-v1",
        "frozen_technical_policy",
        "static_policy_and_opt_in_runtime_tests",
        "total_device_budget_bytes,resident_bytes,staging_bytes,"
        "upload_bytes_per_frame,overlap_pairs_per_view,"
        "sort_workspace_bytes_per_view,"
        "incremental_transition_workspace_bytes_per_view,"
        "transition_reserve_limit_bytes,quarantined_bytes,"
        "maximum_page_bytes,maximum_active_views,maximum_pending_uploads,"
        "allocation_alignment_bytes,page_size_classes_bytes,"
        "external_fragmentation_ratio_limit",
        8'589'934'592,
        false,
        false,
        false,
        false,
        false,
    };
    return contract;
}

std::string_view gaussian_renderer_budget_result_name(
    GaussianRendererBudgetResult result) noexcept {
    switch (result) {
    case GaussianRendererBudgetResult::accepted:
        return "ACCEPTED";
    case GaussianRendererBudgetResult::missing_required_field:
        return "MISSING_REQUIRED_FIELD";
    case GaussianRendererBudgetResult::unknown_field:
        return "UNKNOWN_FIELD";
    case GaussianRendererBudgetResult::duplicate_field:
        return "DUPLICATE_FIELD";
    case GaussianRendererBudgetResult::auto_forbidden:
        return "AUTO_FORBIDDEN";
    case GaussianRendererBudgetResult::invalid_number:
        return "INVALID_NUMBER";
    case GaussianRendererBudgetResult::zero_forbidden:
        return "ZERO_FORBIDDEN";
    case GaussianRendererBudgetResult::invalid_relationship:
        return "INVALID_RELATIONSHIP";
    case GaussianRendererBudgetResult::invalid_page_size_classes:
        return "INVALID_PAGE_SIZE_CLASSES";
    case GaussianRendererBudgetResult::arithmetic_overflow:
        return "ARITHMETIC_OVERFLOW";
    }
    return "UNKNOWN";
}

} // namespace gdspatial::gaussian
