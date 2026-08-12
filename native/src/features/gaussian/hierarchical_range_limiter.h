#pragma once

#include <cstdint>
#include <limits>
#include <mutex>

namespace gdspatial::gaussian {

// Process-wide v4 range admission limits.  This is intentionally an internal
// component: callers own the request identity and use release() exactly once
// for every accepted request, while this class owns only aggregate admission
// and terminal counters.
class HierarchicalRangeLimiter final {
public:
    using count_type = std::uint64_t;
    using bytes_type = std::uint64_t;

    static constexpr count_type maximum_requests = 16;
    // Compatibility spelling for the runtime's in-flight terminology.
    static constexpr count_type maximum_in_flight = maximum_requests;
    static constexpr bytes_type maximum_in_flight_bytes =
        256ULL * 1024ULL * 1024ULL;

    struct Snapshot final {
        count_type started = 0;
        count_type completed = 0;
        count_type failed = 0;
        count_type stale = 0;
        count_type current_count = 0;
        count_type peak_count = 0;
        bytes_type current_bytes = 0;
        bytes_type peak_bytes = 0;
    };

    explicit HierarchicalRangeLimiter(
        count_type maximum_request_count = maximum_requests,
        bytes_type maximum_byte_count = maximum_in_flight_bytes) noexcept
        : maximum_request_count_(maximum_request_count),
          maximum_byte_count_(maximum_byte_count) {}

    HierarchicalRangeLimiter(const HierarchicalRangeLimiter&) = delete;
    HierarchicalRangeLimiter& operator=(const HierarchicalRangeLimiter&) =
        delete;
    HierarchicalRangeLimiter(HierarchicalRangeLimiter&&) = delete;
    HierarchicalRangeLimiter& operator=(HierarchicalRangeLimiter&&) = delete;

    // Reserve one or more request slots. A successful reservation increments
    // started and contributes to current/peak request counts. A zero-count
    // reservation is a successful no-op.
    [[nodiscard]] bool try_acquire(count_type count = 1) noexcept {
        std::lock_guard lock(mutex_);
        if (count > maximum_request_count_ - current_count_) {
            return false;
        }
        current_count_ += count;
        update_peak(peak_count_, current_count_);
        saturating_add(started_, count);
        return true;
    }

    // Reserve bytes independently from request slots. Callers normally do
    // this after try_acquire(); keeping the ledgers independent lets a caller
    // release an acquired slot with release_unused() when byte admission is
    // denied.
    [[nodiscard]] bool try_reserve_bytes(bytes_type bytes) noexcept {
        std::lock_guard lock(mutex_);
        if (bytes == 0 || bytes > maximum_byte_count_ - current_bytes_) {
            return false;
        }
        current_bytes_ += bytes;
        update_peak(peak_bytes_, current_bytes_);
        return true;
    }

    // Retire one request slot and its reserved bytes. accepted describes the
    // transport/result outcome, while stale independently records a stale
    // generation; a stale transport completion may therefore contribute to
    // both completed and stale. Calls made after all active reservations have
    // drained are ignored, which makes duplicate terminal callbacks harmless
    // and prevents counter/byte underflow.
    void release(
        bool accepted,
        bool stale,
        bytes_type reserved_bytes = 0) noexcept {
        std::lock_guard lock(mutex_);
        const bool has_active_request = current_count_ != 0;
        const bool has_active_bytes =
            reserved_bytes != 0 && current_bytes_ != 0;
        if (!has_active_request && !has_active_bytes) {
            return;
        }

        if (has_active_request) {
            --current_count_;
            if (accepted) {
                saturating_increment(completed_);
            } else {
                saturating_increment(failed_);
            }
            if (stale) {
                saturating_increment(stale_);
            }
        }
        release_bytes_locked(reserved_bytes);
    }

    // Release a request slot whose work never reached a terminal callback,
    // for example when byte admission failed after try_acquire(). The
    // optional byte argument also permits a caller to return a reservation
    // that was abandoned before a request callback was installed.
    void release_unused(bytes_type reserved_bytes = 0) noexcept {
        std::lock_guard lock(mutex_);
        if (current_count_ != 0) {
            --current_count_;
            if (started_ != 0) {
                --started_;
            }
        }
        release_bytes_locked(reserved_bytes);
    }

    [[nodiscard]] Snapshot snapshot() const noexcept {
        std::lock_guard lock(mutex_);
        return Snapshot{
            started_,
            completed_,
            failed_,
            stale_,
            current_count_,
            peak_count_,
            current_bytes_,
            peak_bytes_,
        };
    }

    [[nodiscard]] count_type started() const noexcept {
        return snapshot().started;
    }
    [[nodiscard]] count_type completed() const noexcept {
        return snapshot().completed;
    }
    [[nodiscard]] count_type failed() const noexcept {
        return snapshot().failed;
    }
    [[nodiscard]] count_type stale() const noexcept {
        return snapshot().stale;
    }
    [[nodiscard]] count_type stale_completions() const noexcept {
        return stale();
    }
    [[nodiscard]] count_type current_count() const noexcept {
        return snapshot().current_count;
    }
    [[nodiscard]] count_type in_flight() const noexcept {
        return current_count();
    }
    [[nodiscard]] count_type peak_count() const noexcept {
        return snapshot().peak_count;
    }
    [[nodiscard]] count_type peak() const noexcept {
        return peak_count();
    }
    [[nodiscard]] bytes_type current_bytes() const noexcept {
        return snapshot().current_bytes;
    }
    [[nodiscard]] bytes_type in_flight_bytes() const noexcept {
        return current_bytes();
    }
    [[nodiscard]] bytes_type peak_bytes() const noexcept {
        return snapshot().peak_bytes;
    }

    [[nodiscard]] count_type maximum_request_count() const noexcept {
        return maximum_request_count_;
    }
    [[nodiscard]] bytes_type maximum_byte_count() const noexcept {
        return maximum_byte_count_;
    }

private:
    static void saturating_increment(count_type& value) noexcept {
        if (value != std::numeric_limits<count_type>::max()) {
            ++value;
        }
    }

    static void saturating_add(count_type& value, count_type amount) noexcept {
        const count_type maximum = std::numeric_limits<count_type>::max();
        if (amount > maximum - value) {
            value = maximum;
        } else {
            value += amount;
        }
    }

    static void update_peak(count_type& peak, count_type current) noexcept {
        if (current > peak) {
            peak = current;
        }
    }

    void release_bytes_locked(bytes_type reserved_bytes) noexcept {
        if (reserved_bytes >= current_bytes_) {
            current_bytes_ = 0;
        } else {
            current_bytes_ -= reserved_bytes;
        }
    }

    const count_type maximum_request_count_;
    const bytes_type maximum_byte_count_;
    mutable std::mutex mutex_;
    count_type started_ = 0;
    count_type completed_ = 0;
    count_type failed_ = 0;
    count_type stale_ = 0;
    count_type current_count_ = 0;
    count_type peak_count_ = 0;
    bytes_type current_bytes_ = 0;
    bytes_type peak_bytes_ = 0;
};

} // namespace gdspatial::gaussian
