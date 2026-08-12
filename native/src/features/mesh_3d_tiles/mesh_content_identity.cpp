#include "features/mesh_3d_tiles/mesh_content_identity.h"

#include <gdspatial/mesh/mesh_profile_v1.h>

#include <array>
#include <bit>
#include <charconv>
#include <cstdint>
#include <limits>

namespace gdspatial::mesh {
namespace {

constexpr std::array<std::uint32_t, 64> round_constants{
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

class Sha256 final {
public:
    void update(std::span<const std::byte> input) noexcept {
        for (const std::byte value : input) {
            block_[block_size_++] = std::to_integer<std::uint8_t>(value);
            ++total_bytes_;
            if (block_size_ == block_.size()) {
                transform();
                block_size_ = 0;
            }
        }
    }

    [[nodiscard]] std::array<std::uint8_t, 32> finish() noexcept {
        const std::uint64_t total_bits = total_bytes_ * 8U;
        block_[block_size_++] = 0x80U;
        if (block_size_ > 56U) {
            while (block_size_ < block_.size()) {
                block_[block_size_++] = 0U;
            }
            transform();
            block_size_ = 0;
        }
        while (block_size_ < 56U) {
            block_[block_size_++] = 0U;
        }
        for (std::size_t index = 0; index < 8U; ++index) {
            block_[63U - index] = static_cast<std::uint8_t>(
                total_bits >> (index * 8U));
        }
        transform();

        std::array<std::uint8_t, 32> digest{};
        for (std::size_t word = 0; word < state_.size(); ++word) {
            for (std::size_t byte = 0; byte < 4U; ++byte) {
                digest[word * 4U + byte] =
                    static_cast<std::uint8_t>(
                        state_[word] >> ((3U - byte) * 8U));
            }
        }
        return digest;
    }

private:
    void transform() noexcept {
        std::array<std::uint32_t, 64> words{};
        for (std::size_t index = 0; index < 16U; ++index) {
            words[index] =
                (static_cast<std::uint32_t>(block_[index * 4U]) << 24U) |
                (static_cast<std::uint32_t>(block_[index * 4U + 1U]) << 16U) |
                (static_cast<std::uint32_t>(block_[index * 4U + 2U]) << 8U) |
                static_cast<std::uint32_t>(block_[index * 4U + 3U]);
        }
        for (std::size_t index = 16U; index < words.size(); ++index) {
            const std::uint32_t s0 =
                std::rotr(words[index - 15U], 7) ^
                std::rotr(words[index - 15U], 18) ^
                (words[index - 15U] >> 3U);
            const std::uint32_t s1 =
                std::rotr(words[index - 2U], 17) ^
                std::rotr(words[index - 2U], 19) ^
                (words[index - 2U] >> 10U);
            words[index] =
                words[index - 16U] + s0 +
                words[index - 7U] + s1;
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];
        std::uint32_t f = state_[5];
        std::uint32_t g = state_[6];
        std::uint32_t h = state_[7];
        for (std::size_t index = 0; index < words.size(); ++index) {
            const std::uint32_t sum1 =
                std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25);
            const std::uint32_t choose = (e & f) ^ (~e & g);
            const std::uint32_t temp1 =
                h + sum1 + choose + round_constants[index] + words[index];
            const std::uint32_t sum0 =
                std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22);
            const std::uint32_t majority =
                (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = sum0 + majority;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    std::array<std::uint32_t, 8> state_{
        0x6a09e667U,
        0xbb67ae85U,
        0x3c6ef372U,
        0xa54ff53aU,
        0x510e527fU,
        0x9b05688cU,
        0x1f83d9abU,
        0x5be0cd19U,
    };
    std::array<std::uint8_t, 64> block_{};
    std::size_t block_size_ = 0;
    std::uint64_t total_bytes_ = 0;
};

void append_component(std::string& output, std::string_view value) {
    std::array<char, std::numeric_limits<std::size_t>::digits10 + 2> size{};
    const auto encoded =
        std::to_chars(size.data(), size.data() + size.size(), value.size());
    output.append(size.data(), encoded.ptr);
    output.push_back(':');
    output.append(value);
}

void update_u64(Sha256& hash, std::uint64_t value) noexcept {
    std::array<std::byte, 8> encoded{};
    for (std::size_t index = 0; index < encoded.size(); ++index) {
        encoded[index] =
            static_cast<std::byte>(value >> (index * 8U));
    }
    hash.update(encoded);
}

void update_u32(Sha256& hash, std::uint32_t value) noexcept {
    std::array<std::byte, 4> encoded{};
    for (std::size_t index = 0; index < encoded.size(); ++index) {
        encoded[index] =
            static_cast<std::byte>(value >> (index * 8U));
    }
    hash.update(encoded);
}

void update_i32(Sha256& hash, std::int32_t value) noexcept {
    update_u32(hash, std::bit_cast<std::uint32_t>(value));
}

void update_float(Sha256& hash, float value) noexcept {
    update_u32(hash, std::bit_cast<std::uint32_t>(value));
}

void update_double(Sha256& hash, double value) noexcept {
    update_u64(hash, std::bit_cast<std::uint64_t>(value));
}

void update_string(Sha256& hash, std::string_view value) noexcept {
    update_u64(hash, value.size());
    hash.update(std::as_bytes(std::span{value.data(), value.size()}));
}

void update_vec2(Sha256& hash, const glm::vec2& value) noexcept {
    update_float(hash, value.x);
    update_float(hash, value.y);
}

void update_vec3(Sha256& hash, const glm::vec3& value) noexcept {
    update_float(hash, value.x);
    update_float(hash, value.y);
    update_float(hash, value.z);
}

void update_vec4(Sha256& hash, const glm::vec4& value) noexcept {
    update_float(hash, value.x);
    update_float(hash, value.y);
    update_float(hash, value.z);
    update_float(hash, value.w);
}

void update_dvec3(Sha256& hash, const glm::dvec3& value) noexcept {
    update_double(hash, value.x);
    update_double(hash, value.y);
    update_double(hash, value.z);
}

void update_dvec4(Sha256& hash, const glm::dvec4& value) noexcept {
    update_double(hash, value.x);
    update_double(hash, value.y);
    update_double(hash, value.z);
    update_double(hash, value.w);
}

std::array<char, 64> encode_digest(
    const std::array<std::uint8_t, 32>& digest) noexcept {
    constexpr char hex[] = "0123456789abcdef";
    std::array<char, 64> encoded{};
    for (std::size_t index = 0; index < digest.size(); ++index) {
        encoded[index * 2U] = hex[digest[index] >> 4U];
        encoded[index * 2U + 1U] = hex[digest[index] & 0x0fU];
    }
    return encoded;
}

} // namespace

std::string make_mesh_content_identity(
    std::string_view security_partition,
    std::string_view source_url,
    std::span<const std::byte> source_bytes) {
    if (security_partition.empty() || source_url.empty() ||
        source_bytes.empty()) {
        return {};
    }
    Sha256 hash;
    hash.update(source_bytes);
    const std::array<std::uint8_t, 32> digest = hash.finish();
    const std::array<char, 64> encoded_digest = encode_digest(digest);

    std::string result{"mesh-raw-v1"};
    append_component(result, security_partition);
    append_component(result, source_url);
    append_component(
        result,
        std::string_view(encoded_digest.data(), encoded_digest.size()));
    return result;
}

std::string make_mesh_immutable_content_identity(
    std::string_view security_partition,
    std::string_view source_url,
    std::span<const std::byte> source_bytes,
    const MeshCpuPayload& payload) {
    const std::string raw = make_mesh_content_identity(
        security_partition,
        source_url,
        source_bytes);
    if (raw.empty() || payload.profile_id.empty()) {
        return {};
    }

    Sha256 hash;
    update_string(hash, raw);
    update_string(hash, payload.profile_id);
    update_u64(hash, payload.primitives.size());
    for (const MeshCpuPrimitive& primitive : payload.primitives) {
        update_u64(hash, primitive.positions.size());
        for (const glm::vec3& value : primitive.positions) {
            update_vec3(hash, value);
        }
        update_u64(hash, primitive.normals.size());
        for (const glm::vec3& value : primitive.normals) {
            update_vec3(hash, value);
        }
        update_u64(hash, primitive.texcoords.size());
        for (const glm::vec2& value : primitive.texcoords) {
            update_vec2(hash, value);
        }
        update_u64(hash, primitive.colors.size());
        for (const glm::vec4& value : primitive.colors) {
            update_vec4(hash, value);
        }
        update_u64(hash, primitive.indices.size());
        for (const std::uint32_t value : primitive.indices) {
            update_u32(hash, value);
        }
        update_i32(hash, primitive.material);
        update_dvec3(hash, primitive.minimum);
        update_dvec3(hash, primitive.maximum);
    }

    update_u64(hash, payload.materials.size());
    for (const MeshCpuMaterial& material : payload.materials) {
        update_dvec4(hash, material.base_color_factor);
        update_double(hash, material.metallic_factor);
        update_double(hash, material.roughness_factor);
        update_dvec3(hash, material.emissive_factor);
        update_double(hash, material.normal_scale);
        update_double(hash, material.occlusion_strength);
        update_double(hash, material.alpha_cutoff);
        update_i32(hash, material.base_color_texture);
        update_i32(hash, material.metallic_roughness_texture);
        update_i32(hash, material.normal_texture);
        update_i32(hash, material.occlusion_texture);
        update_i32(hash, material.emissive_texture);
        update_u32(hash, material.alpha_mode);
        update_u32(hash, material.double_sided ? 1U : 0U);
    }

    update_u64(hash, payload.textures.size());
    for (const MeshCpuTexture& texture : payload.textures) {
        update_i32(hash, texture.width);
        update_i32(hash, texture.height);
        update_i32(hash, texture.channels);
        update_i32(hash, texture.bytes_per_channel);
        update_i32(hash, texture.wrap_s);
        update_i32(hash, texture.wrap_t);
        update_i32(hash, texture.mag_filter);
        update_i32(hash, texture.min_filter);
        update_u64(hash, texture.pixels.size());
        hash.update(texture.pixels);
    }

    const std::array<char, 64> encoded = encode_digest(hash.finish());
    std::string result{"mesh-immutable-v1"};
    append_component(
        result,
        std::string_view{encoded.data(), encoded.size()});
    return result;
}

} // namespace gdspatial::mesh
