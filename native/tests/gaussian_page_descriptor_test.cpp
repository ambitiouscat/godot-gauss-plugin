#include <gdspatial/gaussian/gaussian_page_descriptor.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using gdspatial::gaussian::GaussianPageCoordinateSpace;
using gdspatial::gaussian::GaussianPageDescriptorInput;
using gdspatial::gaussian::GaussianPageDescriptorResult;
using gdspatial::gaussian::GaussianPageDescriptorViewInput;
using gdspatial::gaussian::GaussianPagePayload;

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
            std::cerr << "[gdspatial-gaussian-descriptor] FAIL (" << failures_
                      << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout
            << "[gdspatial-gaussian-descriptor] PASS (" << checks_
            << " checks; legacy/compact descriptors versioned; unknown"
               " layout/shader/degree rejected before GPU; V1 stride stays"
               " adapter-private)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

void write_float(
    std::vector<std::byte>& bytes,
    std::uint64_t splat_index,
    std::size_t float_index,
    float value) {
    const std::size_t offset =
        static_cast<std::size_t>(splat_index) * 240 + float_index * 4;
    std::memcpy(bytes.data() + offset, &value, sizeof(float));
}

void write_float_with_stride(
    std::vector<std::byte>& bytes,
    std::uint64_t splat_index,
    std::uint64_t stride_bytes,
    std::size_t float_index,
    float value) {
    const std::size_t offset = static_cast<std::size_t>(
        splat_index * stride_bytes) + float_index * sizeof(float);
    std::memcpy(bytes.data() + offset, &value, sizeof(float));
}

[[nodiscard]] std::shared_ptr<const GaussianPagePayload> make_payload(
    std::uint64_t point_count) {
    std::vector<std::byte> bytes(
        static_cast<std::size_t>(point_count) * 240);
    for (std::uint64_t index = 0; index < point_count; ++index) {
        write_float(bytes, index, 0, static_cast<float>(index));
        write_float(bytes, index, 1, static_cast<float>(index) + 1.0F);
        write_float(bytes, index, 2, static_cast<float>(index) + 2.0F);
        for (std::size_t covariance = 4; covariance <= 9; ++covariance) {
            write_float(
                bytes,
                index,
                covariance,
                static_cast<float>(covariance) + 0.25F);
        }
        write_float(bytes, index, 10, 0.5F);
        for (std::size_t sh = 12; sh < 60; ++sh) {
            write_float(bytes, index, sh, 0.01F);
        }
    }
    return std::make_shared<const GaussianPagePayload>(
        "storage-test", std::move(bytes));
}

[[nodiscard]] std::shared_ptr<const GaussianPagePayload>
make_strided_payload(
    std::uint64_t point_count,
    std::uint64_t stride_bytes,
    std::string storage_identity = "storage-compact") {
    std::vector<std::byte> bytes(static_cast<std::size_t>(
        point_count * stride_bytes));
    const std::size_t float_count = static_cast<std::size_t>(
        stride_bytes / sizeof(float));
    for (std::uint64_t index = 0; index < point_count; ++index) {
        for (std::size_t component = 0; component < float_count;
             ++component) {
            write_float_with_stride(
                bytes,
                index,
                stride_bytes,
                component,
                static_cast<float>(
                    1.0 + static_cast<double>(index * float_count +
                                                component)));
        }
    }
    return std::make_shared<const GaussianPagePayload>(
        std::move(storage_identity), std::move(bytes));
}

[[nodiscard]] GaussianPageDescriptorInput base_input(
    std::uint64_t point_count) {
    GaussianPageDescriptorInput input;
    input.content_identity = "tile-1";
    input.content_hash = "hash-tile-1";
    input.layout_version =
        gdspatial::gaussian::gaussian_page_layout_legacy_v1;
    input.shader_version =
        gdspatial::gaussian::gaussian_page_shader_legacy_v1;
    input.point_count = point_count;
    input.aabb_min = {0.0, 0.0, 0.0};
    input.aabb_max = {10.0, 10.0, 10.0};
    input.coordinate_space = GaussianPageCoordinateSpace::model_local_meters;
    input.payload = make_payload(point_count);
    return input;
}

