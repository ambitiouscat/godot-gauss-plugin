#include <gdspatial/gaussian/legacy_ldg_gaussian_payload.h>

#include <CesiumGltf/Model.h>
#include <CesiumGltf/MeshPrimitive.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

struct Check final {
    std::uint64_t total = 0;
    std::uint64_t passed = 0;

    void expect(bool condition, std::string_view message) {
        ++total;
        if (condition) {
            ++passed;
        } else {
            std::cerr << "FAIL: " << message << '\n';
        }
    }
};

constexpr std::string_view internal_prefix =
    "_GDSPATIAL_LEGACY_LDG_";

void append_attribute(
    CesiumGltf::Model& model,
    CesiumGltf::MeshPrimitive& primitive,
    std::string semantic,
    std::span<const float> values,
    std::int32_t components,
    std::string_view type) {
    std::vector<std::byte>& bytes =
        model.buffers.front().cesium.data;
    const std::size_t byte_offset = bytes.size();
    const std::size_t byte_length =
        values.size() * sizeof(float);
    bytes.resize(byte_offset + byte_length);
    std::memcpy(
        bytes.data() + byte_offset,
        values.data(),
        byte_length);

    CesiumGltf::BufferView& view =
        model.bufferViews.emplace_back();
    view.buffer = 0;
    view.byteOffset = static_cast<std::int64_t>(byte_offset);
    view.byteLength = static_cast<std::int64_t>(byte_length);

    CesiumGltf::Accessor& accessor =
        model.accessors.emplace_back();
    accessor.bufferView = static_cast<std::int32_t>(
        model.bufferViews.size() - 1U);
    accessor.byteOffset = 0;
    accessor.componentType =
        CesiumGltf::Accessor::ComponentType::FLOAT;
    accessor.normalized = false;
    accessor.count = static_cast<std::int64_t>(
        values.size() /
        static_cast<std::size_t>(components));
    accessor.type = std::string(type);
    primitive.attributes.emplace(
        std::move(semantic),
        static_cast<std::int32_t>(
            model.accessors.size() - 1U));
}

[[nodiscard]] float rest_value(
    std::size_t point,
    std::size_t coefficient,
    std::size_t component) noexcept {
    // Every source SH-rest word is distinct, making accidental coefficient
    // reordering visible in the compact enhancement stream.
    return static_cast<float>(
        1000U * coefficient + 100U * point + component + 1U);
}

