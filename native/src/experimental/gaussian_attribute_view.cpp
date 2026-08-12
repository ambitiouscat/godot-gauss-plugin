#include <gdspatial/experimental/gaussian_attribute_view.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace gdspatial::experimental {
namespace {

constexpr std::size_t kSemanticCount = 7;
constexpr std::uint64_t kFloat32Bytes = 4;

[[nodiscard]] bool checked_add(
    std::uint64_t left,
    std::uint64_t right,
    std::uint64_t& output) noexcept {
    if (right > std::numeric_limits<std::uint64_t>::max() - left) {
        return false;
    }
    output = left + right;
    return true;
}

[[nodiscard]] bool checked_multiply(
    std::uint64_t left,
    std::uint64_t right,
    std::uint64_t& output) noexcept {
    if (left != 0 &&
        right > std::numeric_limits<std::uint64_t>::max() / left) {
        return false;
    }
    output = left * right;
    return true;
}

[[nodiscard]] bool valid_identity(std::string_view value) noexcept {
    if (value.empty() || value.size() > kGaussianAttributeMaxIdentityBytes) {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](char character) {
        const unsigned char byte = static_cast<unsigned char>(character);
        return byte >= 0x21U && byte <= 0x7eU;
    });
}

[[nodiscard]] bool finite_bounds(
    const std::array<double, 3>& minimum,
    const std::array<double, 3>& maximum) noexcept {
    for (std::size_t axis = 0; axis < minimum.size(); ++axis) {
        if (!std::isfinite(minimum[axis]) ||
            !std::isfinite(maximum[axis]) ||
            minimum[axis] > maximum[axis]) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool finite_transform(
    const std::array<double, 16>& transform) noexcept {
    return std::all_of(
        transform.begin(),
        transform.end(),
        [](double value) { return std::isfinite(value); });
}

[[nodiscard]] bool valid_coordinate_space(
    GaussianCoordinateSpace coordinate_space) noexcept {
    switch (coordinate_space) {
    case GaussianCoordinateSpace::model_local_meters:
    case GaussianCoordinateSpace::ecef_meters:
    case GaussianCoordinateSpace::rebased_local_meters:
        return true;
    }
    return false;
}

[[nodiscard]] bool valid_sh_representation(
    GaussianShRepresentation representation) noexcept {
    switch (representation) {
    case GaussianShRepresentation::none:
    case GaussianShRepresentation::rgb_interleaved:
    case GaussianShRepresentation::channel_major:
        return true;
    }
    return false;
}

[[nodiscard]] bool valid_semantic(
    GaussianAttributeSemantic semantic) noexcept {
    return static_cast<std::size_t>(semantic) < kSemanticCount;
}

[[nodiscard]] bool power_of_two(std::uint64_t value) noexcept {
    return value != 0 && (value & (value - 1U)) == 0;
}

[[nodiscard]] std::uint32_t expected_components(
    GaussianAttributeSemantic semantic,
    std::uint32_t sh_degree) noexcept {
    switch (semantic) {
    case GaussianAttributeSemantic::position:
    case GaussianAttributeSemantic::scale:
    case GaussianAttributeSemantic::dc_color:
        return 3;
    case GaussianAttributeSemantic::rotation:
        return 4;
    case GaussianAttributeSemantic::covariance:
        return 6;
    case GaussianAttributeSemantic::opacity:
        return 1;
    case GaussianAttributeSemantic::sh_coefficients: {
        const std::uint32_t coefficient_count =
            (sh_degree + 1U) * (sh_degree + 1U) - 1U;
        return coefficient_count * 3U;
    }
    }
    return 0;
}

[[nodiscard]] GaussianAttributeViewError validate_span(
    const GaussianAttributeSpanDescriptor& span,
    std::uint64_t point_count,
    std::uint32_t sh_degree,
    const GaussianAttributeStorage& owner) noexcept {
    if (!valid_semantic(span.semantic)) {
        return GaussianAttributeViewError::invalid_attribute_shape;
    }
    if (span.component_type != GaussianAttributeComponentType::float32) {
        return GaussianAttributeViewError::invalid_component_type;
    }
    if (span.component_count != expected_components(span.semantic, sh_degree) ||
        span.element_count != point_count) {
        return GaussianAttributeViewError::invalid_attribute_shape;
    }
    if (!power_of_two(span.byte_alignment) ||
        span.byte_alignment > kGaussianAttributeMaxAlignmentBytes ||
        span.byte_offset % span.byte_alignment != 0) {
        return GaussianAttributeViewError::invalid_alignment;
    }

    std::uint64_t element_bytes = 0;
    if (!checked_multiply(
            span.component_count, kFloat32Bytes, element_bytes)) {
        return GaussianAttributeViewError::arithmetic_overflow;
    }
    if (span.byte_stride < element_bytes ||
        span.byte_stride % kFloat32Bytes != 0) {
        return GaussianAttributeViewError::invalid_attribute_shape;
    }

    std::uint64_t stride_bytes = 0;
    std::uint64_t minimum_length = 0;
    if (!checked_multiply(
            point_count - 1U, span.byte_stride, stride_bytes) ||
        !checked_add(stride_bytes, element_bytes, minimum_length)) {
        return GaussianAttributeViewError::arithmetic_overflow;
    }
    if (span.byte_length < minimum_length) {
        return GaussianAttributeViewError::attribute_out_of_bounds;
    }
    if (span.buffer_index >= owner.buffer_count()) {
        return GaussianAttributeViewError::attribute_out_of_bounds;
    }
    const std::span<const std::byte> buffer = owner.buffer(span.buffer_index);
    std::uint64_t declared_end = 0;
    if (!checked_add(span.byte_offset, span.byte_length, declared_end)) {
        return GaussianAttributeViewError::arithmetic_overflow;
    }
    if (declared_end > buffer.size()) {
        return GaussianAttributeViewError::attribute_out_of_bounds;
    }
    return GaussianAttributeViewError::accepted;
}

[[nodiscard]] bool present(
    const std::array<bool, kSemanticCount>& semantics,
    GaussianAttributeSemantic semantic) noexcept {
    return semantics[static_cast<std::size_t>(semantic)];
}

} // namespace

GaussianAttributeStorage::GaussianAttributeStorage(
    std::string identity,
    std::vector<std::vector<std::byte>> buffers)
    : identity_(std::move(identity)),
      buffers_(std::move(buffers)) {}

std::string_view GaussianAttributeStorage::identity() const noexcept {
    return identity_;
}

std::size_t GaussianAttributeStorage::buffer_count() const noexcept {
    return buffers_.size();
}

std::span<const std::byte> GaussianAttributeStorage::buffer(
    std::size_t index) const noexcept {
    if (index >= buffers_.size()) {
        return {};
    }
    return buffers_[index];
}

std::uint64_t GaussianAttributeStorage::total_bytes() const noexcept {
    std::uint64_t total = 0;
    for (const std::vector<std::byte>& buffer : buffers_) {
        if (buffer.size() >
            std::numeric_limits<std::uint64_t>::max() - total) {
            return std::numeric_limits<std::uint64_t>::max();
        }
        total += static_cast<std::uint64_t>(buffer.size());
    }
    return total;
}

bool GaussianAttributeViewBuildResult::accepted() const noexcept {
    return error == GaussianAttributeViewError::accepted &&
           static_cast<bool>(view);
}

GaussianAttributeViewBuildResult make_gaussian_attribute_view(
    const GaussianAttributeViewInput& input) {
    if (input.schema_version != kGaussianAttributeSchemaVersion) {
        return {GaussianAttributeViewError::invalid_schema_version, {}};
    }
    if (input.layout_version != kGaussianAttributeLayoutVersion) {
        return {GaussianAttributeViewError::invalid_layout_version, {}};
    }
    if (!valid_identity(input.source_identity)) {
        return {GaussianAttributeViewError::invalid_source_identity, {}};
    }
    if (input.point_count == 0 ||
        input.point_count > kGaussianAttributeMaxPointCount) {
        return {GaussianAttributeViewError::invalid_point_count, {}};
    }
    if (!finite_bounds(input.aabb_min, input.aabb_max)) {
        return {GaussianAttributeViewError::invalid_bounds, {}};
    }
    if (!valid_coordinate_space(input.coordinate_space)) {
        return {GaussianAttributeViewError::invalid_coordinate_space, {}};
    }
    if (!finite_transform(input.resolved_content_to_world)) {
        return {GaussianAttributeViewError::invalid_transform, {}};
    }
    if (!valid_identity(input.transform_contract_id)) {
        return {GaussianAttributeViewError::invalid_transform_contract, {}};
    }

    std::shared_ptr<const GaussianAttributeStorage> owner = input.owner.lock();
    if (!owner) {
        return {GaussianAttributeViewError::owner_expired, {}};
    }
    if (!valid_identity(owner->identity()) || owner->buffer_count() == 0 ||
        owner->buffer_count() > kGaussianAttributeMaxBufferCount) {
        return {GaussianAttributeViewError::invalid_owner, {}};
    }
    if (input.attributes.size() > kGaussianAttributeMaxCount) {
        return {GaussianAttributeViewError::too_many_attributes, {}};
    }
    if (input.sh_degree > kGaussianAttributeMaxShDegree ||
        !valid_sh_representation(input.sh_representation) ||
        (input.sh_degree == 0 &&
         input.sh_representation != GaussianShRepresentation::none) ||
        (input.sh_degree > 0 &&
         input.sh_representation == GaussianShRepresentation::none)) {
        return {GaussianAttributeViewError::invalid_sh_declaration, {}};
    }

    std::array<bool, kSemanticCount> semantics{};
    for (const GaussianAttributeSpanDescriptor& span : input.attributes) {
        if (!valid_semantic(span.semantic)) {
            return {GaussianAttributeViewError::invalid_attribute_shape, {}};
        }
        const std::size_t semantic_index =
            static_cast<std::size_t>(span.semantic);
        if (semantics[semantic_index]) {
            return {GaussianAttributeViewError::duplicate_semantic, {}};
        }
        semantics[semantic_index] = true;
        const GaussianAttributeViewError span_error =
            validate_span(span, input.point_count, input.sh_degree, *owner);
        if (span_error != GaussianAttributeViewError::accepted) {
            return {span_error, {}};
        }
    }

    if (!present(semantics, GaussianAttributeSemantic::position) ||
        !present(semantics, GaussianAttributeSemantic::opacity) ||
        !present(semantics, GaussianAttributeSemantic::dc_color)) {
        return {GaussianAttributeViewError::missing_required_attribute, {}};
    }
    const bool has_scale =
        present(semantics, GaussianAttributeSemantic::scale);
    const bool has_rotation =
        present(semantics, GaussianAttributeSemantic::rotation);
    const bool has_covariance =
        present(semantics, GaussianAttributeSemantic::covariance);
    if (input.shape_encoding == GaussianShapeEncoding::scale_rotation) {
        if (!has_scale || !has_rotation || has_covariance) {
            return {GaussianAttributeViewError::invalid_shape_encoding, {}};
        }
    } else if (input.shape_encoding == GaussianShapeEncoding::covariance) {
        if (has_scale || has_rotation || !has_covariance) {
            return {GaussianAttributeViewError::invalid_shape_encoding, {}};
        }
    } else {
        return {GaussianAttributeViewError::invalid_shape_encoding, {}};
    }

    const bool has_sh =
        present(semantics, GaussianAttributeSemantic::sh_coefficients);
    if (input.sh_degree == 0) {
        if (has_sh) {
            return {GaussianAttributeViewError::invalid_sh_declaration, {}};
        }
    } else if (!has_sh) {
        return {GaussianAttributeViewError::invalid_sh_declaration, {}};
    }

    auto view = std::shared_ptr<const GaussianAttributeView>(
        new GaussianAttributeView(input, std::move(owner)));
    return {GaussianAttributeViewError::accepted, std::move(view)};
}

GaussianAttributeView::GaussianAttributeView(
    const GaussianAttributeViewInput& input,
    std::shared_ptr<const GaussianAttributeStorage> owner)
    : schema_version_(input.schema_version),
      layout_version_(input.layout_version),
      source_identity_(input.source_identity),
      point_count_(input.point_count),
      aabb_min_(input.aabb_min),
      aabb_max_(input.aabb_max),
      coordinate_space_(input.coordinate_space),
      resolved_content_to_world_(input.resolved_content_to_world),
      transform_contract_id_(input.transform_contract_id),
      shape_encoding_(input.shape_encoding),
      sh_degree_(input.sh_degree),
      sh_representation_(input.sh_representation),
      owner_(std::move(owner)),
      attributes_(input.attributes) {}

std::uint32_t GaussianAttributeView::schema_version() const noexcept {
    return schema_version_;
}

std::uint32_t GaussianAttributeView::layout_version() const noexcept {
    return layout_version_;
}

std::string_view GaussianAttributeView::source_identity() const noexcept {
    return source_identity_;
}

std::uint64_t GaussianAttributeView::point_count() const noexcept {
    return point_count_;
}

const std::array<double, 3>& GaussianAttributeView::aabb_min() const noexcept {
    return aabb_min_;
}

const std::array<double, 3>& GaussianAttributeView::aabb_max() const noexcept {
    return aabb_max_;
}

GaussianCoordinateSpace GaussianAttributeView::coordinate_space() const noexcept {
    return coordinate_space_;
}

const std::array<double, 16>&
GaussianAttributeView::resolved_content_to_world() const noexcept {
    return resolved_content_to_world_;
}

std::string_view GaussianAttributeView::transform_contract_id() const noexcept {
    return transform_contract_id_;
}

GaussianShapeEncoding GaussianAttributeView::shape_encoding() const noexcept {
    return shape_encoding_;
}

std::uint32_t GaussianAttributeView::sh_degree() const noexcept {
    return sh_degree_;
}

GaussianShRepresentation
GaussianAttributeView::sh_representation() const noexcept {
    return sh_representation_;
}

std::string_view GaussianAttributeView::owner_identity() const noexcept {
    return owner_->identity();
}

const std::vector<GaussianAttributeSpanDescriptor>&
GaussianAttributeView::attributes() const noexcept {
    return attributes_;
}

const GaussianAttributeSpanDescriptor* GaussianAttributeView::find_attribute(
    GaussianAttributeSemantic semantic) const noexcept {
    const auto iterator = std::find_if(
        attributes_.begin(),
        attributes_.end(),
        [semantic](const GaussianAttributeSpanDescriptor& span) {
            return span.semantic == semantic;
        });
    return iterator == attributes_.end() ? nullptr : &*iterator;
}

std::span<const std::byte> GaussianAttributeView::attribute_bytes(
    GaussianAttributeSemantic semantic) const noexcept {
    const GaussianAttributeSpanDescriptor* span = find_attribute(semantic);
    if (span == nullptr) {
        return {};
    }
    const std::span<const std::byte> buffer = owner_->buffer(span->buffer_index);
    if (span->byte_offset > buffer.size() ||
        span->byte_length > buffer.size() - span->byte_offset) {
        return {};
    }
    return buffer.subspan(
        static_cast<std::size_t>(span->byte_offset),
        static_cast<std::size_t>(span->byte_length));
}

std::string_view gaussian_attribute_view_error_name(
    GaussianAttributeViewError error) noexcept {
    switch (error) {
    case GaussianAttributeViewError::accepted:
        return "accepted";
    case GaussianAttributeViewError::invalid_schema_version:
        return "invalid_schema_version";
    case GaussianAttributeViewError::invalid_layout_version:
        return "invalid_layout_version";
    case GaussianAttributeViewError::invalid_source_identity:
        return "invalid_source_identity";
    case GaussianAttributeViewError::invalid_point_count:
        return "invalid_point_count";
    case GaussianAttributeViewError::invalid_bounds:
        return "invalid_bounds";
    case GaussianAttributeViewError::invalid_coordinate_space:
        return "invalid_coordinate_space";
    case GaussianAttributeViewError::invalid_transform:
        return "invalid_transform";
    case GaussianAttributeViewError::invalid_transform_contract:
        return "invalid_transform_contract";
    case GaussianAttributeViewError::owner_expired:
        return "owner_expired";
    case GaussianAttributeViewError::invalid_owner:
        return "invalid_owner";
    case GaussianAttributeViewError::too_many_attributes:
        return "too_many_attributes";
    case GaussianAttributeViewError::duplicate_semantic:
        return "duplicate_semantic";
    case GaussianAttributeViewError::missing_required_attribute:
        return "missing_required_attribute";
    case GaussianAttributeViewError::invalid_shape_encoding:
        return "invalid_shape_encoding";
    case GaussianAttributeViewError::invalid_sh_declaration:
        return "invalid_sh_declaration";
    case GaussianAttributeViewError::invalid_component_type:
        return "invalid_component_type";
    case GaussianAttributeViewError::invalid_attribute_shape:
        return "invalid_attribute_shape";
    case GaussianAttributeViewError::invalid_alignment:
        return "invalid_alignment";
    case GaussianAttributeViewError::arithmetic_overflow:
        return "arithmetic_overflow";
    case GaussianAttributeViewError::attribute_out_of_bounds:
        return "attribute_out_of_bounds";
    }
    return "unknown";
}

std::string_view gaussian_attribute_semantic_name(
    GaussianAttributeSemantic semantic) noexcept {
    switch (semantic) {
    case GaussianAttributeSemantic::position:
        return "position";
    case GaussianAttributeSemantic::scale:
        return "scale";
    case GaussianAttributeSemantic::rotation:
        return "rotation";
    case GaussianAttributeSemantic::covariance:
        return "covariance";
    case GaussianAttributeSemantic::opacity:
        return "opacity";
    case GaussianAttributeSemantic::dc_color:
        return "dc_color";
    case GaussianAttributeSemantic::sh_coefficients:
        return "sh_coefficients";
    }
    return "unknown";
}

} // namespace gdspatial::experimental