[[nodiscard]] GaussianPageDescriptorInput compact_input(
    std::uint64_t point_count,
    std::uint32_t layout_version,
    std::uint32_t shader_version,
    std::uint32_t sh_degree,
    std::uint64_t stride_bytes) {
    auto input = base_input(1);
    input.layout_version = layout_version;
    input.shader_version = shader_version;
    input.sh_degree = sh_degree;
    input.point_count = point_count;
    input.payload = make_strided_payload(point_count, stride_bytes);
    return input;
}

struct DescriptorProfileCase final {
    std::string_view label;
    std::uint32_t layout_version;
    std::uint32_t shader_version;
    std::uint32_t sh_degree;
    std::uint64_t stride_bytes;
};

[[nodiscard]] constexpr std::array<DescriptorProfileCase, 9>
descriptor_profile_cases() noexcept {
    return {{
        {"legacy",
         gdspatial::gaussian::gaussian_page_layout_legacy_v1,
         gdspatial::gaussian::gaussian_page_shader_legacy_v1,
         0,
         240},
        {"legacy SH3",
         gdspatial::gaussian::gaussian_page_layout_legacy_v1,
         gdspatial::gaussian::gaussian_page_shader_legacy_v1,
         3,
         240},
        {"compact base SH0",
         gdspatial::gaussian::gaussian_page_layout_compact_base_v1,
         gdspatial::gaussian::gaussian_page_shader_compact_v1,
         0,
         64},
        {"compact base SH1",
         gdspatial::gaussian::gaussian_page_layout_compact_base_v1,
         gdspatial::gaussian::gaussian_page_shader_compact_v1,
         1,
         64},
        {"compact base SH2",
         gdspatial::gaussian::gaussian_page_layout_compact_base_v1,
         gdspatial::gaussian::gaussian_page_shader_compact_v1,
         2,
         64},
        {"compact base SH3",
         gdspatial::gaussian::gaussian_page_layout_compact_base_v1,
         gdspatial::gaussian::gaussian_page_shader_compact_v1,
         3,
         64},
        {"compact enhancement SH1",
         gdspatial::gaussian::gaussian_page_layout_compact_enhancement_v1,
         gdspatial::gaussian::gaussian_page_shader_compact_v1,
         1,
         36},
        {"compact enhancement SH2",
         gdspatial::gaussian::gaussian_page_layout_compact_enhancement_v1,
         gdspatial::gaussian::gaussian_page_shader_compact_v1,
         2,
         96},
        {"compact enhancement SH3",
         gdspatial::gaussian::gaussian_page_layout_compact_enhancement_v1,
         gdspatial::gaussian::gaussian_page_shader_compact_v1,
         3,
         180},
    }};
}

[[nodiscard]] GaussianPageDescriptorInput input_for_profile(
    const DescriptorProfileCase& profile,
    std::uint64_t point_count) {
    if (profile.layout_version ==
        gdspatial::gaussian::gaussian_page_layout_legacy_v1) {
        auto input = base_input(point_count);
        input.sh_degree = profile.sh_degree;
        return input;
    }
    return compact_input(
        point_count,
        profile.layout_version,
        profile.shader_version,
        profile.sh_degree,
        profile.stride_bytes);
}

[[nodiscard]] GaussianPageDescriptorViewInput view_for_input(
    const GaussianPageDescriptorInput& input) {
    GaussianPageDescriptorViewInput view;
    view.schema_version = input.schema_version;
    view.content_identity = input.content_identity;
    view.content_hash = input.content_hash;
    view.layout_version = input.layout_version;
    view.shader_version = input.shader_version;
    view.sh_degree = input.sh_degree;
    view.point_count = input.point_count;
    view.aabb_min = input.aabb_min;
    view.aabb_max = input.aabb_max;
    view.coordinate_space = input.coordinate_space;
    view.payload_bytes = input.payload ? input.payload->bytes()
                                       : std::span<const std::byte>{};
    return view;
}