[[nodiscard]] CesiumGltf::Model make_fixture(
    std::uint32_t sh_degree,
    std::size_t point_count = 2U) {
    CesiumGltf::Model model;
    model.asset.version = "2.0";
    model.asset.generator =
        std::string(gdspatial::gaussian::legacy_ldg_bridge_profile);
    model.buffers.emplace_back();
    CesiumGltf::MeshPrimitive& primitive =
        model.meshes.emplace_back().primitives.emplace_back();
    primitive.mode = CesiumGltf::MeshPrimitive::Mode::POINTS;

    std::vector<float> position(point_count * 3U);
    std::vector<float> scale(point_count * 3U);
    std::vector<float> rotation(point_count * 4U);
    std::vector<float> opacity(point_count);
    std::vector<float> sh0(point_count * 3U);
    for (std::size_t point = 0; point < point_count; ++point) {
        position[point * 3U + 0U] =
            static_cast<float>(10U + 11U * point);
        position[point * 3U + 1U] =
            static_cast<float>(20U + 13U * point);
        position[point * 3U + 2U] =
            static_cast<float>(30U + 17U * point);
        scale[point * 3U + 0U] =
            static_cast<float>(1.0 + 0.25 * point);
        scale[point * 3U + 1U] =
            static_cast<float>(1.5 + 0.25 * point);
        scale[point * 3U + 2U] =
            static_cast<float>(2.0 + 0.25 * point);
        rotation[point * 4U + 0U] = 0.0F;
        rotation[point * 4U + 1U] = 0.0F;
        rotation[point * 4U + 2U] = 0.0F;
        rotation[point * 4U + 3U] = 1.0F;
        opacity[point] = static_cast<float>(0.2 + 0.1 * point);
        for (std::size_t component = 0; component < 3U;
             ++component) {
            sh0[point * 3U + component] = static_cast<float>(
                100U + 10U * point + component + 1U);
        }
    }

    append_attribute(
        model,
        primitive,
        "POSITION",
        position,
        3,
        CesiumGltf::Accessor::Type::VEC3);
    append_attribute(
        model,
        primitive,
        std::string(internal_prefix) + "SCALE",
        scale,
        3,
        CesiumGltf::Accessor::Type::VEC3);
    append_attribute(
        model,
        primitive,
        std::string(internal_prefix) + "ROTATION",
        rotation,
        4,
        CesiumGltf::Accessor::Type::VEC4);
    append_attribute(
        model,
        primitive,
        std::string(internal_prefix) + "OPACITY",
        opacity,
        1,
        CesiumGltf::Accessor::Type::SCALAR);
    append_attribute(
        model,
        primitive,
        std::string(internal_prefix) +
            "SH_DEGREE_0_COEF_0",
        sh0,
        3,
        CesiumGltf::Accessor::Type::VEC3);

    const std::size_t rest_count =
        sh_degree == 0U ? 0U
        : sh_degree == 1U ? 3U
        : sh_degree == 2U ? 8U
                          : 15U;
    for (std::size_t coefficient = 0; coefficient < rest_count;
         ++coefficient) {
        const std::uint32_t degree =
            coefficient < 3U ? 1U
            : coefficient < 8U ? 2U
                               : 3U;
        const std::size_t within =
            coefficient < 3U ? coefficient
            : coefficient < 8U ? coefficient - 3U
                               : coefficient - 8U;
        std::vector<float> values(point_count * 3U);
        for (std::size_t point = 0; point < point_count;
             ++point) {
            for (std::size_t component = 0; component < 3U;
                 ++component) {
                values[point * 3U + component] = rest_value(
                    point,
                    coefficient,
                    component);
            }
        }
        append_attribute(
            model,
            primitive,
            std::string(internal_prefix) + "SH_DEGREE_" +
                std::to_string(degree) + "_COEF_" +
                std::to_string(within),
            values,
            3,
            CesiumGltf::Accessor::Type::VEC3);
    }
    return model;
}

[[nodiscard]] std::uint32_t read_word(
    std::span<const std::byte> bytes,
    std::size_t byte_offset) noexcept {
    std::uint32_t value = 0;
    std::memcpy(
        &value,
        bytes.data() + byte_offset,
        sizeof(value));
    return value;
}

} // namespace

