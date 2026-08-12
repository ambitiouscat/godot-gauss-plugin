#include <gdspatial/core/spatial_view_context.h>

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string_view>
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
            std::cerr << "[gdspatial-view-context] FAIL (" << failures_ << "/"
                      << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-view-context] PASS (" << checks_
                  << " checks; two explicit views, isolated selections/workspaces, no fallback)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

[[nodiscard]] std::array<double, 16> identity_matrix() {
    return {
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0,
    };
}

[[nodiscard]] gdspatial::SpatialViewInput view_input(
    gdspatial::SpatialViewSourceKind source,
    std::uint64_t camera,
    std::uint64_t viewport,
    std::uint32_t width,
    std::uint32_t height,
    double translation) {
    gdspatial::SpatialViewInput input;
    input.source = source;
    input.camera_owner_id = camera;
    input.viewport_owner_id = viewport;
    input.view_matrix = identity_matrix();
    input.view_matrix[12] = translation;
    input.projection_matrix = identity_matrix();
    input.projection_matrix[0] = 1.5;
    input.projection_matrix[5] = 2.0;
    input.viewport_width = width;
    input.viewport_height = height;
    input.subview_count = 1;
    return input;
}

[[nodiscard]] gdspatial::SpatialContentOwnerTag content_tag(
    std::uint64_t tileset,
    std::uint64_t adapter,
    std::uint64_t content) {
    return {tileset, adapter, content, 1, 1};
}

} // namespace