[[nodiscard]] GaussianPageDescriptorResult build_result(
    const GaussianPageDescriptorInput& input) {
    return gdspatial::gaussian::make_gaussian_page_descriptor(input).result;
}

void test_version_registry(CheckContext& check) {
    check.expect(
        gdspatial::gaussian::gaussian_page_layout_legacy_v1 == 1 &&
            gdspatial::gaussian::gaussian_page_layout_compact_base_v1 == 2 &&
            gdspatial::gaussian::gaussian_page_layout_compact_enhancement_v1 ==
                3 &&
            gdspatial::gaussian::gaussian_page_shader_legacy_v1 == 1 &&
            gdspatial::gaussian::gaussian_page_shader_compact_v1 == 2,
        "numeric layout/shader pairs remain frozen");
    check.expect(
        gdspatial::gaussian::gaussian_renderer_version_accepted(
            gdspatial::gaussian::gaussian_page_layout_legacy_v1,
            gdspatial::gaussian::gaussian_page_shader_legacy_v1) &&
            gdspatial::gaussian::gaussian_renderer_version_accepted(
                gdspatial::gaussian::gaussian_page_layout_compact_base_v1,
                gdspatial::gaussian::gaussian_page_shader_compact_v1) &&
            gdspatial::gaussian::gaussian_renderer_version_accepted(
                gdspatial::gaussian::
                    gaussian_page_layout_compact_enhancement_v1,
                gdspatial::gaussian::gaussian_page_shader_compact_v1),
        "legacy, compact-base and compact-enhancement pairs accepted");
    check.expect(
        !gdspatial::gaussian::gaussian_renderer_version_accepted(2, 1) &&
            !gdspatial::gaussian::gaussian_renderer_version_accepted(3, 1) &&
            !gdspatial::gaussian::gaussian_renderer_version_accepted(1, 2) &&
            !gdspatial::gaussian::gaussian_renderer_version_accepted(2, 3) &&
            !gdspatial::gaussian::gaussian_renderer_version_accepted(4, 2) &&
            !gdspatial::gaussian::gaussian_renderer_version_accepted(0, 0),
        "unknown version pairs rejected by the registry");

    {
        auto input = base_input(2);
        input.schema_version = 2;
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::invalid_schema_version,
            "unsupported schema version rejected");
    }
    {
        auto input = base_input(2);
        input.layout_version = 4;
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::unknown_layout_version,
            "unknown layout version rejected before GPU allocation");
    }
    {
        auto input = base_input(2);
        input.layout_version = 0;
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::unknown_layout_version,
            "zero layout version rejected");
    }
    {
        auto input = base_input(2);
        input.shader_version = 2;
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::unknown_shader_version,
            "known layout with unknown shader rejected before GPU allocation");
    }
    {
        auto input = base_input(2);
        input.shader_version = 0;
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::unknown_shader_version,
            "zero shader version rejected");
    }
}

void test_descriptor_profiles(CheckContext& check) {
    for (const auto& profile : descriptor_profile_cases()) {
        const auto input = input_for_profile(profile, 2);
        const auto built =
            gdspatial::gaussian::make_gaussian_page_descriptor(input);
        const std::string label(profile.label);
        check.expect(
            built.accepted(),
            label + " descriptor accepted");
        if (built.accepted()) {
            check.expect(
                built.descriptor->identity().layout_version ==
                        profile.layout_version &&
                    built.descriptor->identity().shader_version ==
                        profile.shader_version &&
                    built.descriptor->sh_degree() == profile.sh_degree &&
                    built.descriptor->point_count() == 2 &&
                    built.descriptor->unaligned_bytes() ==
                        2 * profile.stride_bytes &&
                    built.descriptor->payload_bytes().size() ==
                        2 * profile.stride_bytes,
                label + " carries pair, degree and frozen stride");
        }

        const auto view = view_for_input(input);
        check.expect(
            gdspatial::gaussian::validate_gaussian_page_descriptor_view(
                view) == GaussianPageDescriptorResult::accepted,
            label + " non-owning view accepted with the same profile");
    }
}

