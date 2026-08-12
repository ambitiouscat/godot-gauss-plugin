#include "features/gaussian/hierarchical_range_limiter.h"

#include <atomic>
#include <cstdint>
#include <iostream>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using gdspatial::gaussian::HierarchicalRangeLimiter;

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

void test_request_limit(Check& check) {
    HierarchicalRangeLimiter limiter;
    for (std::uint64_t index = 0;
         index < HierarchicalRangeLimiter::maximum_requests;
         ++index) {
        check.expect(limiter.try_acquire(), "request below the limit accepted");
    }
    check.expect(!limiter.try_acquire(), "seventeenth request rejected");

    const auto held = limiter.snapshot();
    check.expect(
        held.started == HierarchicalRangeLimiter::maximum_requests &&
            held.current_count == HierarchicalRangeLimiter::maximum_requests &&
            held.peak_count == HierarchicalRangeLimiter::maximum_requests,
        "request counters expose current and peak admission");

    for (std::uint64_t index = 0;
         index < HierarchicalRangeLimiter::maximum_requests;
         ++index) {
        limiter.release_unused();
    }
    const auto drained = limiter.snapshot();
    check.expect(
        drained.current_count == 0 &&
            drained.current_bytes == 0 && drained.started == 0,
        "unused request releases drain the request ledger");
}

void test_byte_limit(Check& check) {
    HierarchicalRangeLimiter limiter;
    check.expect(limiter.try_acquire(), "byte-boundary request acquired");
    check.expect(
        limiter.try_reserve_bytes(
            HierarchicalRangeLimiter::maximum_in_flight_bytes),
        "exactly 256 MiB accepted");
    check.expect(
        !limiter.try_reserve_bytes(1),
        "one byte beyond 256 MiB rejected");

    auto held = limiter.snapshot();
    check.expect(
        held.current_bytes == HierarchicalRangeLimiter::maximum_in_flight_bytes &&
            held.peak_bytes == HierarchicalRangeLimiter::maximum_in_flight_bytes,
        "byte counters expose exact current and peak reservation");

    limiter.release(true, false, HierarchicalRangeLimiter::maximum_in_flight_bytes);
    const auto drained = limiter.snapshot();
    check.expect(
        drained.current_count == 0 && drained.current_bytes == 0,
        "successful release returns request and bytes to zero");
}

void test_terminal_outcomes(Check& check) {
    HierarchicalRangeLimiter limiter;
    check.expect(limiter.try_acquire(), "completed request acquired");
    limiter.release(true, false);
    check.expect(limiter.try_acquire(), "failed request acquired");
    limiter.release(false, false);
    check.expect(limiter.try_acquire(), "stale request acquired");
    limiter.release(false, true);

    const auto result = limiter.snapshot();
    check.expect(
        result.started == 3 && result.completed == 1 && result.failed == 2 &&
            result.stale == 1 && result.current_count == 0,
        "completed, failed and stale outcomes are counted independently");
}

void test_failure_releases_bytes(Check& check) {
    HierarchicalRangeLimiter limiter;
    check.expect(limiter.try_acquire(), "failed byte request acquired");
    check.expect(limiter.try_reserve_bytes(4096), "failed byte request reserved");
    limiter.release(false, false, 4096);

    const auto result = limiter.snapshot();
    check.expect(
        result.failed == 1 && result.current_count == 0 &&
            result.current_bytes == 0 && result.peak_bytes == 4096,
        "failed request releases all reserved bytes");
}

void test_duplicate_release_defense(Check& check) {
    HierarchicalRangeLimiter limiter;
    check.expect(limiter.try_acquire(), "duplicate-release request acquired");
    check.expect(limiter.try_reserve_bytes(128), "duplicate-release bytes reserved");
    limiter.release(true, false, 128);
    limiter.release(true, false, 128);
    limiter.release_unused();

    const auto result = limiter.snapshot();
    check.expect(
        result.completed == 1 && result.failed == 0 && result.stale == 0 &&
            result.current_count == 0 && result.current_bytes == 0,
        "duplicate terminal callbacks cannot underflow or double-count");
}

void test_thread_safety(Check& check) {
    HierarchicalRangeLimiter limiter;
    std::atomic<bool> start{false};
    std::atomic<bool> observed_limit_violation{false};
    std::atomic<bool> stop_observer{false};
    std::thread observer([&] {
        while (!stop_observer.load(std::memory_order_acquire)) {
            const auto state = limiter.snapshot();
            if (state.current_count > HierarchicalRangeLimiter::maximum_requests ||
                state.current_bytes >
                    HierarchicalRangeLimiter::maximum_in_flight_bytes) {
                observed_limit_violation.store(
                    true,
                    std::memory_order_release);
            }
            std::this_thread::yield();
        }
    });

    std::vector<std::thread> workers;
    workers.reserve(32);
    for (std::uint64_t worker_index = 0; worker_index < 32; ++worker_index) {
        workers.emplace_back([&] {
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (std::uint64_t iteration = 0; iteration < 64; ++iteration) {
                if (!limiter.try_acquire()) {
                    continue;
                }
                if (!limiter.try_reserve_bytes(1024)) {
                    limiter.release_unused();
                    continue;
                }
                limiter.release(true, false, 1024);
            }
        });
    }
    start.store(true, std::memory_order_release);
    for (auto& worker : workers) {
        worker.join();
    }
    stop_observer.store(true, std::memory_order_release);
    observer.join();

    const auto result = limiter.snapshot();
    check.expect(
        !observed_limit_violation.load(std::memory_order_acquire),
        "concurrent admission never exceeds either limit");
    check.expect(
        result.current_count == 0 && result.current_bytes == 0 &&
            result.completed + result.failed == result.started &&
            result.stale <= result.started,
        "concurrent terminal accounting drains without leaks");
}

} // namespace

int main() {
    Check check;
    test_request_limit(check);
    test_byte_limit(check);
    test_terminal_outcomes(check);
    test_failure_releases_bytes(check);
    test_duplicate_release_defense(check);
    test_thread_safety(check);

    std::cout
        << "{\"schema\":\"gdspatial-hierarchical-range-limiter-test-v1\","
        << "\"checks\":" << check.total << ",\"passed\":"
        << check.passed << "}\n";
    return check.total == check.passed ? 0 : 1;
}
