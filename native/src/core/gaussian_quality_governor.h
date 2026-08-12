#pragma once

#include <Cesium3DTilesSelection/ViewState.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace gdspatial {

enum class GaussianQualityState : std::uint8_t {
    interactive,
    settled,
};

struct GaussianQualityGovernorConfig final {
    double interactive_maximum_screen_space_error = 16.0;
    double settled_maximum_screen_space_error = 16.0;
    double interactive_render_scale = 1.0;
    double settled_render_scale = 1.0;
    double settle_delay_seconds = 0.25;
    bool enable_interactive_enhancement = false;
};

struct GaussianQualityGovernorSnapshot final {
    bool enabled = false;
    GaussianQualityState state = GaussianQualityState::settled;
    std::uint64_t camera_generation = 0;
    double effective_maximum_screen_space_error = 16.0;
    double effective_render_scale = 1.0;
    double settle_elapsed_seconds = 0.0;
    bool enhancement_enabled = true;
};

class GaussianQualityGovernor final {
public:
    using Clock = std::chrono::steady_clock;

    [[nodiscard]] GaussianQualityGovernorSnapshot update(
        const std::vector<Cesium3DTilesSelection::ViewState>& views,
        const GaussianQualityGovernorConfig& config,
        Clock::time_point now = Clock::now()) {
        const bool changed = !initialized_ || materially_changed(views);
        if (changed) {
            fingerprints_ = make_fingerprints(views);
            last_material_change_ = now;
            initialized_ = true;
            state_ = GaussianQualityState::interactive;
            if (camera_generation_ !=
                std::numeric_limits<std::uint64_t>::max()) {
                ++camera_generation_;
            }
        } else {
            const double elapsed = std::max(
                0.0,
                std::chrono::duration<double>(
                    now - last_material_change_).count());
            if (elapsed >= config.settle_delay_seconds) {
                state_ = GaussianQualityState::settled;
            }
        }
        snapshot_.enabled = true;
        snapshot_.state = state_;
        snapshot_.camera_generation = camera_generation_;
        snapshot_.settle_elapsed_seconds = initialized_
            ? std::max(
                  0.0,
                  std::chrono::duration<double>(
                      now - last_material_change_).count())
            : 0.0;
        const bool interactive =
            state_ == GaussianQualityState::interactive;
        snapshot_.effective_maximum_screen_space_error = interactive
            ? config.interactive_maximum_screen_space_error
            : config.settled_maximum_screen_space_error;
        snapshot_.effective_render_scale = interactive
            ? config.interactive_render_scale
            : config.settled_render_scale;
        snapshot_.enhancement_enabled = !interactive ||
            config.enable_interactive_enhancement;
        return snapshot_;
    }

    void reset() noexcept {
        initialized_ = false;
        fingerprints_.clear();
        state_ = GaussianQualityState::settled;
        camera_generation_ = 0;
        snapshot_ = {};
    }

    [[nodiscard]] const GaussianQualityGovernorSnapshot& snapshot()
        const noexcept {
        return snapshot_;
    }

private:
    struct Fingerprint final {
        glm::dmat4 view{1.0};
        glm::dmat4 projection{1.0};
        glm::dvec2 viewport{};
    };

    [[nodiscard]] static bool materially_different(
        double left,
        double right) noexcept {
        const double scale = std::max({1.0, std::abs(left), std::abs(right)});
        return std::abs(left - right) > 1.0e-10 * scale;
    }

    [[nodiscard]] bool materially_changed(
        const std::vector<Cesium3DTilesSelection::ViewState>& views) const {
        if (views.size() != fingerprints_.size()) {
            return true;
        }
        for (std::size_t index = 0; index < views.size(); ++index) {
            const Fingerprint& prior = fingerprints_[index];
            const auto& view = views[index];
            if (materially_different(
                    prior.viewport.x,
                    view.getViewportSize().x) ||
                materially_different(
                    prior.viewport.y,
                    view.getViewportSize().y)) {
                return true;
            }
            for (glm::length_t column = 0; column < 4; ++column) {
                for (glm::length_t row = 0; row < 4; ++row) {
                    if (materially_different(
                            prior.view[column][row],
                            view.getViewMatrix()[column][row]) ||
                        materially_different(
                            prior.projection[column][row],
                            view.getProjectionMatrix()[column][row])) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

    [[nodiscard]] static std::vector<Fingerprint> make_fingerprints(
        const std::vector<Cesium3DTilesSelection::ViewState>& views) {
        std::vector<Fingerprint> result;
        result.reserve(views.size());
        for (const auto& view : views) {
            result.push_back({
                view.getViewMatrix(),
                view.getProjectionMatrix(),
                view.getViewportSize(),
            });
        }
        return result;
    }

    bool initialized_ = false;
    GaussianQualityState state_ = GaussianQualityState::settled;
    std::uint64_t camera_generation_ = 0;
    Clock::time_point last_material_change_{};
    std::vector<Fingerprint> fingerprints_;
    GaussianQualityGovernorSnapshot snapshot_;
};

} // namespace gdspatial
