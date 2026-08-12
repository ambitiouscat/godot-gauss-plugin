#include <gdspatial/core/spatial_telemetry.h>
#include <gdspatial/core/spatial_tileset_lifecycle.h>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string_view>
#include <vector>

namespace {

using gdspatial::SpatialContentOwnerTag;
using gdspatial::SpatialReadinessOverlay;
using gdspatial::SpatialReadinessResult;
using gdspatial::SpatialRefinementMode;
using gdspatial::SpatialTelemetry;
using gdspatial::SpatialTelemetryErrorCategory;
using gdspatial::SpatialTelemetryResult;
using gdspatial::SpatialTelemetryStage;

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
            std::cerr << "[gdspatial-core-only-integration] FAIL ("
                      << failures_ << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-core-only-integration] PASS (" << checks_
                  << " checks; missing-feature + delayed/stale completion)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

enum class FakeContentKind {
    gaussian,
    mesh_3d_tiles,
};

enum class FakeSubmitResult {
    accepted,
    missing_feature,
    transition_failure,
};

struct FakeAdapterSnapshot final {
    std::size_t pending_uploads = 0;
    std::uint64_t missing_gaussian = 0;
    std::uint64_t missing_mesh = 0;
};

// This fake is deliberately defined in the headless test executable. It owns
// no product feature target and makes GPU completion an explicit test trigger.
class CoreOnlyFakeAdapter final {
public:
    CoreOnlyFakeAdapter(
        SpatialReadinessOverlay& readiness,
        SpatialTelemetry& telemetry,
        bool feature_registered)
        : readiness_(readiness),
          telemetry_(telemetry),
          feature_registered_(feature_registered) {}

    [[nodiscard]] FakeSubmitResult submit(
        FakeContentKind kind,
        const SpatialContentOwnerTag& tag) {
        if (!feature_registered_) {
            if (kind == FakeContentKind::gaussian) {
                ++missing_gaussian_;
            } else {
                ++missing_mesh_;
            }
            const SpatialReadinessResult failed = readiness_.fail_content(tag);
            const SpatialTelemetryResult reported = telemetry_.record_error(
                SpatialTelemetryErrorCategory::missing_feature,
                SpatialTelemetryStage::decode,
                tag.adapter_owner_id,
                tag.content_generation);
            return failed == SpatialReadinessResult::accepted &&
                    reported == SpatialTelemetryResult::accepted
                ? FakeSubmitResult::missing_feature
                : FakeSubmitResult::transition_failure;
        }

        if (readiness_.mark_decoded(tag) != SpatialReadinessResult::accepted ||
            readiness_.mark_main_prepared(tag) !=
                SpatialReadinessResult::accepted ||
            readiness_.mark_upload_submitted(tag) !=
                SpatialReadinessResult::accepted) {
            return FakeSubmitResult::transition_failure;
        }
        pending_.push_back(tag);
        return FakeSubmitResult::accepted;
    }

    [[nodiscard]] SpatialReadinessResult trigger_completion(
        const SpatialContentOwnerTag& callback_tag) {
        const SpatialReadinessResult result =
            readiness_.mark_gpu_completion(callback_tag, true);
        if (result == SpatialReadinessResult::accepted) {
            const auto pending = std::find(
                pending_.begin(),
                pending_.end(),
                callback_tag);
            if (pending != pending_.end()) {
                pending_.erase(pending);
            }
        }
        return result;
    }

    [[nodiscard]] FakeAdapterSnapshot snapshot() const noexcept {
        return {
            pending_.size(),
            missing_gaussian_,
            missing_mesh_,
        };
    }

private:
    SpatialReadinessOverlay& readiness_;
    SpatialTelemetry& telemetry_;
    bool feature_registered_ = false;
    std::vector<SpatialContentOwnerTag> pending_;
    std::uint64_t missing_gaussian_ = 0;
    std::uint64_t missing_mesh_ = 0;
};

[[nodiscard]] SpatialContentOwnerTag make_tag(
    std::uint64_t tileset_owner,
    std::uint64_t adapter_owner,
    std::uint64_t content,
    std::uint64_t tileset_generation,
    std::uint64_t content_generation) {
    return {
        tileset_owner,
        adapter_owner,
        content,
        tileset_generation,
        content_generation,
    };
}

void verify_missing_feature(
    CheckContext& check,
    SpatialTelemetry& telemetry,
    FakeContentKind kind,
    std::uint64_t owner,
    std::string_view label) {
    SpatialReadinessOverlay readiness(owner);
    const SpatialContentOwnerTag ancestor = make_tag(owner, 1, 10, 1, 1);
    const SpatialContentOwnerTag content = make_tag(owner, 2, 20, 1, 1);
    check.expect(
        readiness.consume_cesium_selection_groups(
            1,
            1,
            {{1, SpatialRefinementMode::replace, true, ancestor, {content}}}) ==
            SpatialReadinessResult::accepted,
        label);

    CoreOnlyFakeAdapter adapter(readiness, telemetry, false);
    check.expect(
        adapter.submit(kind, content) == FakeSubmitResult::missing_feature,
        label);
    check.expect(
        readiness.commit_at_frame_boundary(1, 1) ==
            SpatialReadinessResult::incomplete,
        label);
    const gdspatial::SpatialReadinessSnapshot snapshot = readiness.snapshot();
    check.expect(
        snapshot.render_ready_content == 0 &&
            snapshot.displayable_content == 0 &&
            snapshot.terminal_content == 1 &&
            snapshot.ancestor_displayable &&
            !snapshot.replacement_committed,
        label);
    check.expect(
        !readiness.is_displayable(content) && readiness.is_displayable(ancestor) &&
            readiness.displayable_content().size() == 1,
        label);
}

void verify_replace_delay_and_stale_completion(
    CheckContext& check,
    SpatialTelemetry& telemetry) {
    constexpr std::uint64_t owner = 300;
    SpatialReadinessOverlay readiness(owner);
    const SpatialContentOwnerTag ancestor = make_tag(owner, 30, 40, 5, 1);
    const SpatialContentOwnerTag current = make_tag(owner, 31, 50, 5, 2);
    const SpatialContentOwnerTag stale = make_tag(owner, 31, 50, 5, 1);
    const SpatialContentOwnerTag wrong_owner = make_tag(owner, 32, 50, 5, 2);
    check.expect(
        readiness.consume_cesium_selection_groups(
            5,
            7,
            {{1, SpatialRefinementMode::replace, true, ancestor, {current}}}) ==
            SpatialReadinessResult::accepted,
        "REPLACE selection is admitted");

    CoreOnlyFakeAdapter adapter(readiness, telemetry, true);
    check.expect(
        adapter.submit(FakeContentKind::gaussian, current) ==
                FakeSubmitResult::accepted &&
            adapter.snapshot().pending_uploads == 1,
        "fake adapter delays current-generation upload completion");
    check.expect(
        readiness.commit_at_frame_boundary(5, 7) ==
                SpatialReadinessResult::incomplete &&
            readiness.is_displayable(ancestor) &&
            !readiness.is_displayable(current) &&
            readiness.snapshot().render_ready_content == 0,
        "REPLACE retains its ancestor while upload completion is delayed");
    check.expect(
        adapter.trigger_completion(stale) ==
                SpatialReadinessResult::stale_generation &&
            adapter.trigger_completion(wrong_owner) ==
                SpatialReadinessResult::owner_mismatch &&
            adapter.snapshot().pending_uploads == 1 &&
            readiness.snapshot().render_ready_content == 0,
        "stale and wrong-owner callbacks cannot publish readiness");
    check.expect(
        adapter.trigger_completion(current) == SpatialReadinessResult::accepted &&
            adapter.snapshot().pending_uploads == 0 &&
            readiness.snapshot().render_ready_content == 1 &&
            readiness.is_displayable(ancestor) &&
            !readiness.is_displayable(current),
        "only matching completion establishes pre-publication readiness");
    check.expect(
        readiness.commit_at_frame_boundary(5, 7) ==
                SpatialReadinessResult::committed &&
            !readiness.is_displayable(ancestor) &&
            readiness.is_displayable(current) &&
            readiness.snapshot().replacement_committed,
        "matching REPLACE completion publishes only at a frame boundary");
}

void verify_add_delay_and_stale_completion(
    CheckContext& check,
    SpatialTelemetry& telemetry) {
    constexpr std::uint64_t owner = 400;
    SpatialReadinessOverlay readiness(owner);
    const SpatialContentOwnerTag parent = make_tag(owner, 40, 60, 8, 1);
    const SpatialContentOwnerTag current = make_tag(owner, 41, 70, 8, 3);
    const SpatialContentOwnerTag stale = make_tag(owner, 41, 70, 8, 2);
    check.expect(
        readiness.consume_cesium_selection_groups(
            8,
            9,
            {{1, SpatialRefinementMode::add, true, parent, {current}}}) ==
            SpatialReadinessResult::accepted,
        "ADD selection is admitted");

    CoreOnlyFakeAdapter adapter(readiness, telemetry, true);
    check.expect(
        adapter.submit(FakeContentKind::mesh_3d_tiles, current) ==
                FakeSubmitResult::accepted &&
            readiness.commit_at_frame_boundary(8, 9) ==
                SpatialReadinessResult::incomplete &&
            readiness.is_displayable(parent) &&
            !readiness.is_displayable(current),
        "ADD retains its parent while upload completion is delayed");
    check.expect(
        adapter.trigger_completion(stale) ==
                SpatialReadinessResult::stale_generation &&
            readiness.snapshot().render_ready_content == 0 &&
            adapter.snapshot().pending_uploads == 1,
        "stale ADD completion cannot publish readiness");
    check.expect(
        adapter.trigger_completion(current) == SpatialReadinessResult::accepted &&
            readiness.commit_at_frame_boundary(8, 9) ==
                SpatialReadinessResult::committed &&
            readiness.is_displayable(parent) &&
            readiness.is_displayable(current),
        "matching ADD completion publishes the child and retains its parent");
}

} // namespace

int main() {
    CheckContext check;
    SpatialTelemetry telemetry;

    check.expect(
        gdspatial::spatial_telemetry_error_category_name(
            SpatialTelemetryErrorCategory::missing_feature) ==
            "MISSING_FEATURE",
        "missing feature has one stable explicit category");
    verify_missing_feature(
        check,
        telemetry,
        FakeContentKind::gaussian,
        100,
        "Core-only Gaussian content fails closed and never becomes ready");
    verify_missing_feature(
        check,
        telemetry,
        FakeContentKind::mesh_3d_tiles,
        200,
        "Core-only Mesh content fails closed and never becomes ready");

    const gdspatial::SpatialTelemetrySnapshot missing = telemetry.snapshot();
    check.expect(
        missing.error_counts[static_cast<std::size_t>(
            SpatialTelemetryErrorCategory::missing_feature)] == 2 &&
            missing.recent_errors.size() == 2 &&
            missing.recent_errors[0].owner_id == 2 &&
            missing.recent_errors[1].owner_id == 2,
        "both unsupported Core-only feature kinds emit structured errors");

    verify_replace_delay_and_stale_completion(check, telemetry);
    verify_add_delay_and_stale_completion(check, telemetry);
    return check.finish();
}