void test_profile_validation_boundaries(CheckContext& check) {
    for (const auto& profile : descriptor_profile_cases()) {
        const std::string label(profile.label);

        {
            auto input = input_for_profile(profile, 2);
            input.payload = std::make_shared<const GaussianPagePayload>(
                "storage-short",
                std::vector<std::byte>(
                    static_cast<std::size_t>(
                        2 * profile.stride_bytes - 1)));
            check.expect(
                build_result(input) ==
                    GaussianPageDescriptorResult::invalid_payload_size,
                label + " rejects a short payload before allocation");
            check.expect(
                gdspatial::gaussian::validate_gaussian_page_descriptor_view(
                    view_for_input(input)) ==
                    GaussianPageDescriptorResult::invalid_payload_size,
                label + " view rejects a short payload before allocation");
        }

        {
            auto input = input_for_profile(profile, 2);
            auto bytes = std::vector<std::byte>(
                input.payload->bytes().begin(),
                input.payload->bytes().end());
            write_float_with_stride(
                bytes,
                1,
                profile.stride_bytes,
                0,
                std::numeric_limits<float>::quiet_NaN());
            input.payload = std::make_shared<const GaussianPagePayload>(
                "storage-nan-profile", std::move(bytes));
            check.expect(
                build_result(input) ==
                    GaussianPageDescriptorResult::non_finite_attribute,
                label + " rejects non-finite payload words");
            check.expect(
                gdspatial::gaussian::validate_gaussian_page_descriptor_view(
                    view_for_input(input)) ==
                    GaussianPageDescriptorResult::non_finite_attribute,
                label + " view rejects non-finite payload words");
        }

        {
            auto input = input_for_profile(profile, 1);
            input.point_count = std::numeric_limits<std::uint64_t>::max();
            check.expect(
                build_result(input) ==
                    GaussianPageDescriptorResult::invalid_point_count,
                label +
                    " rejects an overflowing point count before size/allocation");
            check.expect(
                gdspatial::gaussian::validate_gaussian_page_descriptor_view(
                    view_for_input(input)) ==
                    GaussianPageDescriptorResult::invalid_point_count,
                label +
                    " view rejects an overflowing point count before size/allocation");
        }

        if (profile.layout_version ==
            gdspatial::gaussian::gaussian_page_layout_compact_base_v1) {
            auto input = input_for_profile(profile, 1);
            auto bytes = std::vector<std::byte>(
                input.payload->bytes().begin(),
                input.payload->bytes().end());
            // Reserved base words are producer-owned conversion sentinels;
            // descriptor validation requires only that they are finite.
            write_float_with_stride(bytes, 0, profile.stride_bytes, 11, -7.0F);
            write_float_with_stride(bytes, 0, profile.stride_bytes, 15, 9.0F);
            input.payload = std::make_shared<const GaussianPagePayload>(
                "storage-reserved-finite", std::move(bytes));
            check.expect(
                build_result(input) == GaussianPageDescriptorResult::accepted,
                label + " accepts finite non-zero reserved words");

            for (const std::size_t reserved_word : {11U, 15U}) {
                auto non_finite_input = input_for_profile(profile, 1);
                auto non_finite_bytes = std::vector<std::byte>(
                    non_finite_input.payload->bytes().begin(),
                    non_finite_input.payload->bytes().end());
                write_float_with_stride(
                    non_finite_bytes,
                    0,
                    profile.stride_bytes,
                    reserved_word,
                    std::numeric_limits<float>::quiet_NaN());
                non_finite_input.payload =
                    std::make_shared<const GaussianPagePayload>(
                        "storage-reserved-nan",
                        std::move(non_finite_bytes));
                check.expect(
                    build_result(non_finite_input) ==
                        GaussianPageDescriptorResult::non_finite_attribute,
                    label + " rejects a non-finite reserved word");
            }
        }
    }
}