int main() {
    using namespace gdspatial::gaussian;
    Check check;

    constexpr std::array<std::uint32_t, 4> degrees{0U, 1U, 2U, 3U};
    constexpr std::array<std::uint64_t, 4> expected_stride{
        0U,
        36U,
        96U,
        180U,
    };
    constexpr std::size_t point_count = 2U;

    for (std::size_t degree_index = 0; degree_index < degrees.size();
         ++degree_index) {
        const std::uint32_t degree = degrees[degree_index];
        const CesiumGltf::Model model = make_fixture(
            degree,
            point_count);
        const auto canonical_default =
            build_legacy_ldg_gaussian_payload(model);
        const auto canonical_explicit =
            build_legacy_ldg_gaussian_payload(
                model,
                LegacyLdgGaussianPayloadLayout::canonical_v1);
        const auto compact = build_legacy_ldg_gaussian_payload(
            model,
            LegacyLdgGaussianPayloadLayout::compact_v3);

        const std::string label =
            " compact layout degree " + std::to_string(degree);
        check.expect(
            canonical_default.accepted() &&
                canonical_explicit.accepted() &&
                compact.accepted(),
            "all payload layouts are accepted for" + label);
        if (!canonical_default.accepted() ||
            !canonical_explicit.accepted() || !compact.accepted()) {
            continue;
        }

        check.expect(
            canonical_default.payload.layout ==
                    LegacyLdgGaussianPayloadLayout::canonical_v1 &&
                canonical_explicit.payload.layout ==
                    LegacyLdgGaussianPayloadLayout::canonical_v1 &&
                compact.payload.layout ==
                    LegacyLdgGaussianPayloadLayout::compact_v3,
            "layout identity is explicit and defaulted for" + label);
        check.expect(
            canonical_default.payload.canonical_bytes ==
                canonical_explicit.payload.canonical_bytes,
            "default overload matches explicit canonical layout for" +
                label);
        check.expect(
            compact.payload.canonical_bytes.empty(),
            "compact layout does not retain canonical bytes for" + label);
        check.expect(
            compact.payload.point_count == point_count &&
                compact.payload.sh_degree == degree,
            "compact metadata preserves count and degree for" + label);

        const std::size_t expected_base_bytes =
            point_count * static_cast<std::size_t>(
                legacy_ldg_compact_base_bytes_per_splat);
        const std::size_t expected_enhancement_bytes =
            point_count * static_cast<std::size_t>(
                expected_stride[degree_index]);
        check.expect(
            compact.payload.compact_base_bytes.size() ==
                expected_base_bytes,
            "compact base uses exactly 64 bytes per splat for" + label);
        check.expect(
            compact.payload.compact_enhancement_bytes.size() ==
                expected_enhancement_bytes,
            "compact enhancement uses the frozen stride for" + label);
        check.expect(
            legacy_ldg_compact_enhancement_bytes_per_splat(degree) ==
                expected_stride[degree_index],
            "compact enhancement stride helper is frozen for" + label);
        if (degree == 0U) {
            check.expect(
                compact.payload.compact_enhancement_bytes.empty(),
                "SH0 allocates no compact enhancement plane");
        }

        bool base_words_match = true;
        bool reserved_words_zero = true;
        for (std::size_t point = 0; point < point_count; ++point) {
            const std::size_t canonical_offset =
                point * static_cast<std::size_t>(
                    legacy_ldg_bytes_per_splat);
            const std::size_t compact_offset =
                point * static_cast<std::size_t>(
                    legacy_ldg_compact_base_bytes_per_splat);
            for (std::size_t index = 0; index < 15U; ++index) {
                if (read_word(
                        canonical_default.payload.canonical_bytes,
                        canonical_offset + index * sizeof(float)) !=
                    read_word(
                        compact.payload.compact_base_bytes,
                        compact_offset + index * sizeof(float))) {
                    base_words_match = false;
                }
            }
            if (read_word(
                    compact.payload.compact_base_bytes,
                    compact_offset + 15U * sizeof(float)) != 0U) {
                reserved_words_zero = false;
            }
        }
        check.expect(
            base_words_match,
            "compact base words 0..14 are bit-exact canonical words for" +
                label);
        check.expect(
            reserved_words_zero,
            "compact base reserved word 15 is positive zero for" + label);

        bool enhancement_words_match = true;
        const std::size_t rest_count =
            degree == 0U ? 0U
            : degree == 1U ? 3U
            : degree == 2U ? 8U
                           : 15U;
        for (std::size_t point = 0; point < point_count; ++point) {
            for (std::size_t rest_index = 0;
                 rest_index < rest_count * 3U;
                 ++rest_index) {
                const std::size_t compact_offset =
                    point * static_cast<std::size_t>(
                        expected_stride[degree_index]) +
                    rest_index * sizeof(float);
                const std::size_t canonical_offset =
                    point * static_cast<std::size_t>(
                        legacy_ldg_bytes_per_splat) +
                    15U * sizeof(float) +
                    rest_index * sizeof(float);
                if (read_word(
                        canonical_default.payload.canonical_bytes,
                        canonical_offset) !=
                    read_word(
                        compact.payload.compact_enhancement_bytes,
                        compact_offset) ||
                    read_word(
                        compact.payload.compact_enhancement_bytes,
                        compact_offset) !=
                    std::bit_cast<std::uint32_t>(rest_value(
                        point,
                        rest_index / 3U,
                        rest_index % 3U))) {
                    enhancement_words_match = false;
                }
            }
        }
        check.expect(
            enhancement_words_match,
            "compact enhancement preserves source prefix order for" + label);
    }

    if (check.total == check.passed) {
        std::cout << "PASS " << check.passed << " checks\n";
    } else {
        std::cout << "FAIL " << check.passed << "/" << check.total
                  << " checks\n";
    }
    return check.total == check.passed ? 0 : 1;
}
