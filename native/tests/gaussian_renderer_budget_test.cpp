#include <gdspatial/gaussian/gaussian_renderer_budget.h>

#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <span>
#include <string_view>
#include <vector>

namespace {

using gdspatial::gaussian::GaussianRendererBudgetConfig;
using gdspatial::gaussian::GaussianRendererBudgetField;
using gdspatial::gaussian::GaussianRendererBudgetResult;

class CheckContext final {
public:
    void expect(bool condition, std::string_view label) {
        ++checks_;
        if (!condition) {
            ++failures_;
            std::cerr << "FAIL: " << label << '\n';
        }
    }

    [[nodiscard]] int finish() const {
        if (failures_ != 0) {
            std::cerr << "[gdspatial-gaussian-budget] FAIL (" << failures_
                      << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout
            << "[gdspatial-gaussian-budget] PASS (" << checks_
            << " checks; frozen reference_high; absent/zero/auto fail closed)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

constexpr std::array<
    GaussianRendererBudgetField,
    gdspatial::gaussian::gaussian_renderer_budget_required_field_count>
    canonical_fields{{
        {"total_device_budget_bytes", "6442450944"},
        {"resident_bytes", "3221225472"},
        {"staging_bytes", "268435456"},
        {"upload_bytes_per_frame", "67108864"},
        {"overlap_pairs_per_view", "8388608"},
        {"sort_workspace_bytes_per_view", "536870912"},
        {"incremental_transition_workspace_bytes_per_view", "16777216"},
        {"transition_reserve_limit_bytes", "1073741824"},
        {"quarantined_bytes", "536870912"},
        {"maximum_page_bytes", "268435456"},
        {"maximum_active_views", "2"},
        {"maximum_pending_uploads", "16"},
        {"allocation_alignment_bytes", "256"},
        {
            "page_size_classes_bytes",
            "262144,524288,1048576,2097152,4194304,8388608,"
            "16777216,33554432,67108864,134217728,268435456",
        },
        {"external_fragmentation_ratio_limit", "0.5"},
    }};

[[nodiscard]] std::vector<GaussianRendererBudgetField> canonical_vector() {
    return {canonical_fields.begin(), canonical_fields.end()};
}

void expect_validation(
    CheckContext& check,
    const GaussianRendererBudgetConfig& config,
    GaussianRendererBudgetResult expected,
    std::string_view label) {
    check.expect(
        gdspatial::gaussian::validate_gaussian_renderer_budget(config) ==
            expected,
        label);
}

} // namespace

int main() {
    using namespace gdspatial::gaussian;
    CheckContext check;

    const GaussianRendererBudgetContract& contract =
        gaussian_renderer_budget_contract();
    check.expect(
        contract.id ==
            "gdspatial.gaussian.multitile_budget.reference_high.v1",
        "contract identity");
    check.expect(
        contract.policy_schema ==
            "gdspatial-gaussian-multitile-budget-policy-v1",
        "policy schema");
    check.expect(
        contract.policy_status == "frozen_technical_policy",
        "policy status");
    check.expect(
        contract.validation_basis == "static_policy_and_opt_in_runtime_tests",
        "validation basis");
    check.expect(
        contract.required_device_memory_floor_bytes == 8'589'934'592,
        "device memory floor");
    check.expect(!contract.public_classdb_api, "not public ClassDB");
    check.expect(!contract.auto_allowed, "auto forbidden");
    check.expect(!contract.unknown_fields_allowed, "unknown fields forbidden");
    check.expect(!contract.implicit_budget_growth, "implicit growth forbidden");
    check.expect(
        !contract.transition_reserve_is_additional_physical_memory,
        "transition reserve is a ceiling");

    const GaussianRendererBudgetConfig& frozen =
        gaussian_renderer_reference_high_budget();
    check.expect(
        validate_gaussian_renderer_budget(frozen) ==
            GaussianRendererBudgetResult::accepted,
        "frozen configuration validates");
    check.expect(
        frozen.total_device_budget_bytes == 6'442'450'944 &&
            frozen.resident_bytes == 3'221'225'472 &&
            frozen.staging_bytes == 268'435'456 &&
            frozen.upload_bytes_per_frame == 67'108'864,
        "device byte caps");
    check.expect(
        frozen.overlap_pairs_per_view == 8'388'608 &&
            frozen.sort_workspace_bytes_per_view == 536'870'912 &&
            frozen.incremental_transition_workspace_bytes_per_view ==
                16'777'216,
        "per-view caps");
    check.expect(
        frozen.transition_reserve_limit_bytes == 1'073'741'824 &&
            frozen.quarantined_bytes == 536'870'912 &&
            frozen.maximum_page_bytes == 268'435'456,
        "transition quarantine and page caps");
    check.expect(
        frozen.maximum_active_views == 2 &&
            frozen.maximum_pending_uploads == 16 &&
            frozen.allocation_alignment_bytes == 256,
        "count and alignment caps");
    check.expect(
        frozen.page_size_class_count == 11 &&
            frozen.page_size_classes_bytes.front() == 262'144 &&
            frozen.page_size_classes_bytes.back() == 268'435'456,
        "page-size class boundaries");
    check.expect(
        frozen.external_fragmentation_ratio_limit_scaled == 500'000,
        "fragmentation threshold");

    const GaussianRendererBudgetParseResult parsed =
        parse_gaussian_renderer_budget(canonical_fields);
    check.expect(parsed.accepted(), "canonical field set accepted");
    check.expect(parsed.config == frozen, "canonical fields equal frozen config");

    for (std::size_t missing = 0; missing < canonical_fields.size(); ++missing) {
        std::vector<GaussianRendererBudgetField> fields;
        fields.reserve(canonical_fields.size() - 1);
        for (std::size_t index = 0; index < canonical_fields.size(); ++index) {
            if (index != missing) {
                fields.push_back(canonical_fields[index]);
            }
        }
        const GaussianRendererBudgetParseResult result =
            parse_gaussian_renderer_budget(fields);
        check.expect(
            result.result ==
                    GaussianRendererBudgetResult::missing_required_field &&
                result.field == canonical_fields[missing].name,
            "every absent required field is rejected");
    }

    for (std::size_t index = 0; index < canonical_fields.size(); ++index) {
        std::vector<GaussianRendererBudgetField> fields = canonical_vector();
        fields[index].value = "0";
        const GaussianRendererBudgetParseResult result =
            parse_gaussian_renderer_budget(fields);
        check.expect(
            result.result == GaussianRendererBudgetResult::zero_forbidden &&
                result.field == canonical_fields[index].name,
            "every zero required field is rejected");
    }

    for (std::size_t index = 0; index < canonical_fields.size(); ++index) {
        std::vector<GaussianRendererBudgetField> fields = canonical_vector();
        fields[index].value = "auto";
        const GaussianRendererBudgetParseResult result =
            parse_gaussian_renderer_budget(fields);
        check.expect(
            result.result == GaussianRendererBudgetResult::auto_forbidden &&
                result.field == canonical_fields[index].name,
            "every auto required field is rejected");
    }

    {
        std::vector<GaussianRendererBudgetField> fields = canonical_vector();
        fields.push_back({"unreviewed_budget", "1"});
        const GaussianRendererBudgetParseResult result =
            parse_gaussian_renderer_budget(fields);
        check.expect(
            result.result == GaussianRendererBudgetResult::unknown_field &&
                result.field == "unreviewed_budget",
            "unknown field rejected");
    }
    {
        std::vector<GaussianRendererBudgetField> fields = canonical_vector();
        fields.push_back(canonical_fields[0]);
        const GaussianRendererBudgetParseResult result =
            parse_gaussian_renderer_budget(fields);
        check.expect(
            result.result == GaussianRendererBudgetResult::duplicate_field &&
                result.field == canonical_fields[0].name,
            "duplicate field rejected");
    }
    {
        std::vector<GaussianRendererBudgetField> fields = canonical_vector();
        fields[0].value = "6442450944x";
        check.expect(
            parse_gaussian_renderer_budget(fields).result ==
                GaussianRendererBudgetResult::invalid_number,
            "trailing integer data rejected");
        fields[0].value = "-1";
        check.expect(
            parse_gaussian_renderer_budget(fields).result ==
                GaussianRendererBudgetResult::invalid_number,
            "negative integer rejected");
        fields[0].value = "18446744073709551616";
        check.expect(
            parse_gaussian_renderer_budget(fields).result ==
                GaussianRendererBudgetResult::invalid_number,
            "overflowing integer rejected");
    }
    {
        std::vector<GaussianRendererBudgetField> fields = canonical_vector();
        fields[14].value = "0.5000000";
        check.expect(
            parse_gaussian_renderer_budget(fields).result ==
                GaussianRendererBudgetResult::invalid_number,
            "over-precise ratio rejected");
        fields[14].value = "1.0";
        check.expect(
            parse_gaussian_renderer_budget(fields).result ==
                GaussianRendererBudgetResult::invalid_number,
            "ratio outside canonical decimal form rejected");
    }
    {
        std::vector<GaussianRendererBudgetField> fields = canonical_vector();
        fields[13].value = "262144,,524288";
        check.expect(
            parse_gaussian_renderer_budget(fields).result ==
                GaussianRendererBudgetResult::invalid_page_size_classes,
            "empty page class rejected");
        fields[13].value =
            "1,2,4,8,16,32,64,128,256,512,1024,2048";
        check.expect(
            parse_gaussian_renderer_budget(fields).result ==
                GaussianRendererBudgetResult::invalid_page_size_classes,
            "excess page classes rejected");
    }
    {
        std::vector<GaussianRendererBudgetField> fields = canonical_vector();
        fields[10].value = "4294967296";
        check.expect(
            parse_gaussian_renderer_budget(fields).result ==
                GaussianRendererBudgetResult::invalid_number,
            "active-view count overflow rejected");
        fields = canonical_vector();
        fields[11].value = "4294967296";
        check.expect(
            parse_gaussian_renderer_budget(fields).result ==
                GaussianRendererBudgetResult::invalid_number,
            "pending-upload count overflow rejected");
    }

    {
        GaussianRendererBudgetConfig invalid = frozen;
        invalid.total_device_budget_bytes = 5'100'273'663;
        expect_validation(
            check,
            invalid,
            GaussianRendererBudgetResult::invalid_relationship,
            "aggregate category subtotal enforced");
    }
    {
        GaussianRendererBudgetConfig invalid = frozen;
        invalid.upload_bytes_per_frame = invalid.staging_bytes + 1;
        expect_validation(
            check,
            invalid,
            GaussianRendererBudgetResult::invalid_relationship,
            "upload cap cannot exceed staging");
    }
    {
        GaussianRendererBudgetConfig invalid = frozen;
        invalid.maximum_page_bytes = invalid.staging_bytes + 1;
        invalid.page_size_classes_bytes.back() = invalid.maximum_page_bytes;
        expect_validation(
            check,
            invalid,
            GaussianRendererBudgetResult::invalid_page_size_classes,
            "non-power-of-two maximum page rejected");
    }
    {
        GaussianRendererBudgetConfig invalid = frozen;
        invalid.transition_reserve_limit_bytes =
            invalid.total_device_budget_bytes + 1;
        expect_validation(
            check,
            invalid,
            GaussianRendererBudgetResult::invalid_relationship,
            "transition reserve cannot exceed total budget");
    }
    {
        GaussianRendererBudgetConfig invalid = frozen;
        invalid.incremental_transition_workspace_bytes_per_view =
            invalid.transition_reserve_limit_bytes;
        expect_validation(
            check,
            invalid,
            GaussianRendererBudgetResult::invalid_relationship,
            "aggregate incremental transition workspace enforced");
    }
    {
        GaussianRendererBudgetConfig invalid = frozen;
        invalid.page_size_classes_bytes[4] =
            invalid.page_size_classes_bytes[3];
        expect_validation(
            check,
            invalid,
            GaussianRendererBudgetResult::invalid_page_size_classes,
            "duplicate page class rejected");
    }
    {
        GaussianRendererBudgetConfig invalid = frozen;
        invalid.page_size_classes_bytes[4] = 5'000'000;
        expect_validation(
            check,
            invalid,
            GaussianRendererBudgetResult::invalid_page_size_classes,
            "non-power-of-two page class rejected");
    }
    {
        GaussianRendererBudgetConfig invalid = frozen;
        invalid.page_size_classes_bytes.back() = 134'217'728;
        expect_validation(
            check,
            invalid,
            GaussianRendererBudgetResult::invalid_page_size_classes,
            "last page class must equal maximum page");
    }
    {
        GaussianRendererBudgetConfig invalid = frozen;
        invalid.allocation_alignment_bytes = 384;
        expect_validation(
            check,
            invalid,
            GaussianRendererBudgetResult::invalid_page_size_classes,
            "allocation alignment must be power of two");
    }
    {
        GaussianRendererBudgetConfig invalid = frozen;
        invalid.external_fragmentation_ratio_limit_scaled =
            gaussian_renderer_budget_ratio_scale;
        expect_validation(
            check,
            invalid,
            GaussianRendererBudgetResult::invalid_relationship,
            "fragmentation ratio must be less than one");
    }
    {
        GaussianRendererBudgetConfig invalid = frozen;
        invalid.total_device_budget_bytes =
            std::numeric_limits<std::uint64_t>::max();
        invalid.resident_bytes =
            std::numeric_limits<std::uint64_t>::max();
        invalid.staging_bytes =
            std::numeric_limits<std::uint64_t>::max();
        invalid.upload_bytes_per_frame = 1;
        invalid.transition_reserve_limit_bytes =
            std::numeric_limits<std::uint64_t>::max();
        expect_validation(
            check,
            invalid,
            GaussianRendererBudgetResult::arithmetic_overflow,
            "category arithmetic overflow rejected");
    }
    {
        GaussianRendererBudgetConfig invalid = frozen;
        invalid.maximum_active_views =
            std::numeric_limits<std::uint32_t>::max();
        invalid.sort_workspace_bytes_per_view =
            std::numeric_limits<std::uint64_t>::max();
        expect_validation(
            check,
            invalid,
            GaussianRendererBudgetResult::arithmetic_overflow,
            "view workspace multiplication overflow rejected");
    }

    check.expect(
        gaussian_renderer_budget_result_name(
            GaussianRendererBudgetResult::accepted) == "ACCEPTED" &&
            gaussian_renderer_budget_result_name(
                GaussianRendererBudgetResult::missing_required_field) ==
                "MISSING_REQUIRED_FIELD" &&
            gaussian_renderer_budget_result_name(
                GaussianRendererBudgetResult::unknown_field) ==
                "UNKNOWN_FIELD" &&
            gaussian_renderer_budget_result_name(
                GaussianRendererBudgetResult::duplicate_field) ==
                "DUPLICATE_FIELD" &&
            gaussian_renderer_budget_result_name(
                GaussianRendererBudgetResult::auto_forbidden) ==
                "AUTO_FORBIDDEN" &&
            gaussian_renderer_budget_result_name(
                GaussianRendererBudgetResult::invalid_number) ==
                "INVALID_NUMBER" &&
            gaussian_renderer_budget_result_name(
                GaussianRendererBudgetResult::zero_forbidden) ==
                "ZERO_FORBIDDEN" &&
            gaussian_renderer_budget_result_name(
                GaussianRendererBudgetResult::invalid_relationship) ==
                "INVALID_RELATIONSHIP" &&
            gaussian_renderer_budget_result_name(
                GaussianRendererBudgetResult::invalid_page_size_classes) ==
                "INVALID_PAGE_SIZE_CLASSES" &&
            gaussian_renderer_budget_result_name(
                GaussianRendererBudgetResult::arithmetic_overflow) ==
                "ARITHMETIC_OVERFLOW",
        "stable result names");

    return check.finish();
}