void test_enhancement_degree_rejection(CheckContext& check) {
    for (const std::uint32_t degree : {0U, 4U}) {
        auto input = base_input(2);
        input.layout_version =
            gdspatial::gaussian::gaussian_page_layout_compact_enhancement_v1;
        input.shader_version =
            gdspatial::gaussian::gaussian_page_shader_compact_v1;
        input.sh_degree = degree;
        input.payload.reset();
        const auto built =
            gdspatial::gaussian::make_gaussian_page_descriptor(input);
        check.expect(
            built.result == GaussianPageDescriptorResult::unsupported_sh_degree &&
                !built.descriptor,
            "compact enhancement SH" + std::to_string(degree) +
                " rejects before payload allocation");

        const auto view = view_for_input(input);
        check.expect(
            gdspatial::gaussian::validate_gaussian_page_descriptor_view(view) ==
                GaussianPageDescriptorResult::unsupported_sh_degree,
            "compact enhancement SH" + std::to_string(degree) +
                " rejects through the non-owning boundary");
    }
}

void test_valid_descriptor(CheckContext& check) {
    const auto input = base_input(1000);
    const auto built = gdspatial::gaussian::make_gaussian_page_descriptor(input);
    check.expect(built.accepted(), "valid V1 descriptor accepted");
    check.expect(
        built.descriptor->schema_version() == 1 &&
            built.descriptor->identity().layout_version == 1 &&
            built.descriptor->identity().shader_version == 1 &&
            built.descriptor->identity().content_identity == "tile-1" &&
            built.descriptor->identity().content_hash == "hash-tile-1",
        "descriptor carries the versioned identity");
    check.expect(
        built.descriptor->point_count() == 1000 &&
            built.descriptor->sh_degree() == 0 &&
            built.descriptor->unaligned_bytes() == 240000 &&
            built.descriptor->payload_bytes().size() == 240000,
        "descriptor carries degree and derives byte counts from its profile");
    check.expect(
        built.descriptor->aabb_min()[0] == 0.0 &&
            built.descriptor->aabb_max()[2] == 10.0 &&
            built.descriptor->coordinate_space() ==
                GaussianPageCoordinateSpace::model_local_meters &&
            built.descriptor->payload_storage_identity() == "storage-test",
        "descriptor exposes bounds, space and storage identity");
    float first_x = 0.0F;
    std::memcpy(
        &first_x, built.descriptor->payload_bytes().data(), sizeof(float));
    check.expect(first_x == 0.0F, "payload bytes remain readable");
}

void test_field_validation(CheckContext& check) {
    {
        auto input = base_input(2);
        input.content_identity.clear();
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::invalid_identity,
            "empty content identity rejected");
    }
    {
        auto input = base_input(2);
        input.content_identity = std::string(257, 'x');
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::invalid_identity,
            "oversized content identity rejected");
    }
    {
        auto input = base_input(2);
        input.content_identity = "has space";
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::invalid_identity,
            "non-printable content identity rejected");
    }
    {
        auto input = base_input(2);
        input.content_hash.clear();
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::invalid_identity,
            "empty content hash rejected");
    }
    {
        auto input = base_input(0);
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::invalid_point_count,
            "zero point count rejected");
    }
    {
        auto input = base_input(2);
        input.point_count = 100000001;
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::invalid_point_count,
            "point count above the profile cap rejected before size checks");
    }
    {
        auto input = base_input(2);
        input.aabb_min[0] = std::numeric_limits<double>::quiet_NaN();
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::invalid_bounds,
            "NaN bounds rejected");
    }
    {
        auto input = base_input(2);
        input.aabb_max[1] = std::numeric_limits<double>::infinity();
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::invalid_bounds,
            "infinite bounds rejected");
    }
    {
        auto input = base_input(2);
        input.aabb_min[2] = 11.0;
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::invalid_bounds,
            "inverted bounds rejected");
    }
    {
        auto input = base_input(2);
        input.coordinate_space = GaussianPageCoordinateSpace::ecef_meters;
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::invalid_coordinate_space,
            "V1 rejects un-rebased ECEF input");
    }
    {
        auto input = base_input(2);
        input.coordinate_space =
            GaussianPageCoordinateSpace::rebased_local_meters;
        check.expect(
            build_result(input) == GaussianPageDescriptorResult::accepted,
            "rebased local space accepted for V1");
    }
    {
        auto input = base_input(2);
        input.payload.reset();
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::missing_payload,
            "missing payload rejected");
    }
    {
        auto input = base_input(2);
        input.point_count = 3;
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::invalid_payload_size,
            "short payload rejected");
    }
    {
        auto input = base_input(1);
        input.payload = std::make_shared<const GaussianPagePayload>(
            "storage-odd", std::vector<std::byte>(241));
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::invalid_payload_size,
            "payload size must match point count times stride exactly");
    }
    {
        auto input = base_input(2);
        input.point_count = 100000000;
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::invalid_payload_size,
            "profile maximum count still requires exact payload size");
    }
}

