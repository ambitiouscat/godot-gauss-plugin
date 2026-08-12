#include <gdspatial/gaussian/gaussian_occlusion_proxy_pool.h>

#include <Cesium3DTilesSelection/Tile.h>
#include <CesiumGeometry/OrientedBoundingBox.h>

#include <algorithm>
#include <bitset>
#include <cmath>
#include <limits>
#include <new>
#include <variant>

namespace gdspatial::gaussian {
namespace {

using Cesium3DTilesSelection::Tile;
using Cesium3DTilesSelection::TileOcclusionState;

[[nodiscard]] constexpr std::uint32_t normalize_capacity(
    const std::uint32_t capacity) noexcept {
    return capacity <= gaussian_occlusion_maximum_live_proxies
        ? capacity
        : 0;
}

[[nodiscard]] constexpr std::uint32_t normalize_query_limit(
    const std::uint32_t maximum_queries_per_frame) noexcept {
    return maximum_queries_per_frame <= gaussian_occlusion_maximum_queries
        ? maximum_queries_per_frame
        : 0;
}

[[nodiscard]] constexpr std::uint32_t normalize_result_age(
    const std::uint32_t maximum_result_age_presented_frames) noexcept {
    return maximum_result_age_presented_frames <= 2
        ? maximum_result_age_presented_frames
        : 0;
}

[[nodiscard]] constexpr bool valid_completed_state(
    const GaussianOcclusionCompletedState state) noexcept {
    return state == GaussianOcclusionCompletedState::not_occluded ||
        state == GaussianOcclusionCompletedState::occluded;
}

[[nodiscard]] GaussianOcclusionCopiedBound copy_bound(
    const Tile& tile) noexcept {
    GaussianOcclusionCopiedBound result;
    const auto* oriented_box =
        std::get_if<CesiumGeometry::OrientedBoundingBox>(
            &tile.getBoundingVolume());
    if (oriented_box == nullptr) {
        result.status = GaussianOcclusionBoundStatus::unsupported;
        return result;
    }

    const glm::dvec3& center = oriented_box->getCenter();
    const glm::dmat3& half_axes = oriented_box->getHalfAxes();
    std::size_t output = 0;
    for (const double x : {-1.0, 1.0}) {
        for (const double y : {-1.0, 1.0}) {
            for (const double z : {-1.0, 1.0}) {
                const glm::dvec3 corner =
                    center + x * half_axes[0] + y * half_axes[1] +
                    z * half_axes[2];
                if (!std::isfinite(corner.x) ||
                    !std::isfinite(corner.y) ||
                    !std::isfinite(corner.z)) {
                    result = {};
                    result.status = GaussianOcclusionBoundStatus::invalid;
                    return result;
                }
                result.corners[output++] = corner.x;
                result.corners[output++] = corner.y;
                result.corners[output++] = corner.z;
            }
        }
    }
    result.status = GaussianOcclusionBoundStatus::supported_oriented_box;
    return result;
}

[[nodiscard]] bool checked_age(
    const std::uint64_t current,
    const std::uint64_t completion,
    const std::uint32_t maximum_age) noexcept {
    return current >= completion && current - completion <= maximum_age;
}

} // namespace

class GaussianOcclusionProxyPool::Proxy final
    : public Cesium3DTilesSelection::TileOcclusionRendererProxy {
public:
    Proxy(
        GaussianOcclusionProxyPool& owner,
        const std::uint32_t slot) noexcept
        : owner_(owner), slot_(slot) {}

    [[nodiscard]] TileOcclusionState getOcclusionState() const override {
        return owner_.state_for(*const_cast<Proxy*>(this));
    }

    [[nodiscard]] GaussianOcclusionProxyHandle handle() const noexcept {
        return {slot_, reuse_generation_};
    }

private:
    friend class GaussianOcclusionProxyPool;

    void reset(const Tile* tile) override {
        const bool overflow = reuse_generation_exhausted_ ||
            reuse_generation_ ==
                std::numeric_limits<std::uint32_t>::max();
        if (overflow) {
            reuse_generation_exhausted_ = true;
            reuse_generation_ = 0;
            assigned_ = false;
            bound_ = {};
        } else {
            ++reuse_generation_;
            assigned_ = tile != nullptr;
            bound_ = tile == nullptr
                ? GaussianOcclusionCopiedBound{}
                : copy_bound(*tile);
        }
        completed_.reset();
        queued_for_evidence_.reset();
        owner_.note_reset(assigned_, overflow);
    }

    GaussianOcclusionProxyPool& owner_;
    std::uint32_t slot_ = 0;
    std::uint32_t reuse_generation_ = 0;
    bool reuse_generation_exhausted_ = false;
    bool assigned_ = false;
    GaussianOcclusionCopiedBound bound_;
    std::optional<GaussianOcclusionEvidenceIdentity> queued_for_evidence_;
    std::optional<GaussianOcclusionCompletedDecision> completed_;
};

bool GaussianOcclusionEvidenceIdentity::valid() const noexcept {
    return tileset_generation != 0 && view_group_identity != 0 &&
        view_generation != 0 && camera_generation != 0 &&
        selection_generation != 0 && render_publication_serial != 0 &&
        gpu_completion_token != 0 && internal_render_width != 0 &&
        internal_render_height != 0 && occlusion_policy_identity != 0 &&
        visible_target_index < 3 &&
        internal_render_width <=
            gaussian_occlusion_maximum_internal_dimension &&
        internal_render_height <=
            gaussian_occlusion_maximum_internal_dimension;
}

GaussianOcclusionProxyPool::GaussianOcclusionProxyPool(
    const std::uint32_t capacity,
    const std::uint32_t maximum_queries_per_frame,
    const std::uint32_t maximum_result_age_presented_frames)
    : TileOcclusionRendererProxyPool(
          static_cast<std::int32_t>(normalize_capacity(capacity))),
      capacity_(normalize_capacity(capacity)),
      maximum_queries_per_frame_(
          normalize_query_limit(maximum_queries_per_frame)),
      maximum_result_age_presented_frames_(
          normalize_result_age(maximum_result_age_presented_frames)),
      slots_(capacity_, nullptr) {
    queued_queries_.reserve(maximum_queries_per_frame_);
    counters_.capacity = capacity_;
    counters_.maximum_queries_per_frame = maximum_queries_per_frame_;
    counters_.maximum_result_age_presented_frames =
        maximum_result_age_presented_frames_;
}

GaussianOcclusionProxyPool::~GaussianOcclusionProxyPool() {
    shutdown();
}

void GaussianOcclusionProxyPool::begin_frame(
    const GaussianOcclusionEvidenceIdentity& evidence,
    const std::uint32_t active_authoritative_view_count,
    const std::uint64_t current_presented_frame) noexcept {
    queued_queries_.clear();
    for (Proxy* proxy : slots_) {
        if (proxy != nullptr) {
            proxy->queued_for_evidence_.reset();
        }
    }
    if (shutdown_complete_) {
        return;
    }
    if (active_authoritative_view_count != 1 || !evidence.valid() ||
        current_presented_frame == 0) {
        if (active_authoritative_view_count > 1) {
            ++counters_.multi_view_fail_open_count;
        }
        invalidate();
        return;
    }
    if (!expected_evidence_.has_value() ||
        *expected_evidence_ != evidence) {
        clear_completed_decisions();
        ++counters_.invalidation_count;
    }
    expected_evidence_ = evidence;
    current_presented_frame_ = current_presented_frame;
}

void GaussianOcclusionProxyPool::invalidate() noexcept {
    bool had_state = expected_evidence_.has_value() ||
        current_presented_frame_ != 0 || !queued_queries_.empty();
    if (!had_state) {
        had_state = std::ranges::any_of(
            slots_,
            [](const Proxy* proxy) {
                return proxy != nullptr &&
                    (proxy->completed_.has_value() ||
                     proxy->queued_for_evidence_.has_value());
            });
    }
    expected_evidence_.reset();
    current_presented_frame_ = 0;
    queued_queries_.clear();
    clear_completed_decisions();
    if (had_state) {
        ++counters_.invalidation_count;
    }
}

std::vector<GaussianOcclusionQueryCandidate>
GaussianOcclusionProxyPool::consume_query_candidates() {
    std::vector<GaussianOcclusionQueryCandidate> result;
    result.swap(queued_queries_);
    queued_queries_.reserve(maximum_queries_per_frame_);
    return result;
}

GaussianOcclusionBatchResult
GaussianOcclusionProxyPool::publish_completed_batch(
    const std::span<const GaussianOcclusionCompletedDecision> decisions)
    noexcept {
    if (shutdown_complete_) {
        ++counters_.rejected_batches;
        return GaussianOcclusionBatchResult::shutting_down;
    }
    if (!expected_evidence_.has_value() || decisions.empty()) {
        ++counters_.rejected_batches;
        return GaussianOcclusionBatchResult::invalid_batch;
    }
    if (decisions.size() > maximum_queries_per_frame_) {
        ++counters_.rejected_batches;
        return GaussianOcclusionBatchResult::capacity_denied;
    }

    const std::uint32_t batch_serial = decisions.front().batch_serial;
    if (batch_serial == 0 ||
        batch_serial <= counters_.last_completed_batch_serial) {
        ++counters_.rejected_batches;
        return GaussianOcclusionBatchResult::invalid_batch;
    }
    std::bitset<gaussian_occlusion_maximum_live_proxies> unique_slots;
    for (const GaussianOcclusionCompletedDecision& decision : decisions) {
        if (decision.batch_serial != batch_serial ||
            !valid_completed_state(decision.state)) {
            ++counters_.rejected_batches;
            return GaussianOcclusionBatchResult::invalid_batch;
        }
        if (!decision.handle.valid() ||
            decision.evidence != *expected_evidence_ ||
            decision.completion_presented_frame == 0 ||
            decision.completion_presented_frame >
                current_presented_frame_) {
            ++counters_.rejected_batches;
            ++counters_.rejected_stale_results;
            return GaussianOcclusionBatchResult::stale_identity;
        }
        Proxy* proxy = find_proxy(decision.handle.slot);
        if (proxy == nullptr || !proxy->assigned_ ||
            proxy->handle() != decision.handle ||
            unique_slots.test(decision.handle.slot)) {
            ++counters_.rejected_batches;
            ++counters_.rejected_stale_results;
            return GaussianOcclusionBatchResult::stale_proxy;
        }
        unique_slots.set(decision.handle.slot);
    }

    for (const GaussianOcclusionCompletedDecision& decision : decisions) {
        find_proxy(decision.handle.slot)->completed_ = decision;
    }
    counters_.last_completed_batch_serial = batch_serial;
    ++counters_.completed_batches;
    counters_.completed_results += decisions.size();
    return GaussianOcclusionBatchResult::accepted;
}

void GaussianOcclusionProxyPool::shutdown() noexcept {
    if (shutdown_complete_) {
        return;
    }
    expected_evidence_.reset();
    current_presented_frame_ = 0;
    queued_queries_.clear();
    clear_completed_decisions();
    counters_.shutting_down = true;
    destroyPool();
    shutdown_complete_ = true;
}

GaussianOcclusionProxyPoolSnapshot
GaussianOcclusionProxyPool::snapshot() const noexcept {
    GaussianOcclusionProxyPoolSnapshot result = counters_;
    result.live_proxies = static_cast<std::uint32_t>(std::count_if(
        slots_.begin(),
        slots_.end(),
        [](const Proxy* proxy) { return proxy != nullptr; }));
    result.assigned_proxies = static_cast<std::uint32_t>(std::count_if(
        slots_.begin(),
        slots_.end(),
        [](const Proxy* proxy) {
            return proxy != nullptr && proxy->assigned_;
        }));
    result.free_proxies = result.live_proxies - result.assigned_proxies;
    result.queued_queries =
        static_cast<std::uint32_t>(queued_queries_.size());
    result.expected_evidence_available = expected_evidence_.has_value();
    result.shutting_down = shutdown_complete_ || counters_.shutting_down;
    return result;
}

void GaussianOcclusionProxyPool::fail_next_creation_for_test() noexcept {
    fail_next_creation_ = true;
}

bool GaussianOcclusionProxyPool::force_reuse_generation_for_test(
    const GaussianOcclusionProxyHandle& handle,
    const std::uint64_t reuse_generation) noexcept {
    Proxy* proxy = find_proxy(handle.slot);
    if (proxy == nullptr || proxy->handle() != handle ||
        reuse_generation == 0 ||
        reuse_generation >
            std::numeric_limits<std::uint32_t>::max()) {
        return false;
    }
    proxy->reuse_generation_ =
        static_cast<std::uint32_t>(reuse_generation);
    proxy->completed_.reset();
    proxy->queued_for_evidence_.reset();
    return true;
}

Cesium3DTilesSelection::TileOcclusionRendererProxy*
GaussianOcclusionProxyPool::createProxy() {
    if (shutdown_complete_ || fail_next_creation_) {
        fail_next_creation_ = false;
        ++counters_.pool_exhaustion_count;
        return nullptr;
    }
    const auto available =
        std::find(slots_.begin(), slots_.end(), nullptr);
    if (available == slots_.end()) {
        ++counters_.pool_exhaustion_count;
        return nullptr;
    }
    const auto slot = static_cast<std::uint32_t>(
        std::distance(slots_.begin(), available));
    Proxy* proxy = new (std::nothrow) Proxy(*this, slot);
    if (proxy == nullptr) {
        ++counters_.pool_exhaustion_count;
        return nullptr;
    }
    *available = proxy;
    ++counters_.created_proxies;
    return proxy;
}

void GaussianOcclusionProxyPool::destroyProxy(
    Cesium3DTilesSelection::TileOcclusionRendererProxy* proxy) {
    auto* typed = static_cast<Proxy*>(proxy);
    if (typed == nullptr) {
        return;
    }
    if (typed->slot_ < slots_.size() &&
        slots_[typed->slot_] == typed) {
        slots_[typed->slot_] = nullptr;
    }
    ++counters_.destroyed_proxies;
    delete typed;
}

TileOcclusionState GaussianOcclusionProxyPool::state_for(
    Proxy& proxy) noexcept {
    if (shutdown_complete_ || !proxy.assigned_ ||
        !expected_evidence_.has_value() || !proxy.handle().valid()) {
        ++counters_.not_occluded_decisions;
        return TileOcclusionState::NotOccluded;
    }
    if (proxy.bound_.status == GaussianOcclusionBoundStatus::unsupported) {
        ++counters_.unsupported_bound_decisions;
        ++counters_.not_occluded_decisions;
        return TileOcclusionState::NotOccluded;
    }
    if (proxy.bound_.status == GaussianOcclusionBoundStatus::invalid) {
        ++counters_.invalid_bound_decisions;
        ++counters_.not_occluded_decisions;
        return TileOcclusionState::NotOccluded;
    }
    if (proxy.completed_.has_value() &&
        proxy.completed_->handle == proxy.handle() &&
        proxy.completed_->evidence == *expected_evidence_ &&
        checked_age(
            current_presented_frame_,
            proxy.completed_->completion_presented_frame,
            maximum_result_age_presented_frames_)) {
        if (proxy.completed_->state ==
            GaussianOcclusionCompletedState::occluded) {
            ++counters_.occluded_decisions;
            return TileOcclusionState::Occluded;
        }
        ++counters_.not_occluded_decisions;
        return TileOcclusionState::NotOccluded;
    }
    proxy.completed_.reset();

    if ((!proxy.queued_for_evidence_.has_value() ||
         *proxy.queued_for_evidence_ != *expected_evidence_) &&
        queued_queries_.size() < maximum_queries_per_frame_) {
        queued_queries_.push_back(
            {proxy.handle(), *expected_evidence_, proxy.bound_});
        proxy.queued_for_evidence_ = expected_evidence_;
    } else if (queued_queries_.size() >= maximum_queries_per_frame_) {
        ++counters_.queries_capacity_denied;
    }
    ++counters_.not_occluded_decisions;
    return TileOcclusionState::NotOccluded;
}

void GaussianOcclusionProxyPool::note_reset(
    const bool assigned,
    const bool reuse_overflow) noexcept {
    if (assigned) {
        ++counters_.proxy_reuse_count;
    }
    if (reuse_overflow) {
        ++counters_.proxy_reuse_overflow_count;
    }
}

void GaussianOcclusionProxyPool::clear_completed_decisions() noexcept {
    for (Proxy* proxy : slots_) {
        if (proxy != nullptr) {
            proxy->completed_.reset();
            proxy->queued_for_evidence_.reset();
        }
    }
}

GaussianOcclusionProxyPool::Proxy*
GaussianOcclusionProxyPool::find_proxy(
    const std::uint32_t slot) const noexcept {
    return slot < slots_.size() ? slots_[slot] : nullptr;
}

const char* gaussian_occlusion_batch_result_name(
    const GaussianOcclusionBatchResult result) noexcept {
    switch (result) {
    case GaussianOcclusionBatchResult::accepted:
        return "accepted";
    case GaussianOcclusionBatchResult::shutting_down:
        return "shutting_down";
    case GaussianOcclusionBatchResult::invalid_batch:
        return "invalid_batch";
    case GaussianOcclusionBatchResult::stale_identity:
        return "stale_identity";
    case GaussianOcclusionBatchResult::stale_proxy:
        return "stale_proxy";
    case GaussianOcclusionBatchResult::capacity_denied:
        return "capacity_denied";
    }
    return "unknown";
}

} // namespace gdspatial::gaussian
