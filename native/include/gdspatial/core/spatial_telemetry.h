#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace gdspatial {

enum class SpatialTelemetryResult : std::uint8_t {
    accepted,
    unchanged,
    invalid_input,
    overflow,
};

enum class SpatialTelemetryCounter : std::uint8_t {
    request_started,
    request_succeeded,
    request_failed,
    bytes_served,
    cache_hit,
    cache_miss,
    cache_coalesced,
    retry,
    redirect,
    logical_cancellation,
    transport_cancellation,
    error_total,
    count,
};

enum class SpatialTelemetryGauge : std::uint8_t {
    owner_process,
    owner_rendering_device,
    owner_world,
    owner_tileset,
    owner_view,
    cache_entries,
    cache_raw_bytes,
    raw_inflight_bytes,
    tile_selected,
    tile_requested,
    tile_decoded,
    tile_render_ready,
    tile_displayed,
    process_raw_configured_bytes,
    process_raw_reserved_bytes,
    process_raw_committed_bytes,
    process_raw_pending_retirement_bytes,
    process_raw_peak_bytes,
    decoded_cpu_configured_bytes,
    decoded_cpu_reserved_bytes,
    decoded_cpu_committed_bytes,
    decoded_cpu_pending_retirement_bytes,
    decoded_cpu_peak_bytes,
    physical_gpu_configured_bytes,
    physical_gpu_reserved_bytes,
    physical_gpu_committed_bytes,
    physical_gpu_pending_retirement_bytes,
    physical_gpu_peak_bytes,
    staging_upload_configured_bytes,
    staging_upload_reserved_bytes,
    staging_upload_committed_bytes,
    staging_upload_pending_retirement_bytes,
    staging_upload_peak_bytes,
    transition_configured_bytes,
    transition_reserved_bytes,
    transition_committed_bytes,
    transition_pending_retirement_bytes,
    transition_peak_bytes,
    view_workspace_configured_bytes,
    view_workspace_reserved_bytes,
    view_workspace_committed_bytes,
    view_workspace_pending_retirement_bytes,
    view_workspace_peak_bytes,
    count,
};

enum class SpatialTelemetryStage : std::uint8_t {
    lifecycle,
    resource_access,
    cache_lookup,
    tileset_parse,
    selection,
    decode,
    upload,
    render_prepare,
    retirement,
    count,
};

enum class SpatialTelemetryErrorCategory : std::uint8_t {
    none,
    invalid_input,
    unsupported_content,
    budget_failure,
    network_failure,
    missing_feature,
    device_failure,
    security_policy,
    resource_limit,
    cancelled,
    internal_failure,
    count,
};

inline constexpr std::size_t spatial_telemetry_counter_count =
    static_cast<std::size_t>(SpatialTelemetryCounter::count);
inline constexpr std::size_t spatial_telemetry_gauge_count =
    static_cast<std::size_t>(SpatialTelemetryGauge::count);
inline constexpr std::size_t spatial_telemetry_stage_count =
    static_cast<std::size_t>(SpatialTelemetryStage::count);
inline constexpr std::size_t spatial_telemetry_error_category_count =
    static_cast<std::size_t>(SpatialTelemetryErrorCategory::count);

struct SpatialTelemetryTiming final {
    std::uint64_t samples = 0;
    std::uint64_t total_nanoseconds = 0;
    std::uint64_t maximum_nanoseconds = 0;
};

struct SpatialTelemetryErrorEvent final {
    std::uint64_t sequence = 0;
    SpatialTelemetryErrorCategory category =
        SpatialTelemetryErrorCategory::none;
    SpatialTelemetryStage stage = SpatialTelemetryStage::lifecycle;
    std::uint64_t owner_id = 0;
    std::uint64_t generation = 0;
};

struct SpatialTelemetrySnapshot final {
    std::array<std::uint64_t, spatial_telemetry_counter_count> counters{};
    std::array<std::uint64_t, spatial_telemetry_gauge_count> gauges{};
    std::array<SpatialTelemetryTiming, spatial_telemetry_stage_count> timings{};
    std::array<std::uint64_t, spatial_telemetry_error_category_count>
        error_counts{};
    std::vector<SpatialTelemetryErrorEvent> recent_errors;
    std::uint64_t dropped_error_events = 0;
};

struct SpatialTelemetryIdentity final {
    std::string_view id;
    std::string_view scope;
    std::string_view producer_threading;
    std::string_view payload_policy;
    std::string_view overflow_policy;
    std::string_view error_retention_policy;
    std::size_t counter_count;
    std::size_t gauge_count;
    std::size_t stage_count;
    std::size_t error_category_count;
    std::size_t max_recent_error_events;
    std::uint64_t max_single_timing_nanoseconds;
};

// Process-scoped concurrent metrics. The mutation API accepts only fixed enums
// and integers, so URIs, headers, query strings and configured secrets cannot
// enter a diagnostic snapshot through this contract.
class SpatialTelemetry final {
public:
    SpatialTelemetry();
    ~SpatialTelemetry();

    SpatialTelemetry(const SpatialTelemetry&) = delete;
    SpatialTelemetry& operator=(const SpatialTelemetry&) = delete;

    [[nodiscard]] SpatialTelemetryResult add_counter(
        SpatialTelemetryCounter counter,
        std::uint64_t delta = 1);
    [[nodiscard]] SpatialTelemetryResult set_gauge(
        SpatialTelemetryGauge gauge,
        std::uint64_t value);
    [[nodiscard]] SpatialTelemetryResult record_timing(
        SpatialTelemetryStage stage,
        std::uint64_t duration_nanoseconds);
    [[nodiscard]] SpatialTelemetryResult record_error(
        SpatialTelemetryErrorCategory category,
        SpatialTelemetryStage stage,
        std::uint64_t owner_id = 0,
        std::uint64_t generation = 0);

    [[nodiscard]] SpatialTelemetrySnapshot snapshot() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] const SpatialTelemetryIdentity&
spatial_telemetry_identity() noexcept;
[[nodiscard]] std::string_view spatial_telemetry_result_name(
    SpatialTelemetryResult result) noexcept;
[[nodiscard]] std::string_view spatial_telemetry_counter_name(
    SpatialTelemetryCounter counter) noexcept;
[[nodiscard]] std::string_view spatial_telemetry_gauge_name(
    SpatialTelemetryGauge gauge) noexcept;
[[nodiscard]] std::string_view spatial_telemetry_stage_name(
    SpatialTelemetryStage stage) noexcept;
[[nodiscard]] std::string_view spatial_telemetry_error_category_name(
    SpatialTelemetryErrorCategory category) noexcept;

} // namespace gdspatial
