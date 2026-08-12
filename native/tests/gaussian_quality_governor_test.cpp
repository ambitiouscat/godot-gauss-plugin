#include "core/gaussian_quality_governor.h"

#include <CesiumGeospatial/Ellipsoid.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string_view>
#include <vector>

namespace {

using gdspatial::GaussianQualityGovernor;
using gdspatial::GaussianQualityGovernorConfig;
using gdspatial::GaussianQualityGovernorSnapshot;
using gdspatial::GaussianQualityState;
using Cesium3DTilesSelection::ViewState;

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
            std::cerr << "[gdspatial-gaussian-quality-governor] FAIL ("
                      << failures_ << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-gaussian-quality-governor] PASS ("
                  << checks_ << " checks; explicit clock and ViewState fixture)\n";
        return EXIT_SUCCESS;
    }

private:
    std::size_t checks_ = 0;
    std::size_t failures_ = 0;
};

constexpr double pi = 3.141592653589793238462643383279502884;

[[nodiscard]] ViewState make_view(
    double distance = 500.0,
    double vertical_fov = pi / 3.0,
    double horizontal_fov = pi / 3.0,
    glm::dvec2 viewport = glm::dvec2(1280.0, 720.0)) {
    return ViewState(
        glm::dvec3(0.0, 0.0, distance),
        glm::dvec3(0.0, 0.0, -1.0),
        glm::dvec3(0.0, 1.0, 0.0),
        viewport,
        vertical_fov,
        horizontal_fov,
        CesiumGeospatial::Ellipsoid::UNIT_SPHERE);
}

[[nodiscard]] GaussianQualityGovernorConfig test_config() {
    GaussianQualityGovernorConfig config;
    config.interactive_maximum_screen_space_error = 1024.0;
    config.settled_maximum_screen_space_error = 16.0;
    config.interactive_render_scale = 0.5;
    config.settled_render_scale = 1.0;
    config.settle_delay_seconds = 0.25;
    config.enable_interactive_enhancement = false;
    return config;
}

void expect_interactive(
    CheckContext& check,
    const GaussianQualityGovernorSnapshot& snapshot,
    std::uint64_t generation,
    std::string_view label) {
    check.expect(snapshot.enabled, label);
    check.expect(snapshot.state == GaussianQualityState::interactive, label);
    check.expect(snapshot.camera_generation == generation, label);
    check.expect(
        snapshot.effective_maximum_screen_space_error == 1024.0,
        label);
    check.expect(snapshot.effective_render_scale == 0.5, label);
    check.expect(!snapshot.enhancement_enabled, label);
}

} // namespace

int main() {
    using namespace std::chrono_literals;
    using Clock = GaussianQualityGovernor::Clock;

    CheckContext check;
    const GaussianQualityGovernorConfig config = test_config();
    const ViewState base_view = make_view();
    const Clock::time_point t0{};

    GaussianQualityGovernor governor;
    const GaussianQualityGovernorSnapshot first =
        governor.update({base_view}, config, t0);
    expect_interactive(check, first, 1, "first view starts interactive at generation 1");
    check.expect(first.settle_elapsed_seconds == 0.0, "first view has no settle elapsed time");

    const GaussianQualityGovernorSnapshot near_settle =
        governor.update({base_view}, config, t0 + 249ms);
    check.expect(
        near_settle.state == GaussianQualityState::interactive &&
            near_settle.camera_generation == 1 &&
            near_settle.effective_maximum_screen_space_error == 1024.0 &&
            near_settle.effective_render_scale == 0.5 &&
            !near_settle.enhancement_enabled &&
            near_settle.settle_elapsed_seconds < 0.25,
        "the same view remains interactive at 249ms");

    const GaussianQualityGovernorSnapshot settled =
        governor.update({base_view}, config, t0 + 250ms);
    check.expect(
        settled.state == GaussianQualityState::settled &&
            settled.camera_generation == 1 &&
            settled.effective_maximum_screen_space_error == 16.0 &&
            settled.effective_render_scale == 1.0 &&
            settled.enhancement_enabled &&
            settled.settle_elapsed_seconds >= 0.25,
        "the same view settles at 250ms with final quality");

    const ViewState moved_camera = make_view(501.0);
    const GaussianQualityGovernorSnapshot camera_changed =
        governor.update({moved_camera}, config, t0 + 300ms);
    expect_interactive(
        check,
        camera_changed,
        2,
        "a material camera change immediately starts generation 2");

    const ViewState changed_projection = make_view(501.0, pi / 4.0, pi / 4.0);
    const GaussianQualityGovernorSnapshot projection_changed =
        governor.update({changed_projection}, config, t0 + 301ms);
    expect_interactive(
        check,
        projection_changed,
        3,
        "a material projection change immediately starts generation 3");

    const ViewState changed_viewport =
        make_view(501.0, pi / 4.0, pi / 4.0, glm::dvec2(1920.0, 1080.0));
    const GaussianQualityGovernorSnapshot viewport_changed =
        governor.update({changed_viewport}, config, t0 + 302ms);
    expect_interactive(
        check,
        viewport_changed,
        4,
        "a material viewport change immediately starts generation 4");

    const ViewState tiny_viewport_perturbation =
        make_view(
            501.0,
            pi / 4.0,
            pi / 4.0,
            glm::dvec2(1920.0 + 1.0e-8, 1080.0));
    const GaussianQualityGovernorSnapshot tiny_perturbation =
        governor.update({tiny_viewport_perturbation}, config, t0 + 600ms);
    check.expect(
        tiny_perturbation.state == GaussianQualityState::settled &&
            tiny_perturbation.camera_generation == 4 &&
            tiny_perturbation.effective_maximum_screen_space_error == 16.0 &&
            tiny_perturbation.effective_render_scale == 1.0 &&
            tiny_perturbation.enhancement_enabled,
        "a viewport perturbation below tolerance does not increment generation");

    governor.reset();
    check.expect(
        !governor.snapshot().enabled &&
            governor.snapshot().camera_generation == 0 &&
            governor.snapshot().state == GaussianQualityState::settled,
        "reset clears the governor snapshot");

    const ViewState second_view = make_view(700.0);
    const GaussianQualityGovernorSnapshot first_multi_view = governor.update(
        std::vector<ViewState>{base_view, second_view},
        config,
        t0 + 1s);
    expect_interactive(
        check,
        first_multi_view,
        1,
        "a reset starts a multi-view input at generation 1");
    const GaussianQualityGovernorSnapshot settled_multi_view = governor.update(
        std::vector<ViewState>{base_view, second_view},
        config,
        t0 + 1250ms);
    check.expect(
        settled_multi_view.state == GaussianQualityState::settled &&
            settled_multi_view.camera_generation == 1,
        "unchanged multi-view input settles without a generation change");

    const GaussianQualityGovernorSnapshot second_view_changed = governor.update(
        std::vector<ViewState>{base_view, make_view(701.0)},
        config,
        t0 + 1300ms);
    expect_interactive(
        check,
        second_view_changed,
        2,
        "a material change in any view increments the shared generation");

    governor.reset();
    const GaussianQualityGovernorSnapshot after_reset =
        governor.update({base_view}, config, t0 + 2s);
    expect_interactive(
        check,
        after_reset,
        1,
        "reset allows the next view to start again at generation 1");

    return check.finish();
}
