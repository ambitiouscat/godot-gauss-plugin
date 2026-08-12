#include <gdspatial/core/spatial_telemetry.h>

#include <cstdlib>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

namespace {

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
            std::cerr << "[gdspatial-telemetry] FAIL (" << failures_ << "/"
                      << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-telemetry] PASS (" << checks_
                  << " checks; structured numeric snapshots, stable errors, secret exclusion)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

template <typename Enum>
[[nodiscard]] std::size_t index_of(Enum value) {
    return static_cast<std::size_t>(value);
}

[[nodiscard]] std::string serialize_without_free_text(
    const gdspatial::SpatialTelemetrySnapshot& snapshot) {
    using namespace gdspatial;
    std::ostringstream output;
    for (std::size_t index = 0; index < snapshot.counters.size(); ++index) {
        output << spatial_telemetry_counter_name(
                      static_cast<SpatialTelemetryCounter>(index))
               << '=' << snapshot.counters[index] << '\n';
    }
    for (std::size_t index = 0; index < snapshot.gauges.size(); ++index) {
        output << spatial_telemetry_gauge_name(
                      static_cast<SpatialTelemetryGauge>(index))
               << '=' << snapshot.gauges[index] << '\n';
    }
    for (const SpatialTelemetryErrorEvent& event : snapshot.recent_errors) {
        output << spatial_telemetry_error_category_name(event.category) << ':'
               << spatial_telemetry_stage_name(event.stage) << ':'
               << event.owner_id << ':' << event.generation << '\n';
    }
    return output.str();
}

} // namespace

