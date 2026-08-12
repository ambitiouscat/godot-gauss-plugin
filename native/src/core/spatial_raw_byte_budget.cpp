#include <gdspatial/core/spatial_raw_byte_budget.h>

#include <atomic>
#include <cstdint>

#ifndef GDSPATIAL_RES_ACCESSOR_MAX_PROCESS_INFLIGHT_RAW_BYTES
#error "The process raw-byte limit must come from the approved accessor threat model"
#endif

namespace gdspatial {
namespace {

constexpr std::uint64_t max_process_inflight_raw_bytes =
    GDSPATIAL_RES_ACCESSOR_MAX_PROCESS_INFLIGHT_RAW_BYTES;

std::atomic<std::uint64_t> inflight_raw_bytes{0};
std::atomic<std::uint64_t> peak_inflight_raw_bytes{0};

} // namespace

bool spatial_raw_byte_budget_try_reserve(std::uint64_t bytes) noexcept {
    if (bytes > max_process_inflight_raw_bytes) {
        return false;
    }
    std::uint64_t current = inflight_raw_bytes.load(std::memory_order_relaxed);
    while (current <= max_process_inflight_raw_bytes - bytes) {
        if (inflight_raw_bytes.compare_exchange_weak(
                current,
                current + bytes,
                std::memory_order_acq_rel,
                std::memory_order_relaxed)) {
            std::uint64_t peak = peak_inflight_raw_bytes.load(std::memory_order_relaxed);
            while (peak < current + bytes &&
                   !peak_inflight_raw_bytes.compare_exchange_weak(
                       peak,
                       current + bytes,
                       std::memory_order_relaxed,
                       std::memory_order_relaxed)) {
            }
            return true;
        }
    }
    return false;
}

void spatial_raw_byte_budget_release(std::uint64_t bytes) noexcept {
    if (bytes != 0) {
        inflight_raw_bytes.fetch_sub(bytes, std::memory_order_acq_rel);
    }
}

SpatialRawByteBudgetSnapshot spatial_raw_byte_budget_snapshot() noexcept {
    return {
        max_process_inflight_raw_bytes,
        inflight_raw_bytes.load(std::memory_order_relaxed),
        peak_inflight_raw_bytes.load(std::memory_order_relaxed),
    };
}

} // namespace gdspatial