void test_finite_scan(CheckContext& check) {
    {
        auto input = base_input(2);
        auto bytes = std::vector<std::byte>(
            input.payload->bytes().begin(), input.payload->bytes().end());
        const float nan_value = std::numeric_limits<float>::quiet_NaN();
        write_float(bytes, 1, 0, nan_value);
        input.payload = std::make_shared<const GaussianPagePayload>(
            "storage-nan", std::move(bytes));
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::non_finite_attribute,
            "NaN position rejected before GPU allocation");
    }
    {
        auto input = base_input(2);
        auto bytes = std::vector<std::byte>(
            input.payload->bytes().begin(), input.payload->bytes().end());
        const float inf_value = std::numeric_limits<float>::infinity();
        write_float(bytes, 0, 7, inf_value);
        input.payload = std::make_shared<const GaussianPagePayload>(
            "storage-inf", std::move(bytes));
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::non_finite_attribute,
            "infinite covariance rejected before GPU allocation");
    }
    {
        auto input = base_input(2);
        auto bytes = std::vector<std::byte>(
            input.payload->bytes().begin(), input.payload->bytes().end());
        const float nan_value = std::numeric_limits<float>::quiet_NaN();
        write_float(bytes, 0, 10, nan_value);
        input.payload = std::make_shared<const GaussianPagePayload>(
            "storage-opacity", std::move(bytes));
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::non_finite_attribute,
            "NaN opacity rejected");
    }
    {
        auto input = base_input(2);
        auto bytes = std::vector<std::byte>(
            input.payload->bytes().begin(), input.payload->bytes().end());
        const float nan_value = std::numeric_limits<float>::quiet_NaN();
        write_float(bytes, 1, 59, nan_value);
        input.payload = std::make_shared<const GaussianPagePayload>(
            "storage-sh", std::move(bytes));
        check.expect(
            build_result(input) ==
                GaussianPageDescriptorResult::non_finite_attribute,
            "NaN spherical-harmonic coefficient rejected");
    }
}

void test_non_owning_view_boundary(CheckContext& check) {
    const auto owned = base_input(2);
    GaussianPageDescriptorViewInput view;
    view.schema_version = owned.schema_version;
    view.content_identity = owned.content_identity;
    view.content_hash = owned.content_hash;
    view.layout_version = owned.layout_version;
    view.shader_version = owned.shader_version;
    view.sh_degree = owned.sh_degree;
    view.point_count = owned.point_count;
    view.aabb_min = owned.aabb_min;
    view.aabb_max = owned.aabb_max;
    view.coordinate_space = owned.coordinate_space;
    view.payload_bytes = owned.payload->bytes();

    check.expect(
        gdspatial::gaussian::validate_gaussian_page_descriptor_view(view) ==
            GaussianPageDescriptorResult::accepted,
        "non-owning payload view passes the same production validation");

    view.layout_version = 4;
    check.expect(
        gdspatial::gaussian::validate_gaussian_page_descriptor_view(view) ==
            GaussianPageDescriptorResult::unknown_layout_version,
        "non-owning view rejects an unknown layout before payload scan");
    view.layout_version = 1;

    view.point_count = 3;
    check.expect(
        gdspatial::gaussian::validate_gaussian_page_descriptor_view(view) ==
            GaussianPageDescriptorResult::invalid_payload_size,
        "non-owning view rejects a mismatched point/payload size");
    view.point_count = 2;

    auto non_finite_bytes = std::vector<std::byte>(
        owned.payload->bytes().begin(), owned.payload->bytes().end());
    const float nan_value = std::numeric_limits<float>::quiet_NaN();
    write_float(non_finite_bytes, 1, 59, nan_value);
    view.payload_bytes = non_finite_bytes;
    check.expect(
        gdspatial::gaussian::validate_gaussian_page_descriptor_view(view) ==
            GaussianPageDescriptorResult::non_finite_attribute,
        "non-owning view performs the full finite-attribute scan");
}