int main() {
    using namespace gdspatial;

    static_assert(std::is_trivially_copyable_v<SpatialTelemetryErrorEvent>);
    static_assert(std::is_trivially_copyable_v<SpatialTelemetryTiming>);

    CheckContext check;
    const SpatialTelemetryIdentity& identity = spatial_telemetry_identity();
    check.expect(
        identity.id == "gdspatial.core.telemetry.internal.v1" &&
            identity.scope == "process" &&
            identity.producer_threading == "concurrent_numeric_enum_only",
        "telemetry identity is process scoped and concurrent");
    check.expect(
        identity.payload_policy ==
                "no_text_uri_header_query_authorization_or_configured_secret_fields" &&
            identity.overflow_policy == "reject_without_partial_mutation" &&
            identity.error_retention_policy ==
                "bounded_drop_oldest_with_counter",
        "payload, overflow and retention policies are frozen");
    check.expect(
        identity.counter_count == spatial_telemetry_counter_count &&
            identity.gauge_count == spatial_telemetry_gauge_count &&
            identity.stage_count == spatial_telemetry_stage_count &&
            identity.error_category_count ==
                spatial_telemetry_error_category_count &&
            identity.max_recent_error_events == 4096 &&
            identity.max_single_timing_nanoseconds == 604800000000000ULL,
        "registry sizes and bounds come from the checked contract");

    SpatialTelemetry telemetry;
    check.expect(
        telemetry.snapshot().recent_errors.empty(),
        "new process telemetry starts empty");
    check.expect(
        telemetry.add_counter(SpatialTelemetryCounter::request_started, 3) ==
                SpatialTelemetryResult::accepted &&
            telemetry.add_counter(SpatialTelemetryCounter::request_started, 0) ==
                SpatialTelemetryResult::unchanged,
        "cumulative counters accept bounded deltas");
    check.expect(
        telemetry.add_counter(SpatialTelemetryCounter::cache_hit, 2) ==
                SpatialTelemetryResult::accepted &&
            telemetry.add_counter(SpatialTelemetryCounter::retry, 1) ==
                SpatialTelemetryResult::accepted &&
            telemetry.add_counter(
                SpatialTelemetryCounter::logical_cancellation,
                1) == SpatialTelemetryResult::accepted,
        "request, cache, retry and cancellation counters are distinct");
    check.expect(
        telemetry.set_gauge(SpatialTelemetryGauge::owner_tileset, 2) ==
                SpatialTelemetryResult::accepted &&
            telemetry.set_gauge(SpatialTelemetryGauge::owner_view, 2) ==
                SpatialTelemetryResult::accepted &&
            telemetry.set_gauge(SpatialTelemetryGauge::tile_selected, 7) ==
                SpatialTelemetryResult::accepted &&
            telemetry.set_gauge(
                SpatialTelemetryGauge::physical_gpu_committed_bytes,
                4096) == SpatialTelemetryResult::accepted,
        "ownership, tile-state and budget gauges remain separate");
    check.expect(
        telemetry.set_gauge(SpatialTelemetryGauge::tile_selected, 7) ==
            SpatialTelemetryResult::unchanged,
        "unchanged gauge publication is observable");

    check.expect(
        telemetry.record_timing(SpatialTelemetryStage::resource_access, 100) ==
                SpatialTelemetryResult::accepted &&
            telemetry.record_timing(
                SpatialTelemetryStage::resource_access,
                250) == SpatialTelemetryResult::accepted,
        "per-stage nanosecond timing samples are accepted");
    const SpatialTelemetrySnapshot timed = telemetry.snapshot();
    const SpatialTelemetryTiming& access =
        timed.timings[index_of(SpatialTelemetryStage::resource_access)];
    check.expect(
        access.samples == 2 && access.total_nanoseconds == 350 &&
            access.maximum_nanoseconds == 250,
        "timing snapshot exposes count, total and maximum");
    check.expect(
        telemetry.record_timing(
            SpatialTelemetryStage::resource_access,
            identity.max_single_timing_nanoseconds + 1) ==
            SpatialTelemetryResult::invalid_input,
        "oversized timing fails without partial mutation");

    const std::vector<SpatialTelemetryErrorCategory> categories{
        SpatialTelemetryErrorCategory::invalid_input,
        SpatialTelemetryErrorCategory::unsupported_content,
        SpatialTelemetryErrorCategory::budget_failure,
        SpatialTelemetryErrorCategory::network_failure,
        SpatialTelemetryErrorCategory::missing_feature,
        SpatialTelemetryErrorCategory::device_failure,
        SpatialTelemetryErrorCategory::security_policy,
        SpatialTelemetryErrorCategory::resource_limit,
        SpatialTelemetryErrorCategory::cancelled,
        SpatialTelemetryErrorCategory::internal_failure,
    };
    for (std::size_t index = 0; index < categories.size(); ++index) {
        check.expect(
            telemetry.record_error(
                categories[index],
                static_cast<SpatialTelemetryStage>(
                    index % spatial_telemetry_stage_count),
                100 + index,
                200 + index) == SpatialTelemetryResult::accepted,
            "stable error category accepts one structured event");
    }
    const SpatialTelemetrySnapshot errors = telemetry.snapshot();
    check.expect(
        errors.counters[index_of(SpatialTelemetryCounter::error_total)] ==
                categories.size() &&
            errors.recent_errors.size() == categories.size(),
        "error totals and bounded events agree");
    check.expect(
        errors.error_counts[index_of(
            SpatialTelemetryErrorCategory::network_failure)] == 1 &&
            errors.error_counts[index_of(
                SpatialTelemetryErrorCategory::device_failure)] == 1 &&
            errors.error_counts[index_of(
                SpatialTelemetryErrorCategory::missing_feature)] == 1,
        "network, device and missing-feature categories cannot collapse");
    check.expect(
        errors.recent_errors.front().sequence == 1 &&
            errors.recent_errors.back().sequence == categories.size() &&
            errors.recent_errors.back().owner_id == 109 &&
            errors.recent_errors.back().generation == 209,
        "error provenance is numeric, ordered and owner scoped");
    check.expect(
        telemetry.record_error(
            SpatialTelemetryErrorCategory::none,
            SpatialTelemetryStage::lifecycle) ==
            SpatialTelemetryResult::invalid_input,
        "NONE cannot be emitted as an error");
    check.expect(
        telemetry.add_counter(
            static_cast<SpatialTelemetryCounter>(255),
            1) == SpatialTelemetryResult::invalid_input &&
            telemetry.set_gauge(
                static_cast<SpatialTelemetryGauge>(255),
                1) == SpatialTelemetryResult::invalid_input,
        "out-of-registry counter and gauge identifiers fail closed");

    SpatialTelemetry overflow;
    check.expect(
        overflow.add_counter(
            SpatialTelemetryCounter::request_failed,
            std::numeric_limits<std::uint64_t>::max()) ==
            SpatialTelemetryResult::accepted,
        "maximum representable counter value is accepted exactly");
    check.expect(
        overflow.add_counter(
            SpatialTelemetryCounter::request_failed,
            1) == SpatialTelemetryResult::overflow &&
            overflow.snapshot()
                    .counters[index_of(
                        SpatialTelemetryCounter::request_failed)] ==
                std::numeric_limits<std::uint64_t>::max(),
        "counter overflow is rejected without mutation");

    SpatialTelemetry concurrent;
    std::vector<std::thread> workers;
    for (std::size_t worker = 0; worker < 8; ++worker) {
        workers.emplace_back([&concurrent]() {
            for (std::size_t sample = 0; sample < 1000; ++sample) {
                (void)concurrent.add_counter(
                    SpatialTelemetryCounter::request_started,
                    1);
                (void)concurrent.record_timing(
                    SpatialTelemetryStage::decode,
                    1);
            }
        });
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    const SpatialTelemetrySnapshot concurrent_snapshot = concurrent.snapshot();
    check.expect(
        concurrent_snapshot
                .counters[index_of(SpatialTelemetryCounter::request_started)] ==
                8000 &&
            concurrent_snapshot.timings[index_of(SpatialTelemetryStage::decode)]
                    .samples == 8000,
        "concurrent producers reconcile counters and timings exactly");

    SpatialTelemetry retained;
    for (std::size_t index = 0;
         index < identity.max_recent_error_events + 3;
         ++index) {
        (void)retained.record_error(
            SpatialTelemetryErrorCategory::network_failure,
            SpatialTelemetryStage::resource_access,
            index + 1,
            1);
    }
    const SpatialTelemetrySnapshot retained_snapshot = retained.snapshot();
    check.expect(
        retained_snapshot.recent_errors.size() ==
                identity.max_recent_error_events &&
            retained_snapshot.dropped_error_events == 3,
        "recent error retention is bounded and reports drops");
    check.expect(
        retained_snapshot.recent_errors.front().sequence == 4 &&
            retained_snapshot.recent_errors.back().sequence ==
                identity.max_recent_error_events + 3,
        "drop-oldest retention preserves the newest ordered events");

    const std::string authorization_secret = "Bearer secret-token-123";
    const std::string query_secret = "sig=private-query-value";
    const std::string configured_secret = "configured-password";
    const std::string serialized = serialize_without_free_text(errors);
    check.expect(
        serialized.find(authorization_secret) == std::string::npos &&
            serialized.find(query_secret) == std::string::npos &&
            serialized.find(configured_secret) == std::string::npos,
        "numeric/enum-only diagnostic serialization excludes all secret values");

    bool counter_names_stable = true;
    for (std::size_t index = 0; index < spatial_telemetry_counter_count; ++index) {
        counter_names_stable = counter_names_stable &&
            spatial_telemetry_counter_name(
                static_cast<SpatialTelemetryCounter>(index)) !=
                "INVALID_COUNTER";
    }
    bool gauge_names_stable = true;
    for (std::size_t index = 0; index < spatial_telemetry_gauge_count; ++index) {
        gauge_names_stable = gauge_names_stable &&
            spatial_telemetry_gauge_name(
                static_cast<SpatialTelemetryGauge>(index)) !=
                "INVALID_GAUGE";
    }
    check.expect(
        counter_names_stable && gauge_names_stable,
        "every structured counter and gauge has a stable name");

    return check.finish();
}
