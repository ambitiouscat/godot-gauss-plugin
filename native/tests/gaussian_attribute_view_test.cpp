#include <gdspatial/experimental/gaussian_attribute_view.h>

#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace {

using namespace gdspatial::experimental;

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
            std::cerr << "[gdspatial-gaussian-attribute-view] FAIL ("
                      << failures_ << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-gaussian-attribute-view] PASS (" << checks_
                  << " checks; immutable logical spans; spike-only)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

[[nodiscard]] std::array<double, 16> identity_transform() {
    return {
        1.0,
        0.0,
        0.0,
        0.0,
        0.0,
        1.0,
        0.0,
        0.0,
        0.0,
        0.0,
        1.0,
        0.0,
        0.0,
        0.0,
        0.0,
        1.0,
    };
}

[[nodiscard]] GaussianAttributeSpanDescriptor span(
    GaussianAttributeSemantic semantic,
    std::uint32_t components,
    std::uint64_t offset,
    std::uint64_t length,
    std::uint64_t stride,
    std::uint64_t count = 2) {
    return {
        semantic,
        GaussianAttributeComponentType::float32,
        components,
        count,
        0,
        offset,
        length,
        stride,
        4,
    };
}

[[nodiscard]] std::shared_ptr<const GaussianAttributeStorage> make_owner(
    std::string identity = "owner:page-a",
    std::size_t bytes = 512) {
    std::vector<std::vector<std::byte>> buffers;
    buffers.emplace_back(bytes, std::byte{0});
    return std::make_shared<const GaussianAttributeStorage>(
        std::move(identity), std::move(buffers));
}

[[nodiscard]] GaussianAttributeViewInput valid_input(
    const std::shared_ptr<const GaussianAttributeStorage>& owner) {
    GaussianAttributeViewInput input;
    input.source_identity =
        "sha256:150f080698b476d2ad54433f722d66258f25a7d73d6a87d48ef2f2c43f50d3a4";
    input.point_count = 2;
    input.aabb_min = {-1.0, -2.0, -3.0};
    input.aabb_max = {4.0, 5.0, 6.0};
    input.coordinate_space = GaussianCoordinateSpace::rebased_local_meters;
    input.resolved_content_to_world = identity_transform();
    input.transform_contract_id =
        "georeference_to_world*ecef_to_rebased_local*content_to_ecef";
    input.shape_encoding = GaussianShapeEncoding::scale_rotation;
    input.owner = owner;
    input.attributes = {
        span(GaussianAttributeSemantic::position, 3, 0, 24, 12),
        span(GaussianAttributeSemantic::scale, 3, 32, 24, 12),
        span(GaussianAttributeSemantic::rotation, 4, 64, 32, 16),
        span(GaussianAttributeSemantic::opacity, 1, 96, 8, 4),
        span(GaussianAttributeSemantic::dc_color, 3, 112, 24, 12),
    };
    return input;
}

[[nodiscard]] bool rejected_as(
    const GaussianAttributeViewInput& input,
    GaussianAttributeViewError expected) {
    const GaussianAttributeViewBuildResult result =
        make_gaussian_attribute_view(input);
    return result.error == expected && !result.view && !result.accepted();
}

} // namespace

