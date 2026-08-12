#include <gdspatial/core/spatial_telemetry.h>

#include <algorithm>
#include <deque>
#include <limits>
#include <mutex>

#ifndef GDSPATIAL_TELEMETRY_ID
#error "GDSPATIAL_TELEMETRY_ID must come from the checked contract"
#endif
#ifndef GDSPATIAL_TELEMETRY_MAX_RECENT_ERRORS
#error "GDSPATIAL_TELEMETRY_MAX_RECENT_ERRORS must come from the checked contract"
#endif
#ifndef GDSPATIAL_TELEMETRY_MAX_TIMING_NS
#error "GDSPATIAL_TELEMETRY_MAX_TIMING_NS must come from the checked contract"
#endif

namespace gdspatial {
namespace {

template <typename Enum>
[[nodiscard]] std::size_t enum_index(Enum value) noexcept {
    return static_cast<std::size_t>(value);
}

[[nodiscard]] bool add_would_overflow(
    std::uint64_t current,
    std::uint64_t delta) noexcept {
    return delta > std::numeric_limits<std::uint64_t>::max() - current;
}

} // namespace

class SpatialTelemetry::Impl final {
public:
    [[nodiscard]] SpatialTelemetryResult add_counter(
        SpatialTelemetryCounter counter,
        std::uint64_t delta) {
        const std::size_t index = enum_index(counter);
        if (index >= counters.size()) {
            return SpatialTelemetryResult::invalid_input;
        }
        if (delta == 0) {
            return SpatialTelemetryResult::unchanged;
        }
        std::scoped_lock lock(mutex);
        if (add_would_overflow(counters[index], delta)) {
            return SpatialTelemetryResult::overflow;
        }
        counters[index] += delta;
        return SpatialTelemetryResult::accepted;
    }

    [[nodiscard]] SpatialTelemetryResult set_gauge(
        SpatialTelemetryGauge gauge,
        std::uint64_t value) {
        const std::size_t index = enum_index(gauge);
        if (index >= gauges.size()) {
            return SpatialTelemetryResult::invalid_input;
        }
        std::scoped_lock lock(mutex);
        if (gauges[index] == value) {
            return SpatialTelemetryResult::unchanged;
        }
        gauges[index] = value;
        return SpatialTelemetryResult::accepted;
    }

    [[nodiscard]] SpatialTelemetryResult record_timing(
        SpatialTelemetryStage stage,
        std::uint64_t duration_nanoseconds) {
        const std::size_t index = enum_index(stage);
        if (index >= timings.size() ||
            duration_nanoseconds > GDSPATIAL_TELEMETRY_MAX_TIMING_NS) {
            return SpatialTelemetryResult::invalid_input;
        }
        std::scoped_lock lock(mutex);
        SpatialTelemetryTiming& timing = timings[index];
        if (timing.samples == std::numeric_limits<std::uint64_t>::max() ||
            add_would_overflow(timing.total_nanoseconds, duration_nanoseconds)) {
            return SpatialTelemetryResult::overflow;
        }
        ++timing.samples;
        timing.total_nanoseconds += duration_nanoseconds;
        timing.maximum_nanoseconds =
            std::max(timing.maximum_nanoseconds, duration_nanoseconds);
        return SpatialTelemetryResult::accepted;
    }

    [[nodiscard]] SpatialTelemetryResult record_error(
        SpatialTelemetryErrorCategory category,
        SpatialTelemetryStage stage,
        std::uint64_t owner_id,
        std::uint64_t generation) {
        const std::size_t category_index = enum_index(category);
        const std::size_t stage_index = enum_index(stage);
        if (category == SpatialTelemetryErrorCategory::none ||
            category_index >= error_counts.size() ||
            stage_index >= timings.size()) {
            return SpatialTelemetryResult::invalid_input;
        }

        std::scoped_lock lock(mutex);
        const std::size_t total_index =
            enum_index(SpatialTelemetryCounter::error_total);
        if (counters[total_index] == std::numeric_limits<std::uint64_t>::max() ||
            error_counts[category_index] ==
                std::numeric_limits<std::uint64_t>::max() ||
            next_error_sequence == std::numeric_limits<std::uint64_t>::max()) {
            return SpatialTelemetryResult::overflow;
        }
        const bool must_drop =
            recent_errors.size() == GDSPATIAL_TELEMETRY_MAX_RECENT_ERRORS;
        if (must_drop &&
            dropped_error_events == std::numeric_limits<std::uint64_t>::max()) {
            return SpatialTelemetryResult::overflow;
        }

        if (must_drop) {
            recent_errors.pop_front();
            ++dropped_error_events;
        }
        ++counters[total_index];
        ++error_counts[category_index];
        recent_errors.push_back({
            next_error_sequence++,
            category,
            stage,
            owner_id,
            generation,
        });
        return SpatialTelemetryResult::accepted;
    }