int main() {
    using namespace gdspatial;

    CheckContext check;
    const SpatialViewContextIdentity& identity = spatial_view_context_identity();
    check.expect(
        identity.id == "gdspatial.core.view_context.internal.v1" &&
            identity.explicit_registration_required &&
            !identity.default_camera_fallback_allowed,
        "view identity requires explicit registration without camera fallback");
    check.expect(
        !identity.workspace_shareable_across_views &&
            !identity.resident_content_owned &&
            !identity.feature_device_allocations_owned &&
            identity.max_selected_content_per_view == 1048576,
        "view context owns only bounded camera-dependent state");

    SpatialBudgetCoordinator coordinator(
        10,
        {
            4096,
            2048,
            2048,
            1024,
            512,
            3072,
            4,
        });
    check.expect(
        coordinator.valid() &&
            coordinator.register_world(20) == SpatialBudgetResult::accepted &&
            coordinator.register_view(101, 20) == SpatialBudgetResult::accepted &&
            coordinator.register_view(102, 20) == SpatialBudgetResult::accepted,
        "two view budget domains register under one world");

    SpatialViewContext invalid(
        999,
        20,
        10,
        coordinator,
        "gaussian-sort-v1",
        "gaussian-pipeline-v1");
    check.expect(!invalid.valid(), "unregistered view context fails closed");

    {
        SpatialViewContext runtime(
            101,
            20,
            10,
            coordinator,
            "gaussian-sort-v1",
            "gaussian-pipeline-v1");
        SpatialViewContext editor(
            102,
            20,
            10,
            coordinator,
            "mesh-cull-v1",
            "mesh-pipeline-v1");
        check.expect(runtime.valid() && editor.valid(), "two explicit contexts are valid");

        check.expect(
            runtime.begin_frame(128) == SpatialViewContextResult::no_valid_view &&
                runtime.snapshot().no_view_frames == 1 &&
                runtime.snapshot().workspace_tickets == 0,
            "absence of a registered camera input is observable and submits no workspace");

        SpatialViewInput invalid_input = view_input(
            SpatialViewSourceKind::runtime_camera,
            1001,
            2001,
            1920,
            1080,
            0.0);
        invalid_input.view_matrix[4] = std::numeric_limits<double>::quiet_NaN();
        check.expect(
            runtime.update_input(invalid_input) ==
                    SpatialViewContextResult::invalid_input &&
                !runtime.snapshot().has_valid_input &&
                runtime.snapshot().rejected_inputs == 1,
            "non-finite camera input clears view-driven admission");

        const SpatialViewInput runtime_input = view_input(
            SpatialViewSourceKind::runtime_camera,
            1001,
            2001,
            1920,
            1080,
            10.0);
        const SpatialViewInput editor_input = view_input(
            SpatialViewSourceKind::editor_camera,
            1002,
            2002,
            960,
            540,
            -25.0);
        check.expect(
            runtime.update_input(runtime_input) == SpatialViewContextResult::accepted &&
                runtime.update_input(runtime_input) ==
                    SpatialViewContextResult::unchanged &&
                editor.update_input(editor_input) == SpatialViewContextResult::accepted,
            "runtime and editor inputs register explicitly and idempotently");
        check.expect(
            runtime.begin_frame(128) == SpatialViewContextResult::accepted &&
                editor.begin_frame(192) == SpatialViewContextResult::accepted,
            "each view admits its own first workspace");

        const SpatialViewContextSnapshot runtime_first = runtime.snapshot();
        const SpatialViewContextSnapshot editor_first = editor.snapshot();
        check.expect(
            runtime_first.workspace_identity != editor_first.workspace_identity &&
                runtime_first.workspace_capacity_bytes == 128 &&
                editor_first.workspace_capacity_bytes == 192 &&
                runtime_first.frame_generation == 1 &&
                editor_first.frame_generation == 1,
            "different view transforms and resolutions produce independent workspace state");

        const std::vector<SpatialContentOwnerTag> runtime_selection{
            content_tag(301, 401, 501),
            content_tag(301, 401, 502),
        };
        const std::vector<SpatialContentOwnerTag> editor_selection{
            content_tag(301, 401, 502),
        };
        check.expect(
            runtime.replace_selected_set(301, 1, runtime_selection) ==
                    SpatialViewContextResult::accepted &&
                editor.replace_selected_set(301, 1, editor_selection) ==
                    SpatialViewContextResult::accepted,
            "the same resident content may appear in independent per-view selected sets");
        check.expect(
            runtime.selected_set(301)->selected_content.size() == 2 &&
                editor.selected_set(301)->selected_content.size() == 1,
            "selected sets do not overwrite one another");
        check.expect(
            runtime.replace_selected_set(301, 1, runtime_selection) ==
                SpatialViewContextResult::stale_generation,
            "selection generations are monotonic per view and tileset");

        std::vector<SpatialContentOwnerTag> duplicate_selection{
            content_tag(302, 402, 601),
            content_tag(302, 402, 601),
        };
        check.expect(
            runtime.replace_selected_set(302, 1, duplicate_selection) ==
                SpatialViewContextResult::invalid_input,
            "duplicate selected content fails closed");

        SpatialViewInput moved_runtime = runtime_input;
        moved_runtime.view_matrix[12] = 11.0;
        check.expect(
            runtime.update_input(moved_runtime) == SpatialViewContextResult::accepted &&
                !runtime.selected_set(301).has_value() &&
                editor.selected_set(301).has_value(),
            "mutating one camera invalidates only that view selection");
        check.expect(
            runtime.begin_frame(256) == SpatialViewContextResult::accepted &&
                runtime.snapshot().workspace_tickets == 2 &&
                runtime.snapshot().workspace_capacity_bytes == 256 &&
                editor.snapshot().workspace_tickets == 1,
            "workspace growth and tickets remain isolated per view");
        check.expect(
            runtime.begin_frame(513) == SpatialViewContextResult::budget_denied &&
                runtime.snapshot().denied_workspace_frames == 1 &&
                editor.snapshot().state == SpatialViewContextState::ready,
            "one view budget denial does not poison another view");

        check.expect(
            runtime.clear_input() == SpatialViewContextResult::cleared &&
                runtime.begin_frame(64) == SpatialViewContextResult::no_valid_view &&
                runtime.snapshot().workspace_capacity_bytes == 256,
            "cleared input becomes idle without an implicit default camera");

        check.expect(
            runtime.begin_shutdown() == SpatialViewContextResult::shutdown_started &&
                runtime.finish_shutdown(false) ==
                    SpatialViewContextResult::drain_pending &&
                runtime.finish_shutdown(true) ==
                    SpatialViewContextResult::shutdown_complete,
            "runtime workspace remains charged until feature-fence drain acknowledgement");
        check.expect(
            editor.begin_shutdown() == SpatialViewContextResult::shutdown_started &&
                editor.finish_shutdown(true) ==
                    SpatialViewContextResult::shutdown_complete,
            "editor workspace drains independently");
    }

    check.expect(
        coordinator.remove_view(101) == SpatialBudgetResult::released &&
            coordinator.remove_view(102) == SpatialBudgetResult::released &&
            coordinator.remove_world(20) == SpatialBudgetResult::released,
        "reverse teardown removes views before world");
    const SpatialBudgetSnapshot final = coordinator.snapshot();
    check.expect(
        final.registered_views == 0 && final.registered_worlds == 0 &&
            final.active_tickets == 0 && final.view_workspace_reserved == 0 &&
            final.view_workspace_committed == 0 &&
            final.view_workspace_pending_retirement == 0,
        "view accounting reconciles to exact zero");

    return check.finish();
}