int main() {
    CheckContext check;
    static_assert(!std::is_copy_constructible_v<GaussianAttributeView>);
    static_assert(!std::is_copy_assignable_v<GaussianAttributeView>);
    static_assert(!std::is_move_constructible_v<GaussianAttributeView>);
    static_assert(!std::is_move_assignable_v<GaussianAttributeView>);

    const std::shared_ptr<const GaussianAttributeStorage> owner = make_owner();
    const GaussianAttributeViewInput baseline = valid_input(owner);
    const GaussianAttributeViewBuildResult accepted =
        make_gaussian_attribute_view(baseline);
    check.expect(accepted.accepted(), "valid scale/rotation view accepted");
    check.expect(
        accepted.view->schema_version() == kGaussianAttributeSchemaVersion,
        "schema version retained");
    check.expect(
        accepted.view->layout_version() == kGaussianAttributeLayoutVersion,
        "layout version retained");
    check.expect(
        accepted.view->source_identity() == baseline.source_identity,
        "source identity retained");
    check.expect(accepted.view->point_count() == 2, "point count retained");
    check.expect(
        accepted.view->aabb_min() == baseline.aabb_min &&
            accepted.view->aabb_max() == baseline.aabb_max,
        "bounds retained");
    check.expect(
        accepted.view->coordinate_space() ==
            GaussianCoordinateSpace::rebased_local_meters,
        "coordinate space retained");
    check.expect(
        accepted.view->resolved_content_to_world() ==
            baseline.resolved_content_to_world,
        "resolved transform retained once");
    check.expect(
        accepted.view->transform_contract_id() ==
            baseline.transform_contract_id,
        "transform contract retained");
    check.expect(
        accepted.view->shape_encoding() ==
            GaussianShapeEncoding::scale_rotation,
        "shape encoding retained");
    check.expect(
        accepted.view->sh_degree() == 0 &&
            accepted.view->sh_representation() ==
                GaussianShRepresentation::none,
        "DC-only declaration retained");
    check.expect(
        accepted.view->owner_identity() == "owner:page-a",
        "owner identity retained");
    check.expect(accepted.view->attributes().size() == 5, "five logical spans");
    check.expect(
        accepted.view->find_attribute(GaussianAttributeSemantic::position) !=
            nullptr,
        "position query");
    check.expect(
        accepted.view
                ->attribute_bytes(GaussianAttributeSemantic::position)
                .size() == 24,
        "position bytes are const and bounded");
    check.expect(
        accepted.view
            ->attribute_bytes(GaussianAttributeSemantic::covariance)
            .empty(),
        "missing semantic returns empty bytes");

    GaussianAttributeViewInput covariance = baseline;
    covariance.shape_encoding = GaussianShapeEncoding::covariance;
    covariance.attributes.erase(covariance.attributes.begin() + 1);
    covariance.attributes.erase(covariance.attributes.begin() + 1);
    covariance.attributes.push_back(
        span(GaussianAttributeSemantic::covariance, 6, 144, 48, 24));
    check.expect(
        make_gaussian_attribute_view(covariance).accepted(),
        "covariance alternative accepted");

    GaussianAttributeViewInput sh1 = baseline;
    sh1.sh_degree = 1;
    sh1.sh_representation = GaussianShRepresentation::channel_major;
    sh1.attributes.push_back(
        span(GaussianAttributeSemantic::sh_coefficients, 9, 160, 72, 36));
    check.expect(
        make_gaussian_attribute_view(sh1).accepted(),
        "degree-one SH declaration accepted");

    GaussianAttributeViewInput invalid = baseline;
    invalid.schema_version = 2;
    check.expect(
        rejected_as(
            invalid, GaussianAttributeViewError::invalid_schema_version),
        "schema mismatch rejected");
    invalid = baseline;
    invalid.layout_version = 2;
    check.expect(
        rejected_as(
            invalid, GaussianAttributeViewError::invalid_layout_version),
        "layout mismatch rejected");
    invalid = baseline;
    invalid.source_identity.clear();
    check.expect(
        rejected_as(
            invalid, GaussianAttributeViewError::invalid_source_identity),
        "empty source identity rejected");
    invalid = baseline;
    invalid.source_identity = "source\ninjected";
    check.expect(
        rejected_as(
            invalid, GaussianAttributeViewError::invalid_source_identity),
        "source control character rejected");
    invalid = baseline;
    invalid.point_count = 0;
    check.expect(
        rejected_as(invalid, GaussianAttributeViewError::invalid_point_count),
        "zero point count rejected");
    invalid = baseline;
    invalid.point_count = kGaussianAttributeMaxPointCount + 1U;
    check.expect(
        rejected_as(invalid, GaussianAttributeViewError::invalid_point_count),
        "oversized point count rejected");
    invalid = baseline;
    invalid.aabb_min[0] = 10.0;
    check.expect(
        rejected_as(invalid, GaussianAttributeViewError::invalid_bounds),
        "inverted bounds rejected");
    invalid = baseline;
    invalid.aabb_max[1] = std::numeric_limits<double>::infinity();
    check.expect(
        rejected_as(invalid, GaussianAttributeViewError::invalid_bounds),
        "non-finite bounds rejected");
    invalid = baseline;
    invalid.coordinate_space = static_cast<GaussianCoordinateSpace>(255);
    check.expect(
        rejected_as(
            invalid,
            GaussianAttributeViewError::invalid_coordinate_space),
        "unknown coordinate space rejected");
    invalid = baseline;
    invalid.resolved_content_to_world[5] =
        std::numeric_limits<double>::quiet_NaN();
    check.expect(
        rejected_as(invalid, GaussianAttributeViewError::invalid_transform),
        "non-finite transform rejected");
    invalid = baseline;
    invalid.transform_contract_id.clear();
    check.expect(
        rejected_as(
            invalid,
            GaussianAttributeViewError::invalid_transform_contract),
        "empty transform contract rejected");

    std::weak_ptr<const GaussianAttributeStorage> expired_owner;
    {
        const std::shared_ptr<const GaussianAttributeStorage> temporary =
            make_owner("owner:expired");
        expired_owner = temporary;
    }
    invalid = baseline;
    invalid.owner = expired_owner;
    check.expect(
        rejected_as(invalid, GaussianAttributeViewError::owner_expired),
        "expired owner rejected");
    invalid = baseline;
    invalid.owner = make_owner("", 512);
    check.expect(
        rejected_as(invalid, GaussianAttributeViewError::owner_expired),
        "unretained owner expires before publication");
    const auto invalid_owner = make_owner("", 512);
    invalid.owner = invalid_owner;
    check.expect(
        rejected_as(invalid, GaussianAttributeViewError::invalid_owner),
        "invalid retained owner rejected");
    std::vector<std::vector<std::byte>> excessive_buffers(
        kGaussianAttributeMaxBufferCount + 1U,
        std::vector<std::byte>(4, std::byte{0}));
    const auto excessive_owner =
        std::make_shared<const GaussianAttributeStorage>(
            "owner:too-many-buffers", std::move(excessive_buffers));
    invalid = baseline;
    invalid.owner = excessive_owner;
    check.expect(
        rejected_as(invalid, GaussianAttributeViewError::invalid_owner),
        "excessive owner buffer count rejected");

    invalid = baseline;
    invalid.attributes.push_back(invalid.attributes.front());
    check.expect(
        rejected_as(invalid, GaussianAttributeViewError::duplicate_semantic),
        "duplicate semantic rejected");
    invalid = baseline;
    invalid.attributes.push_back(invalid.attributes.front());
    invalid.attributes.push_back(invalid.attributes.front());
    invalid.attributes.push_back(invalid.attributes.front());
    check.expect(
        rejected_as(invalid, GaussianAttributeViewError::too_many_attributes),
        "excessive attribute count rejected");
    invalid = baseline;
    invalid.attributes.erase(invalid.attributes.begin());
    check.expect(
        rejected_as(
            invalid,
            GaussianAttributeViewError::missing_required_attribute),
        "missing position rejected");
    invalid = baseline;
    invalid.attributes.push_back(
        span(GaussianAttributeSemantic::covariance, 6, 144, 48, 24));
    check.expect(
        rejected_as(
            invalid, GaussianAttributeViewError::invalid_shape_encoding),
        "mixed shape encodings rejected");
    invalid = baseline;
    invalid.attributes[0].component_count = 4;
    check.expect(
        rejected_as(
            invalid, GaussianAttributeViewError::invalid_attribute_shape),
        "wrong component count rejected");
    invalid = baseline;
    invalid.attributes[0].component_type =
        static_cast<GaussianAttributeComponentType>(255);
    check.expect(
        rejected_as(
            invalid, GaussianAttributeViewError::invalid_component_type),
        "unknown component type rejected");
    invalid = baseline;
    invalid.attributes[0].element_count = 3;
    check.expect(
        rejected_as(
            invalid, GaussianAttributeViewError::invalid_attribute_shape),
        "element count mismatch rejected");
    invalid = baseline;
    invalid.attributes[0].byte_stride = 8;
    check.expect(
        rejected_as(
            invalid, GaussianAttributeViewError::invalid_attribute_shape),
        "short stride rejected");
    invalid = baseline;
    invalid.attributes[0].byte_alignment = 3;
    check.expect(
        rejected_as(invalid, GaussianAttributeViewError::invalid_alignment),
        "non-power-of-two alignment rejected");
    invalid = baseline;
    invalid.attributes[0].byte_offset = 2;
    check.expect(
        rejected_as(invalid, GaussianAttributeViewError::invalid_alignment),
        "misaligned offset rejected");
    invalid = baseline;
    invalid.attributes[0].byte_length = 23;
    check.expect(
        rejected_as(
            invalid, GaussianAttributeViewError::attribute_out_of_bounds),
        "short declared span rejected");
    invalid = baseline;
    invalid.attributes[0].buffer_index = 4;
    check.expect(
        rejected_as(
            invalid, GaussianAttributeViewError::attribute_out_of_bounds),
        "missing buffer rejected");
    invalid = baseline;
    invalid.attributes[0].byte_offset =
        std::numeric_limits<std::uint64_t>::max() - 7U;
    invalid.attributes[0].byte_alignment = 4;
    check.expect(
        rejected_as(invalid, GaussianAttributeViewError::arithmetic_overflow),
        "offset plus length overflow rejected");
    invalid = baseline;
    invalid.attributes[0].byte_stride =
        std::numeric_limits<std::uint64_t>::max() - 3U;
    check.expect(
        rejected_as(invalid, GaussianAttributeViewError::arithmetic_overflow),
        "stride plus element overflow rejected");
    invalid = baseline;
    invalid.sh_degree = 1;
    invalid.sh_representation = GaussianShRepresentation::channel_major;
    check.expect(
        rejected_as(
            invalid, GaussianAttributeViewError::invalid_sh_declaration),
        "declared SH without span rejected");
    invalid = sh1;
    invalid.sh_degree = 0;
    check.expect(
        rejected_as(
            invalid, GaussianAttributeViewError::invalid_sh_declaration),
        "SH span with degree zero rejected before publication");
    invalid = baseline;
    invalid.sh_degree = kGaussianAttributeMaxShDegree + 1U;
    invalid.sh_representation = GaussianShRepresentation::rgb_interleaved;
    check.expect(
        rejected_as(
            invalid, GaussianAttributeViewError::invalid_sh_declaration),
        "unsupported SH degree rejected");
    invalid = sh1;
    invalid.sh_representation = static_cast<GaussianShRepresentation>(255);
    check.expect(
        rejected_as(
            invalid, GaussianAttributeViewError::invalid_sh_declaration),
        "unknown SH representation rejected");

    check.expect(
        gaussian_attribute_view_error_name(
            GaussianAttributeViewError::attribute_out_of_bounds) ==
            "attribute_out_of_bounds",
        "stable error name");
    check.expect(
        gaussian_attribute_semantic_name(
            GaussianAttributeSemantic::sh_coefficients) == "sh_coefficients",
        "stable semantic name");

    return check.finish();
}