    [[nodiscard]] SpatialTelemetrySnapshot snapshot() const {
        std::scoped_lock lock(mutex);
        SpatialTelemetrySnapshot result;
        result.counters = counters;
        result.gauges = gauges;
        result.timings = timings;
        result.error_counts = error_counts;
        result.recent_errors.assign(recent_errors.begin(), recent_errors.end());
        result.dropped_error_events = dropped_error_events;
        return result;
    }

    mutable std::mutex mutex;
    std::array<std::uint64_t, spatial_telemetry_counter_count> counters{};
    std::array<std::uint64_t, spatial_telemetry_gauge_count> gauges{};
    std::array<SpatialTelemetryTiming, spatial_telemetry_stage_count> timings{};
    std::array<std::uint64_t, spatial_telemetry_error_category_count>
        error_counts{};
    std::deque<SpatialTelemetryErrorEvent> recent_errors;
    std::uint64_t dropped_error_events = 0;
    std::uint64_t next_error_sequence = 1;
};

SpatialTelemetry::SpatialTelemetry() : impl_(std::make_unique<Impl>()) {}

SpatialTelemetry::~SpatialTelemetry() = default;

SpatialTelemetryResult SpatialTelemetry::add_counter(
    SpatialTelemetryCounter counter,
    std::uint64_t delta) {
    return impl_->add_counter(counter, delta);
}

SpatialTelemetryResult SpatialTelemetry::set_gauge(
    SpatialTelemetryGauge gauge,
    std::uint64_t value) {
    return impl_->set_gauge(gauge, value);
}

SpatialTelemetryResult SpatialTelemetry::record_timing(
    SpatialTelemetryStage stage,
    std::uint64_t duration_nanoseconds) {
    return impl_->record_timing(stage, duration_nanoseconds);
}

SpatialTelemetryResult SpatialTelemetry::record_error(
    SpatialTelemetryErrorCategory category,
    SpatialTelemetryStage stage,
    std::uint64_t owner_id,
    std::uint64_t generation) {
    return impl_->record_error(category, stage, owner_id, generation);
}

SpatialTelemetrySnapshot SpatialTelemetry::snapshot() const {
    return impl_->snapshot();
}

const SpatialTelemetryIdentity& spatial_telemetry_identity() noexcept {
    static constexpr SpatialTelemetryIdentity identity{
        GDSPATIAL_TELEMETRY_ID,
        "process",
        "concurrent_numeric_enum_only",
        "no_text_uri_header_query_authorization_or_configured_secret_fields",
        "reject_without_partial_mutation",
        "bounded_drop_oldest_with_counter",
        spatial_telemetry_counter_count,
        spatial_telemetry_gauge_count,
        spatial_telemetry_stage_count,
        spatial_telemetry_error_category_count,
        GDSPATIAL_TELEMETRY_MAX_RECENT_ERRORS,
        GDSPATIAL_TELEMETRY_MAX_TIMING_NS,
    };
    return identity;
}

std::string_view spatial_telemetry_result_name(
    SpatialTelemetryResult result) noexcept {
    switch (result) {
    case SpatialTelemetryResult::accepted:
        return "ACCEPTED";
    case SpatialTelemetryResult::unchanged:
        return "UNCHANGED";
    case SpatialTelemetryResult::invalid_input:
        return "INVALID_INPUT";
    case SpatialTelemetryResult::overflow:
        return "OVERFLOW";
    }
    return "INVALID_INPUT";
}

std::string_view spatial_telemetry_counter_name(
    SpatialTelemetryCounter counter) noexcept {
    static constexpr std::array<std::string_view, spatial_telemetry_counter_count>
        names{
            "REQUEST_STARTED",
            "REQUEST_SUCCEEDED",
            "REQUEST_FAILED",
            "BYTES_SERVED",
            "CACHE_HIT",
            "CACHE_MISS",
            "CACHE_COALESCED",
            "RETRY",
            "REDIRECT",
            "LOGICAL_CANCELLATION",
            "TRANSPORT_CANCELLATION",
            "ERROR_TOTAL",
        };
    const std::size_t index = enum_index(counter);
    return index < names.size() ? names[index] : "INVALID_COUNTER";
}

std::string_view spatial_telemetry_gauge_name(
    SpatialTelemetryGauge gauge) noexcept {
    static constexpr std::array<std::string_view, spatial_telemetry_gauge_count>
        names{
            "OWNER_PROCESS",
            "OWNER_RENDERING_DEVICE",
            "OWNER_WORLD",
            "OWNER_TILESET",
            "OWNER_VIEW",
            "CACHE_ENTRIES",
            "CACHE_RAW_BYTES",
            "RAW_INFLIGHT_BYTES",
            "TILE_SELECTED",
            "TILE_REQUESTED",
            "TILE_DECODED",
            "TILE_RENDER_READY",
            "TILE_DISPLAYED",
            "PROCESS_RAW_CONFIGURED_BYTES",
            "PROCESS_RAW_RESERVED_BYTES",
            "PROCESS_RAW_COMMITTED_BYTES",
            "PROCESS_RAW_PENDING_RETIREMENT_BYTES",
            "PROCESS_RAW_PEAK_BYTES",
            "DECODED_CPU_CONFIGURED_BYTES",
            "DECODED_CPU_RESERVED_BYTES",
            "DECODED_CPU_COMMITTED_BYTES",
            "DECODED_CPU_PENDING_RETIREMENT_BYTES",
            "DECODED_CPU_PEAK_BYTES",
            "PHYSICAL_GPU_CONFIGURED_BYTES",
            "PHYSICAL_GPU_RESERVED_BYTES",
            "PHYSICAL_GPU_COMMITTED_BYTES",
            "PHYSICAL_GPU_PENDING_RETIREMENT_BYTES",
            "PHYSICAL_GPU_PEAK_BYTES",
            "STAGING_UPLOAD_CONFIGURED_BYTES",
            "STAGING_UPLOAD_RESERVED_BYTES",
            "STAGING_UPLOAD_COMMITTED_BYTES",
            "STAGING_UPLOAD_PENDING_RETIREMENT_BYTES",
            "STAGING_UPLOAD_PEAK_BYTES",
            "TRANSITION_CONFIGURED_BYTES",
            "TRANSITION_RESERVED_BYTES",
            "TRANSITION_COMMITTED_BYTES",
            "TRANSITION_PENDING_RETIREMENT_BYTES",
            "TRANSITION_PEAK_BYTES",
            "VIEW_WORKSPACE_CONFIGURED_BYTES",
            "VIEW_WORKSPACE_RESERVED_BYTES",
            "VIEW_WORKSPACE_COMMITTED_BYTES",
            "VIEW_WORKSPACE_PENDING_RETIREMENT_BYTES",
            "VIEW_WORKSPACE_PEAK_BYTES",
        };
    const std::size_t index = enum_index(gauge);
    return index < names.size() ? names[index] : "INVALID_GAUGE";
}

std::string_view spatial_telemetry_stage_name(
    SpatialTelemetryStage stage) noexcept {
    static constexpr std::array<std::string_view, spatial_telemetry_stage_count>
        names{
            "LIFECYCLE",
            "RESOURCE_ACCESS",
            "CACHE_LOOKUP",
            "TILESET_PARSE",
            "SELECTION",
            "DECODE",
            "UPLOAD",
            "RENDER_PREPARE",
            "RETIREMENT",
        };
    const std::size_t index = enum_index(stage);
    return index < names.size() ? names[index] : "INVALID_STAGE";
}

std::string_view spatial_telemetry_error_category_name(
    SpatialTelemetryErrorCategory category) noexcept {
    static constexpr std::array<
        std::string_view,
        spatial_telemetry_error_category_count>
        names{
            "NONE",
            "INVALID_INPUT",
            "UNSUPPORTED_CONTENT",
            "BUDGET_FAILURE",
            "NETWORK_FAILURE",
            "MISSING_FEATURE",
            "DEVICE_FAILURE",
            "SECURITY_POLICY",
            "RESOURCE_LIMIT",
            "CANCELLED",
            "INTERNAL_FAILURE",
        };
    const std::size_t index = enum_index(category);
    return index < names.size() ? names[index] : "INVALID_ERROR_CATEGORY";
}

} // namespace gdspatial