void test_arena_integration(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_device_arena(
        "rd0",
        gdspatial::gaussian::gaussian_renderer_reference_high_budget());
    check.expect(creation.accepted(), "reference arena created");
    auto& arena = *creation.arena;

    const auto built =
        gdspatial::gaussian::make_gaussian_page_descriptor(base_input(1000));
    check.expect(built.accepted(), "descriptor built for arena admission");

    gdspatial::gaussian::GaussianArenaPageDefinition definition;
    definition.identity = built.descriptor->identity();
    definition.unaligned_bytes = built.descriptor->unaligned_bytes();
    const auto admitted = arena.admit_page(definition);
    check.expect(
        admitted.accepted() && admitted.handle->class_bytes() == 262144 &&
            admitted.handle->size_class_index() == 0,
        "descriptor admits into the frozen size-class arena");

    const auto duplicate_descriptor =
        gdspatial::gaussian::make_gaussian_page_descriptor(base_input(1000));
    gdspatial::gaussian::GaussianArenaPageDefinition duplicate;
    duplicate.identity = duplicate_descriptor.descriptor->identity();
    duplicate.unaligned_bytes =
        duplicate_descriptor.descriptor->unaligned_bytes();
    check.expect(
        arena.admit_page(duplicate).result ==
            gdspatial::gaussian::GaussianDeviceArenaResult::duplicate_conflict,
        "identical descriptor content shares one physical page");
}

void test_result_names(CheckContext& check) {
    bool all_named = true;
    for (int value = 0;
         value <=
         static_cast<int>(GaussianPageDescriptorResult::unsupported_sh_degree);
         ++value) {
        if (gdspatial::gaussian::gaussian_page_descriptor_result_name(
                static_cast<GaussianPageDescriptorResult>(value)) ==
            "UNKNOWN") {
            all_named = false;
        }
    }
    check.expect(all_named, "every descriptor result has a stable name");
    check.expect(
        gdspatial::gaussian::gaussian_page_descriptor_result_name(
            GaussianPageDescriptorResult::unknown_layout_version) ==
                "UNKNOWN_LAYOUT_VERSION" &&
            gdspatial::gaussian::gaussian_page_descriptor_result_name(
                GaussianPageDescriptorResult::unknown_shader_version) ==
                "UNKNOWN_SHADER_VERSION",
        "version rejection names are stable");
    check.expect(
        gdspatial::gaussian::gaussian_page_descriptor_result_name(
            GaussianPageDescriptorResult::unsupported_sh_degree) ==
            "UNSUPPORTED_SH_DEGREE",
        "degree rejection name is stable");
    check.expect(
        gdspatial::gaussian::gaussian_page_coordinate_space_name(
            GaussianPageCoordinateSpace::model_local_meters) ==
                "model_local_meters" &&
            gdspatial::gaussian::gaussian_page_coordinate_space_name(
                GaussianPageCoordinateSpace::ecef_meters) == "ecef_meters" &&
            gdspatial::gaussian::gaussian_page_coordinate_space_name(
                GaussianPageCoordinateSpace::rebased_local_meters) ==
                "rebased_local_meters",
        "coordinate space names are stable");
}

} // namespace

int main() {
    CheckContext check;
    test_version_registry(check);
    test_descriptor_profiles(check);
    test_profile_validation_boundaries(check);
    test_enhancement_degree_rejection(check);
    test_valid_descriptor(check);
    test_field_validation(check);
    test_finite_scan(check);
    test_non_owning_view_boundary(check);
    test_arena_integration(check);
    test_result_names(check);
    return check.finish();
}
