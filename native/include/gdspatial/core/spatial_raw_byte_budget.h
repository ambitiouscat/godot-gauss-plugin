#pragma once

#include <cstdint>

namespace gdspatial {

struct SpatialRawByteBudgetSnapshot final {
    std::uint64_t limit_bytes = 0;
    std::uint64_t inflight_bytes = 0;
    std::uint64_t peak_inflight_bytes = 0;
};

[[nodiscard]] bool spatial_raw_byte_budget_try_reserve(std::uint64_t bytes) noexcept;
void spatial_raw_byte_budget_release(std::uint64_t bytes) noexcept;

[[nodiscard]] SpatialRawByteBudgetSnapshot
spatial_raw_byte_budget_snapshot() noexcept;

} // namespace gdspatial
