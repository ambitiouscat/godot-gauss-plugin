#include <gdspatial/gaussian/gaussian_renderer_lifecycle.h>

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace {

using gdspatial::gaussian::GaussianArenaOwnerKind;
using gdspatial::gaussian::GaussianArenaPageDefinition;
using gdspatial::gaussian::GaussianLifecyclePhase;
using gdspatial::gaussian::GaussianLifecycleAdmissionResult;
using gdspatial::gaussian::GaussianLifecycleResult;
using gdspatial::gaussian::GaussianLifecycleSnapshot;
using gdspatial::gaussian::GaussianReadinessSubmission;
using gdspatial::gaussian::GaussianRendererBudgetConfig;
using gdspatial::gaussian::GaussianRendererLifecycle;
using gdspatial::gaussian::GaussianUploadRequest;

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
            std::cerr << "[gdspatial-gaussian-lifecycle] FAIL ("
                      << failures_ << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout
            << "[gdspatial-gaussian-lifecycle] PASS (" << checks_
            << " checks; ordered shutdown; 100 load/unload/shutdown cycles"
               " return to the zero baseline)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

[[nodiscard]] GaussianRendererBudgetConfig small_config() {
    GaussianRendererBudgetConfig config;
    config.total_device_budget_bytes = 33792;
    config.resident_bytes = 16384;
    config.staging_bytes = 8192;
    config.upload_bytes_per_frame = 1024;
    config.overlap_pairs_per_view = 1024;
    config.sort_workspace_bytes_per_view = 1024;
    config.incremental_transition_workspace_bytes_per_view = 512;
    config.transition_reserve_limit_bytes = 2048;
    config.quarantined_bytes = 8192;
    config.maximum_page_bytes = 8192;
    config.maximum_active_views = 1;
    config.maximum_pending_uploads = 8;
    config.allocation_alignment_bytes = 256;
    config.page_size_classes_bytes = {1024, 2048, 4096, 8192};
    config.page_size_class_count = 4;
    config.external_fragmentation_ratio_limit_scaled = 500000;
    return config;
}

[[nodiscard]] GaussianArenaPageDefinition make_definition(
    std::string_view identity,
    std::uint64_t unaligned_bytes) {
    GaussianArenaPageDefinition definition;
    definition.identity.content_identity = std::string(identity);
    definition.identity.content_hash = "hash-" + std::string(identity);
    definition.identity.layout_version = 1;
    definition.identity.shader_version = 1;
    definition.unaligned_bytes = unaligned_bytes;
    return definition;
}

[[nodiscard]] GaussianUploadRequest make_unbound_request(
    std::string_view upload_id,
    std::uint64_t unaligned_bytes) {
    GaussianUploadRequest request;
    request.upload_id = std::string(upload_id);
    request.page_identity.content_identity =
        "tile-" + std::string(upload_id);
    request.page_identity.content_hash = "hash-" + std::string(upload_id);
    request.page_identity.layout_version = 1;
    request.page_identity.shader_version = 1;
    request.owner_generation = 1;
    request.unaligned_bytes = unaligned_bytes;
    return request;
}

[[nodiscard]] GaussianUploadRequest make_request(
    std::string_view upload_id,
    const GaussianLifecycleAdmissionResult& admission) {
    GaussianUploadRequest request;
    request.upload_id = std::string(upload_id);
    request.page_identity = admission.admission.handle->identity();
    request.owner_generation =
        admission.admission.handle->generation();
    request.unaligned_bytes =
        admission.admission.handle->unaligned_bytes();
    return request;
}

[[nodiscard]] bool same_live_gauges(
    const GaussianLifecycleSnapshot& left,
    const GaussianLifecycleSnapshot& right) {
    return left.active_pages == right.active_pages &&
        left.quarantined_pages == right.quarantined_pages &&
        left.active_bytes == right.active_bytes &&
        left.quarantined_bytes == right.quarantined_bytes &&
        left.reference_count == right.reference_count &&
        left.staging_committed_bytes == right.staging_committed_bytes &&
        left.queued_count == right.queued_count &&
        left.submitted_count == right.submitted_count &&
        left.cancelled_pending_count == right.cancelled_pending_count &&
        left.pending_readiness == right.pending_readiness &&
        left.retained_readiness_records ==
            right.retained_readiness_records &&
        left.upload_binding_count == right.upload_binding_count;
}

void test_protocol_order(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_renderer_lifecycle(
        "rd0", small_config());
    check.expect(creation.accepted(), "lifecycle created");
    GaussianRendererLifecycle& lifecycle = *creation.lifecycle;

    check.expect(
        lifecycle.phase() == GaussianLifecyclePhase::running &&
            lifecycle.snapshot().terminal_zero(),
        "fresh lifecycle is running at the zero baseline");
    check.expect(
        lifecycle.retire_pages() ==
            GaussianLifecycleResult::invalid_transition,
        "retire before drain rejected");
    check.expect(
        lifecycle.destroy() ==
            GaussianLifecycleResult::invalid_transition,
        "destroy before retire rejected");
    check.expect(
        lifecycle.drain() == GaussianLifecycleResult::invalid_transition,
        "drain before shutdown rejected");

    check.expect(
        lifecycle.admit_page(make_definition("p", 700)).accepted(),
        "running admission works");
    check.expect(
        lifecycle.begin_shutdown() ==
            GaussianLifecycleResult::accepted &&
            lifecycle.begin_shutdown() ==
                GaussianLifecycleResult::accepted,
        "shutdown begins and is idempotent");
    check.expect(
        lifecycle.phase() == GaussianLifecyclePhase::draining,
        "lifecycle is draining");
    check.expect(
        lifecycle.admit_page(make_definition("q", 700)).lifecycle ==
            GaussianLifecycleResult::shutting_down,
        "new page admission rejected after shutdown begins");
    check.expect(
        lifecycle.enqueue_upload(make_unbound_request("u", 700)).lifecycle ==
            GaussianLifecycleResult::shutting_down,
        "new upload admission rejected after shutdown begins");
    check.expect(
        lifecycle.record_readiness(GaussianReadinessSubmission{"o", 1, 1, 1})
                .lifecycle == GaussianLifecycleResult::shutting_down,
        "new readiness admission rejected after shutdown begins");
    check.expect(
        lifecycle.destroy() ==
            GaussianLifecycleResult::invalid_transition,
        "destroy still rejected before retire");
    check.expect(
        lifecycle.drain() == GaussianLifecycleResult::accepted,
        "drain resolves after shutdown begins");
    check.expect(
        lifecycle.drain() == GaussianLifecycleResult::invalid_transition,
        "double drain rejected");
    check.expect(
        lifecycle.retire_pages() == GaussianLifecycleResult::accepted,
        "pages retire after completion");
    check.expect(
        lifecycle.complete_up_to(1).lifecycle ==
            GaussianLifecycleResult::invalid_transition,
        "completions rejected after retirement");
    check.expect(
        lifecycle.destroy() == GaussianLifecycleResult::accepted &&
            lifecycle.phase() == GaussianLifecyclePhase::destroyed,
        "destroy completes the protocol");
    check.expect(
        lifecycle.destroy() ==
            GaussianLifecycleResult::invalid_transition,
        "double destroy rejected");
    check.expect(
        lifecycle.snapshot().terminal_zero(),
        "destroyed lifecycle is at the zero baseline");
}

void test_loaded_cycle(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_renderer_lifecycle(
        "rd0", small_config());
    GaussianRendererLifecycle& lifecycle = *creation.lifecycle;

    const auto page_a =
        lifecycle.admit_page(make_definition("a", 700));
    const auto page_b =
        lifecycle.admit_page(make_definition("b", 1500));
    const auto page_c =
        lifecycle.admit_page(make_definition("c", 700));
    check.expect(
        page_a.accepted() && page_b.accepted() && page_c.accepted(),
        "three pages loaded");
    check.expect(
        lifecycle.enqueue_upload(make_request("u1", page_a)).accepted() &&
            lifecycle.enqueue_upload(make_request("u2", page_b)).accepted(),
        "two uploads loaded");
    const auto frame = lifecycle.begin_frame();
    check.expect(
        frame.submitted_bytes == 1024 && frame.frame_submission_id == 1,
        "running frame submits within the cap");
    check.expect(
        lifecycle.record_readiness(GaussianReadinessSubmission{
            "u1",
            page_a.admission.handle->generation(),
            1,
            1,
        })
            .accepted(),
        "readiness recorded");
    const auto completion = lifecycle.complete_up_to(1);
    check.expect(
        completion.accepted() && completion.readiness_publications == 1 &&
            completion.publications.size() == 1 &&
            completion.publications[0].owner_id == "u1",
        "one completion watermark publishes the finished upload");
    check.expect(
        !lifecycle.snapshot().terminal_zero(),
        "loaded lifecycle is above the baseline");

    const auto frame2 = lifecycle.begin_frame();
    const auto frame3 = lifecycle.begin_frame();
    check.expect(
        frame2.frame_submission_id == 2 &&
            frame3.frame_submission_id == 3 &&
            frame3.slices.size() == 1 &&
            frame3.slices[0].final_slice,
        "second upload reaches a real final submission");
    check.expect(
        lifecycle.record_readiness(GaussianReadinessSubmission{
            "u2",
            page_b.admission.handle->generation(),
            1,
            frame3.frame_submission_id,
        }).accepted(),
        "pending readiness recorded before shutdown");
    check.expect(
        lifecycle.begin_shutdown() == GaussianLifecycleResult::accepted,
        "shutdown begins");
    check.expect(
        lifecycle.drain() == GaussianLifecycleResult::completion_pending,
        "drain waits for externally reported GPU completion");
    check.expect(
        lifecycle.complete_up_to(frame3.frame_submission_id).accepted() &&
            lifecycle.drain() == GaussianLifecycleResult::accepted,
        "external GPU completion allows drain to finish");
    check.expect(
        lifecycle.snapshot().pending_readiness == 0 &&
            lifecycle.snapshot().submitted_count == 0 &&
            lifecycle.snapshot().cancelled_pending_count == 0,
        "drain leaves no pending submissions or readiness");
    check.expect(
        lifecycle.retire_pages() == GaussianLifecycleResult::accepted,
        "pages retire after completion");
    check.expect(
        lifecycle.snapshot().active_pages == 0 &&
            lifecycle.snapshot().quarantined_pages == 0 &&
            lifecycle.snapshot().reference_count == 0,
        "all pages and references retired");
    check.expect(
        lifecycle.destroy() == GaussianLifecycleResult::accepted,
        "destroy completes");
    check.expect(
        lifecycle.snapshot().terminal_zero(),
        "loaded cycle returns to the zero baseline");
}

void test_identity_chain_and_external_completion(CheckContext& check) {
    {
        auto creation =
            gdspatial::gaussian::create_gaussian_renderer_lifecycle(
                "rd0", small_config());
        GaussianRendererLifecycle& lifecycle = *creation.lifecycle;
        const auto admitted =
            lifecycle.admit_page(make_definition("identity-page", 700));
        check.expect(admitted.accepted(), "identity-chain page admitted");
        const auto mismatched =
            lifecycle.enqueue_upload(
                make_unbound_request("different-upload", 700));
        check.expect(
            mismatched.lifecycle ==
                GaussianLifecycleResult::identity_mismatch,
            "upload identity must match an admitted page");
    }

    {
        auto creation =
            gdspatial::gaussian::create_gaussian_renderer_lifecycle(
                "rd0", small_config());
        GaussianRendererLifecycle& lifecycle = *creation.lifecycle;
        const auto admitted =
            lifecycle.admit_page(make_definition("pending-page", 700));
        check.expect(
            admitted.accepted() &&
                lifecycle.enqueue_upload(make_request("pending", admitted))
                    .accepted(),
            "pending upload accepted");
        const auto frame = lifecycle.begin_frame();
        check.expect(
            frame.frame_submission_id == 1 &&
                frame.submitted_bytes == 700,
            "pending upload submitted");
        check.expect(
            lifecycle.begin_shutdown() ==
                GaussianLifecycleResult::accepted,
            "completion test begins shutdown");
        check.expect(
            lifecycle.drain() ==
                    GaussianLifecycleResult::completion_pending &&
                !lifecycle.snapshot().drained,
            "shutdown cannot fabricate GPU completion");
        check.expect(
            lifecycle.complete_up_to(frame.frame_submission_id).accepted(),
            "external completion ingress resolves the submission");
        check.expect(
            lifecycle.drain() == GaussianLifecycleResult::accepted,
            "shutdown drains after externally supplied completion");
    }

    {
        auto creation =
            gdspatial::gaussian::create_gaussian_renderer_lifecycle(
                "rd0", small_config());
        GaussianRendererLifecycle& lifecycle = *creation.lifecycle;
        const auto admitted =
            lifecycle.admit_page(make_definition("chain-page", 700));
        check.expect(
            admitted.accepted() &&
                lifecycle.enqueue_upload(make_request("chain", admitted))
                    .accepted(),
            "correlated page and upload accepted");
        const auto frame = lifecycle.begin_frame();
        const std::uint64_t generation =
            admitted.admission.handle->generation();
        check.expect(
            lifecycle.record_readiness(GaussianReadinessSubmission{
                "chain", generation + 1, 1, frame.frame_submission_id})
                    .lifecycle ==
                GaussianLifecycleResult::identity_mismatch,
            "wrong owner generation rejected");
        check.expect(
            lifecycle.record_readiness(GaussianReadinessSubmission{
                "chain", generation, 2, frame.frame_submission_id})
                    .lifecycle ==
                GaussianLifecycleResult::identity_mismatch,
            "wrong layout version rejected");
        check.expect(
            lifecycle.record_readiness(GaussianReadinessSubmission{
                "chain", generation, 1, frame.frame_submission_id + 1})
                    .lifecycle ==
                GaussianLifecycleResult::identity_mismatch,
            "wrong submission id rejected");
        check.expect(
            lifecycle.record_readiness(GaussianReadinessSubmission{
                "chain", generation, 1, frame.frame_submission_id})
                    .accepted(),
            "fully correlated readiness accepted");
        const auto completion =
            lifecycle.complete_up_to(frame.frame_submission_id);
        check.expect(
            completion.accepted() &&
                completion.publications.size() == 1 &&
                completion.publications[0].owner_id == "chain" &&
                completion.publications[0].owner_generation == generation &&
                lifecycle.snapshot().retained_readiness_records == 0 &&
                lifecycle.snapshot().upload_binding_count == 0,
            "matching completion publishes identity and releases live bindings");
    }
}

void test_zero_submission_cycle(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_renderer_lifecycle(
        "rd0", small_config());
    GaussianRendererLifecycle& lifecycle = *creation.lifecycle;
    check.expect(
        lifecycle.begin_shutdown() == GaussianLifecycleResult::accepted &&
            lifecycle.drain() == GaussianLifecycleResult::accepted &&
            lifecycle.retire_pages() == GaussianLifecycleResult::accepted &&
            lifecycle.destroy() == GaussianLifecycleResult::accepted,
        "zero-submission shutdown completes without a watermark");
    check.expect(
        lifecycle.snapshot().terminal_zero(),
        "zero-submission cycle returns to the zero baseline");
}

void test_hundred_cycles(CheckContext& check) {
    auto baseline_creation =
        gdspatial::gaussian::create_gaussian_renderer_lifecycle(
            "rd0", small_config());
    const auto baseline = baseline_creation.lifecycle->snapshot();

    bool iterations_ok = true;
    for (int iteration = 0; iteration < 100; ++iteration) {
        auto creation =
            gdspatial::gaussian::create_gaussian_renderer_lifecycle(
                "rd0", small_config());
        GaussianRendererLifecycle& lifecycle = *creation.lifecycle;
        const std::string tag = std::to_string(iteration);
        const auto bytes_a =
            700 + static_cast<std::uint64_t>(iteration % 3) * 100;
        const auto page_a = lifecycle.admit_page(
            make_definition("pa" + tag, bytes_a));
        const auto page_b = lifecycle.admit_page(
            make_definition("pb" + tag, 1500));
        if (!page_a.accepted() || !page_b.accepted() ||
            !lifecycle.enqueue_upload(make_request("ua" + tag, page_a))
                 .accepted() ||
            !lifecycle.enqueue_upload(make_request("ub" + tag, page_b))
                 .accepted()) {
            iterations_ok = false;
            break;
        }
        const auto frame = lifecycle.begin_frame();
        if (!frame.accepted() || frame.submitted_bytes == 0) {
            iterations_ok = false;
            break;
        }
        if (!lifecycle
                 .record_readiness(GaussianReadinessSubmission{
                     "ua" + tag,
                     page_a.admission.handle->generation(),
                     1,
                     frame.frame_submission_id,
                 })
                 .accepted()) {
            iterations_ok = false;
            break;
        }
        if (!lifecycle.complete_up_to(frame.frame_submission_id).accepted()) {
            iterations_ok = false;
            break;
        }
        if (lifecycle.begin_shutdown() !=
                GaussianLifecycleResult::accepted ||
            lifecycle.drain() != GaussianLifecycleResult::accepted ||
            lifecycle.retire_pages() !=
                GaussianLifecycleResult::accepted ||
            lifecycle.destroy() != GaussianLifecycleResult::accepted) {
            iterations_ok = false;
            break;
        }
        const auto state = lifecycle.snapshot();
        if (!state.terminal_zero() ||
            !same_live_gauges(state, baseline)) {
            iterations_ok = false;
            break;
        }
    }
    check.expect(
        iterations_ok,
        "100 load/unload/shutdown cycles return to the declared zero baseline");
}

void test_partial_upload_retirement(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_renderer_lifecycle(
        "rd0", small_config());
    GaussianRendererLifecycle& lifecycle = *creation.lifecycle;
    const auto page =
        lifecycle.admit_page(make_definition("replace-during-upload", 1500));
    check.expect(
        page.accepted() &&
            lifecycle.enqueue_upload(
                make_request("replace-upload", page)).accepted(),
        "replacement subject admitted and queued");
    const auto first_frame = lifecycle.begin_frame();
    check.expect(
        first_frame.accepted() &&
            first_frame.frame_submission_id == 1 &&
            first_frame.submitted_bytes == 1024 &&
            first_frame.slices.size() == 1 &&
            first_frame.slices[0].source_offset_bytes == 0 &&
            !first_frame.slices[0].final_slice,
        "physical upload is partial before replacement");
    check.expect(
        lifecycle.cancel_page_uploads(page.admission.handle) ==
            GaussianLifecycleResult::accepted &&
            lifecycle.snapshot().cancelled_pending_count == 1 &&
            lifecycle.snapshot().upload_binding_count == 0,
        "replacement cancels the page upload and its identity binding");
    const std::uint64_t retirement_submission =
        lifecycle.reserve_completion_submission();
    check.expect(
        retirement_submission == 2 &&
            lifecycle.retire_page(
                page.admission.handle, retirement_submission) ==
                GaussianLifecycleResult::accepted,
        "retirement proof shares the upload submission sequence");
    check.expect(
        lifecycle.begin_shutdown() == GaussianLifecycleResult::accepted &&
            lifecycle.drain() ==
                GaussianLifecycleResult::completion_pending,
        "shutdown waits for the real retirement completion");
    const auto completion =
        lifecycle.complete_up_to(retirement_submission);
    check.expect(
        completion.accepted() &&
            lifecycle.snapshot().active_pages == 0 &&
            lifecycle.snapshot().quarantined_pages == 0 &&
            lifecycle.snapshot().staging_committed_bytes == 0,
        "retirement completion releases the page and cancelled staging");
    check.expect(
        lifecycle.drain() == GaussianLifecycleResult::accepted &&
            lifecycle.retire_pages() ==
                GaussianLifecycleResult::accepted &&
            lifecycle.destroy() == GaussianLifecycleResult::accepted &&
            lifecycle.snapshot().terminal_zero(),
        "partial-upload replacement reaches the terminal-zero baseline");
}

void test_multiple_pages_complete_in_one_frame(CheckContext& check) {
    auto creation = gdspatial::gaussian::create_gaussian_renderer_lifecycle(
        "rd-shared-frame", small_config());
    check.expect(creation.accepted(), "shared-frame lifecycle created");
    GaussianRendererLifecycle& lifecycle = *creation.lifecycle;
    const auto left =
        lifecycle.admit_page(make_definition("shared-left", 400));
    const auto right =
        lifecycle.admit_page(make_definition("shared-right", 400));
    check.expect(
        left.accepted() && right.accepted() &&
            lifecycle.enqueue_upload(make_request("upload-left", left))
                .accepted() &&
            lifecycle.enqueue_upload(make_request("upload-right", right))
                .accepted(),
        "two pages enter one bounded upload frame");
    const auto frame = lifecycle.begin_frame();
    check.expect(
        frame.accepted() && frame.frame_submission_id == 1 &&
            frame.slices.size() == 2 && frame.slices[0].final_slice &&
            frame.slices[1].final_slice &&
            frame.submitted_bytes == 800,
        "both pages finish under one physical frame id");
    check.expect(
        lifecycle
                .record_readiness(GaussianReadinessSubmission{
                    "upload-left",
                    left.admission.handle->generation(),
                    1,
                    frame.frame_submission_id,
                })
                .accepted() &&
            lifecycle
                .record_readiness(GaussianReadinessSubmission{
                    "upload-right",
                    right.admission.handle->generation(),
                    1,
                    frame.frame_submission_id,
                })
                .accepted(),
        "both page identities bind to the shared completion unit");
    const auto completed =
        lifecycle.complete_up_to(frame.frame_submission_id);
    check.expect(
        completed.accepted() && completed.publications.size() == 2 &&
            lifecycle.snapshot().pending_readiness == 0 &&
            lifecycle.snapshot().upload_binding_count == 0 &&
            lifecycle.snapshot().staging_committed_bytes == 0,
        "one proven completion publishes both pages and releases staging");

    const std::uint64_t retirement =
        lifecycle.reserve_completion_submission();
    check.expect(
        retirement == 2 &&
            lifecycle.retire_page(left.admission.handle, retirement) ==
                GaussianLifecycleResult::accepted &&
            lifecycle.retire_page(right.admission.handle, retirement) ==
                GaussianLifecycleResult::accepted &&
            lifecycle.complete_up_to(retirement).accepted() &&
            lifecycle.begin_shutdown() == GaussianLifecycleResult::accepted &&
            lifecycle.drain() == GaussianLifecycleResult::accepted &&
            lifecycle.retire_pages() == GaussianLifecycleResult::accepted &&
            lifecycle.destroy() == GaussianLifecycleResult::accepted &&
            lifecycle.snapshot().terminal_zero(),
        "shared-frame pages retire and shut down at terminal zero");
}

void test_names(CheckContext& check) {
    bool all_named = true;
    for (int value = 0;
         value <=
         static_cast<int>(GaussianLifecycleResult::component_failure);
         ++value) {
        if (gdspatial::gaussian::gaussian_lifecycle_result_name(
                static_cast<GaussianLifecycleResult>(value)) == "UNKNOWN") {
            all_named = false;
        }
    }
    check.expect(all_named, "every lifecycle result has a stable name");
    check.expect(
        gdspatial::gaussian::gaussian_lifecycle_phase_name(
            GaussianLifecyclePhase::running) == "running" &&
            gdspatial::gaussian::gaussian_lifecycle_phase_name(
                GaussianLifecyclePhase::draining) == "draining" &&
            gdspatial::gaussian::gaussian_lifecycle_phase_name(
                GaussianLifecyclePhase::retired) == "retired" &&
            gdspatial::gaussian::gaussian_lifecycle_phase_name(
                GaussianLifecyclePhase::destroyed) == "destroyed",
        "phase names are stable");
}

} // namespace

int main() {
    CheckContext check;
    test_protocol_order(check);
    test_loaded_cycle(check);
    test_identity_chain_and_external_completion(check);
    test_zero_submission_cycle(check);
    test_hundred_cycles(check);
    test_partial_upload_retirement(check);
    test_multiple_pages_complete_in_one_frame(check);
    test_names(check);
    return check.finish();
}
