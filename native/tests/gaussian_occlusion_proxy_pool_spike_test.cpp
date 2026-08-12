#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/TileOcclusionRendererProxy.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace {

using Cesium3DTilesSelection::Tile;
using Cesium3DTilesSelection::TileOcclusionRendererProxy;
using Cesium3DTilesSelection::TileOcclusionRendererProxyPool;
using Cesium3DTilesSelection::TileOcclusionState;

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
            std::cerr << "[gdspatial-gaussian-occlusion-proxy-pool] FAIL ("
                      << failures_ << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout
            << "[gdspatial-gaussian-occlusion-proxy-pool] PASS ("
            << checks_
            << " checks; bounded reuse, stale-result rejection, fail-open exhaustion)\n";
        return EXIT_SUCCESS;
    }

private:
    std::size_t checks_ = 0;
    std::size_t failures_ = 0;
};

struct EvidenceIdentity final {
    std::uint64_t tileset_generation = 0;
    std::uint64_t view_generation = 0;
    std::uint64_t camera_generation = 0;
    std::uint64_t selection_generation = 0;
    std::uint64_t publication_serial = 0;
    std::uint64_t gpu_completion_token = 0;
    std::uint32_t view_group_identity = 0;
    std::uint32_t visible_target_index = 0;
    std::uint32_t internal_render_width = 0;
    std::uint32_t internal_render_height = 0;
    std::uint32_t occlusion_policy_identity = 0;

    [[nodiscard]] bool operator==(const EvidenceIdentity&) const = default;
};

struct ProxyHandle final {
    std::uint32_t slot = 0;
    std::uint64_t reuse_generation = 0;

    [[nodiscard]] bool operator==(const ProxyHandle&) const = default;
};

struct CompletedDecision final {
    ProxyHandle handle;
    EvidenceIdentity evidence;
    TileOcclusionState state = TileOcclusionState::NotOccluded;
};

struct PoolSnapshot final {
    std::size_t capacity = 0;
    std::size_t live_proxies = 0;
    std::size_t assigned_proxies = 0;
    std::uint64_t created_proxies = 0;
    std::uint64_t destroyed_proxies = 0;
    std::uint64_t reset_for_tile = 0;
    std::uint64_t reset_for_pool = 0;
    std::uint64_t completed_results = 0;
    std::uint64_t rejected_stale_results = 0;
    std::uint64_t rejected_unavailable_results = 0;
    std::uint64_t rejected_invalid_results = 0;
};

class PrototypePool;

class PrototypeProxy final : public TileOcclusionRendererProxy {
public:
    PrototypeProxy(PrototypePool& owner, std::uint32_t slot) noexcept
        : owner_(owner), slot_(slot) {}

    [[nodiscard]] TileOcclusionState getOcclusionState() const override;

    [[nodiscard]] ProxyHandle handle() const noexcept {
        return ProxyHandle{slot_, reuse_generation_};
    }

    [[nodiscard]] bool assigned() const noexcept { return assigned_; }

private:
    friend class PrototypePool;

    void reset(const Tile* p_tile) override;

    PrototypePool& owner_;
    std::uint32_t slot_ = 0;
    std::uint64_t reuse_generation_ = 0;
    bool reuse_generation_exhausted_ = false;
    bool assigned_ = false;
    std::optional<CompletedDecision> completed_;
};

class PrototypePool final : public TileOcclusionRendererProxyPool {
public:
    static constexpr std::int32_t maximum_supported_capacity = 4096;

    explicit PrototypePool(std::int32_t requested_capacity)
        : TileOcclusionRendererProxyPool(normalize_capacity(requested_capacity)),
          capacity_(static_cast<std::size_t>(normalize_capacity(requested_capacity))),
          slots_(capacity_, nullptr) {}

    ~PrototypePool() override { this->destroyPool(); }

    PrototypePool(const PrototypePool&) = delete;
    PrototypePool& operator=(const PrototypePool&) = delete;

    void set_expected_evidence(const EvidenceIdentity& evidence) {
        expected_evidence_ = evidence;
        evidence_available_ = true;
        for (PrototypeProxy* p_proxy : slots_) {
            if (p_proxy != nullptr) {
                p_proxy->completed_.reset();
            }
        }
    }

    void clear_expected_evidence() {
        evidence_available_ = false;
        for (PrototypeProxy* p_proxy : slots_) {
            if (p_proxy != nullptr) {
                p_proxy->completed_.reset();
            }
        }
    }

    [[nodiscard]] bool publish_completed(
        const ProxyHandle& handle,
        const EvidenceIdentity& evidence,
        TileOcclusionState state) {
        PrototypeProxy* p_proxy = find_proxy(handle.slot);
        if (p_proxy == nullptr || !p_proxy->assigned_ ||
            p_proxy->reuse_generation_ != handle.reuse_generation) {
            ++snapshot_.rejected_stale_results;
            return false;
        }
        if (state == TileOcclusionState::OcclusionUnavailable) {
            p_proxy->completed_.reset();
            ++snapshot_.rejected_unavailable_results;
            return false;
        }
        if (!evidence_available_ || !(evidence == expected_evidence_)) {
            p_proxy->completed_.reset();
            ++snapshot_.rejected_stale_results;
            return false;
        }
        if (state != TileOcclusionState::Occluded &&
            state != TileOcclusionState::NotOccluded) {
            p_proxy->completed_.reset();
            ++snapshot_.rejected_invalid_results;
            return false;
        }
        p_proxy->completed_ = CompletedDecision{handle, evidence, state};
        ++snapshot_.completed_results;
        return true;
    }

    void fail_next_creation_for_test() noexcept { fail_next_creation_ = true; }

    [[nodiscard]] bool force_reuse_exhaustion_for_test(
        const ProxyHandle& handle) noexcept {
        PrototypeProxy* p_proxy = find_proxy(handle.slot);
        if (p_proxy == nullptr || p_proxy->reuse_generation_ != handle.reuse_generation) {
            return false;
        }
        p_proxy->reuse_generation_ = std::numeric_limits<std::uint64_t>::max();
        return true;
    }

    [[nodiscard]] PoolSnapshot snapshot() const noexcept {
        PoolSnapshot result = snapshot_;
        result.capacity = capacity_;
        result.live_proxies = static_cast<std::size_t>(std::count_if(
            slots_.begin(),
            slots_.end(),
            [](const PrototypeProxy* p_proxy) { return p_proxy != nullptr; }));
        result.assigned_proxies = static_cast<std::size_t>(std::count_if(
            slots_.begin(),
            slots_.end(),
            [](const PrototypeProxy* p_proxy) {
                return p_proxy != nullptr && p_proxy->assigned();
            }));
        return result;
    }

    [[nodiscard]] TileOcclusionState state_for(
        const PrototypeProxy& proxy) const noexcept {
        if (!proxy.assigned_ || !evidence_available_ ||
            !proxy.completed_.has_value()) {
            return TileOcclusionState::NotOccluded;
        }
        const CompletedDecision& completed = *proxy.completed_;
        if (!(completed.handle == proxy.handle()) ||
            !(completed.evidence == expected_evidence_)) {
            return TileOcclusionState::NotOccluded;
        }
        return completed.state == TileOcclusionState::Occluded
                   ? TileOcclusionState::Occluded
                   : TileOcclusionState::NotOccluded;
    }

private:
    static std::int32_t normalize_capacity(std::int32_t capacity) noexcept {
        if (capacity < 0 || capacity > maximum_supported_capacity) {
            return 0;
        }
        return capacity;
    }

    [[nodiscard]] PrototypeProxy* find_proxy(std::uint32_t slot) const noexcept {
        if (slot >= slots_.size()) {
            return nullptr;
        }
        return slots_[slot];
    }

    TileOcclusionRendererProxy* createProxy() override {
        if (fail_next_creation_) {
            fail_next_creation_ = false;
            return nullptr;
        }
        const auto iterator = std::find(slots_.begin(), slots_.end(), nullptr);
        if (iterator == slots_.end()) {
            return nullptr;
        }
        const auto slot = static_cast<std::uint32_t>(
            std::distance(slots_.begin(), iterator));
        auto* p_proxy = new PrototypeProxy(*this, slot);
        *iterator = p_proxy;
        ++snapshot_.created_proxies;
        return p_proxy;
    }

    void destroyProxy(TileOcclusionRendererProxy* p_proxy) override {
        auto* p_prototype = static_cast<PrototypeProxy*>(p_proxy);
        if (p_prototype == nullptr) {
            return;
        }
        if (p_prototype->slot_ < slots_.size() &&
            slots_[p_prototype->slot_] == p_prototype) {
            slots_[p_prototype->slot_] = nullptr;
        }
        ++snapshot_.destroyed_proxies;
        delete p_prototype;
    }

    void on_reset(bool assigned) noexcept {
        if (assigned) {
            ++snapshot_.reset_for_tile;
        } else {
            ++snapshot_.reset_for_pool;
        }
    }

    friend class PrototypeProxy;

    std::size_t capacity_ = 0;
    std::vector<PrototypeProxy*> slots_;
    EvidenceIdentity expected_evidence_;
    bool evidence_available_ = false;
    bool fail_next_creation_ = false;
    PoolSnapshot snapshot_;
};

TileOcclusionState PrototypeProxy::getOcclusionState() const {
    return owner_.state_for(*this);
}

void PrototypeProxy::reset(const Tile* p_tile) {
    if (reuse_generation_exhausted_ ||
        reuse_generation_ == std::numeric_limits<std::uint64_t>::max()) {
        reuse_generation_exhausted_ = true;
        reuse_generation_ = 0;
        assigned_ = false;
    } else {
        ++reuse_generation_;
        assigned_ = p_tile != nullptr;
    }
    completed_.reset();
    owner_.on_reset(assigned_);
}

[[nodiscard]] const PrototypeProxy* as_prototype(
    const TileOcclusionRendererProxy* p_proxy) noexcept {
    return static_cast<const PrototypeProxy*>(p_proxy);
}

[[nodiscard]] TileOcclusionState fail_open_state(
    const TileOcclusionRendererProxy* p_proxy) {
    return p_proxy != nullptr ? p_proxy->getOcclusionState()
                              : TileOcclusionState::NotOccluded;
}

[[nodiscard]] EvidenceIdentity make_evidence(std::uint64_t camera_generation) {
    return EvidenceIdentity{
        .tileset_generation = 11,
        .view_generation = 21,
        .camera_generation = camera_generation,
        .selection_generation = 41,
        .publication_serial = 51,
        .gpu_completion_token = 61,
        .view_group_identity = 71,
        .visible_target_index = 2,
        .internal_render_width = 1920,
        .internal_render_height = 1080,
        .occlusion_policy_identity = 81,
    };
}

} // namespace

int main() {
    CheckContext check;
    Tile tile_a(nullptr, "tile-a");
    Tile tile_b(nullptr, "tile-b");
    Tile tile_c(nullptr, "tile-c");

    PrototypePool pool(2);
    const EvidenceIdentity evidence_a = make_evidence(31);
    const EvidenceIdentity evidence_b = make_evidence(32);
    pool.set_expected_evidence(evidence_a);

    const TileOcclusionRendererProxy* p_a_base =
        pool.fetchOcclusionProxyForTile(tile_a);
    const PrototypeProxy* p_a = as_prototype(p_a_base);
    check.expect(p_a != nullptr, "first tile obtains a proxy");
    if (p_a == nullptr) {
        return check.finish();
    }
    check.expect(
        fail_open_state(p_a_base) == TileOcclusionState::NotOccluded,
        "a proxy without completed evidence fails open");
    const ProxyHandle handle_a = p_a->handle();
    check.expect(
        handle_a.reuse_generation == 1,
        "first assignment starts the reuse generation at one");

    const TileOcclusionRendererProxy* p_a_again =
        pool.fetchOcclusionProxyForTile(tile_a);
    check.expect(p_a_again == p_a_base, "same tile keeps the same mapped proxy");
    check.expect(
        as_prototype(p_a_again)->handle() == handle_a,
        "same-frame repeated lookup does not change reuse identity");

    const TileOcclusionRendererProxy* p_b_base =
        pool.fetchOcclusionProxyForTile(tile_b);
    const PrototypeProxy* p_b = as_prototype(p_b_base);
    check.expect(p_b != nullptr && p_b != p_a, "second tile obtains the second slot");
    if (p_b == nullptr) {
        return check.finish();
    }
    const ProxyHandle handle_b = p_b->handle();
    check.expect(handle_b.slot != handle_a.slot, "live proxies have distinct slots");

    const TileOcclusionRendererProxy* p_exhausted =
        pool.fetchOcclusionProxyForTile(tile_c);
    check.expect(p_exhausted == nullptr, "third tile is denied at the exact pool bound");
    check.expect(
        fail_open_state(p_exhausted) == TileOcclusionState::NotOccluded,
        "pool exhaustion maps to the Cesium fail-open state");
    PoolSnapshot snapshot = pool.snapshot();
    check.expect(snapshot.capacity == 2, "pool reports its checked capacity");
    check.expect(snapshot.live_proxies == 2, "pool never allocates above capacity");
    check.expect(snapshot.assigned_proxies == 2, "both bounded slots are assigned");

    check.expect(
        pool.publish_completed(handle_a, evidence_a, TileOcclusionState::Occluded),
        "matching completed evidence is accepted");
    check.expect(
        p_a->getOcclusionState() == TileOcclusionState::Occluded,
        "matching completed evidence may report Occluded");
    check.expect(
        !pool.publish_completed(
            handle_a,
            evidence_a,
            TileOcclusionState::OcclusionUnavailable),
        "OcclusionUnavailable is never admitted by the prototype");
    check.expect(
        p_a->getOcclusionState() == TileOcclusionState::NotOccluded,
        "rejected unavailable evidence immediately fails open");
    check.expect(
        !pool.publish_completed(
            handle_a,
            evidence_a,
            static_cast<TileOcclusionState>(99)),
        "unknown decision enum is rejected");
    check.expect(
        p_a->getOcclusionState() == TileOcclusionState::NotOccluded,
        "unknown decision enum cannot invent occlusion");
    check.expect(
        pool.publish_completed(
            handle_a,
            evidence_a,
            TileOcclusionState::NotOccluded),
        "matching visible evidence is accepted");
    check.expect(
        p_a->getOcclusionState() == TileOcclusionState::NotOccluded,
        "completed visible evidence remains NotOccluded");

    pool.set_expected_evidence(evidence_b);
    check.expect(
        p_a->getOcclusionState() == TileOcclusionState::NotOccluded,
        "generation change invalidates a prior decision");
    check.expect(
        !pool.publish_completed(handle_a, evidence_a, TileOcclusionState::Occluded),
        "stale camera-generation completion is rejected");
    check.expect(
        p_a->getOcclusionState() == TileOcclusionState::NotOccluded,
        "stale completion cannot restore Occluded");
    check.expect(
        pool.publish_completed(handle_a, evidence_b, TileOcclusionState::Occluded),
        "current evidence is accepted after invalidation");
    check.expect(
        p_a->getOcclusionState() == TileOcclusionState::Occluded,
        "current evidence restores the matching decision only");

    pool.pruneOcclusionProxyMappings();
    const TileOcclusionRendererProxy* p_b_touched =
        pool.fetchOcclusionProxyForTile(tile_b);
    check.expect(p_b_touched == p_b_base, "visited mapping survives the next prune");
    pool.pruneOcclusionProxyMappings();
    check.expect(!p_a->assigned(), "unused mapping returns its proxy to the free list");
    check.expect(
        p_a->getOcclusionState() == TileOcclusionState::NotOccluded,
        "a returned proxy cannot retain its old Occluded state");

    const TileOcclusionRendererProxy* p_c_base =
        pool.fetchOcclusionProxyForTile(tile_c);
    const PrototypeProxy* p_c = as_prototype(p_c_base);
    check.expect(p_c == p_a, "pruned slot is reused without a new allocation");
    if (p_c == nullptr) {
        return check.finish();
    }
    const ProxyHandle handle_c = p_c->handle();
    check.expect(handle_c.slot == handle_a.slot, "reuse retains the bounded slot identity");
    check.expect(
        handle_c.reuse_generation > handle_a.reuse_generation,
        "reuse increments the proxy generation");
    check.expect(
        !pool.publish_completed(handle_a, evidence_b, TileOcclusionState::Occluded),
        "completion for a prior tile cannot target a reused slot");
    check.expect(
        p_c->getOcclusionState() == TileOcclusionState::NotOccluded,
        "stale reuse completion leaves the new tile visible");
    check.expect(
        pool.publish_completed(handle_c, evidence_b, TileOcclusionState::Occluded),
        "current reuse generation accepts its own completion");
    check.expect(
        p_c->getOcclusionState() == TileOcclusionState::Occluded,
        "current reused proxy may report Occluded");
    snapshot = pool.snapshot();
    check.expect(snapshot.created_proxies == 2, "reuse does not allocate a third proxy");
    check.expect(
        snapshot.rejected_stale_results == 2,
        "camera-stale and reuse-stale completions are counted");
    check.expect(
        snapshot.rejected_unavailable_results == 1,
        "unavailable completion rejection is observable");
    check.expect(snapshot.rejected_invalid_results == 1, "invalid decision rejection is observable");

    pool.clear_expected_evidence();
    check.expect(
        p_c->getOcclusionState() == TileOcclusionState::NotOccluded,
        "missing expected evidence fails open immediately");

    pool.pruneOcclusionProxyMappings();
    pool.pruneOcclusionProxyMappings();
    snapshot = pool.snapshot();
    check.expect(snapshot.assigned_proxies == 0, "two quiet frames reclaim every mapping");
    pool.destroyPool();
    snapshot = pool.snapshot();
    check.expect(snapshot.live_proxies == 0, "explicit pool destruction reaches zero live proxies");
    check.expect(
        snapshot.destroyed_proxies == snapshot.created_proxies,
        "every created proxy is destroyed exactly once");
    pool.destroyPool();
    check.expect(
        pool.snapshot().destroyed_proxies == snapshot.destroyed_proxies,
        "repeated destruction is idempotent");

    PrototypePool creation_failure_pool(1);
    creation_failure_pool.fail_next_creation_for_test();
    const TileOcclusionRendererProxy* p_creation_failure =
        creation_failure_pool.fetchOcclusionProxyForTile(tile_a);
    check.expect(p_creation_failure == nullptr, "proxy creation failure returns no mapping");
    check.expect(
        fail_open_state(p_creation_failure) == TileOcclusionState::NotOccluded,
        "proxy creation failure is fail-open");
    const TileOcclusionRendererProxy* p_after_retry =
        creation_failure_pool.fetchOcclusionProxyForTile(tile_a);
    check.expect(p_after_retry != nullptr, "a later bounded creation can retry successfully");
    check.expect(
        fail_open_state(p_after_retry) == TileOcclusionState::NotOccluded,
        "retried proxy has no invented occlusion evidence");

    PrototypePool zero_pool(0);
    check.expect(
        zero_pool.fetchOcclusionProxyForTile(tile_a) == nullptr,
        "zero-capacity pool allocates nothing");
    PrototypePool negative_pool(-1);
    check.expect(
        negative_pool.fetchOcclusionProxyForTile(tile_a) == nullptr,
        "negative capacity is normalized to zero");
    PrototypePool oversized_pool(PrototypePool::maximum_supported_capacity + 1);
    check.expect(
        oversized_pool.fetchOcclusionProxyForTile(tile_a) == nullptr,
        "capacity above the spike ceiling is normalized to zero");

    PrototypePool churn_pool(1);
    churn_pool.set_expected_evidence(evidence_b);
    std::uint64_t previous_reuse_generation = 0;
    constexpr std::size_t churn_cycles = 1000;
    for (std::size_t cycle = 0; cycle < churn_cycles; ++cycle) {
        Tile& tile = cycle % 2 == 0 ? tile_a : tile_b;
        const TileOcclusionRendererProxy* p_base =
            churn_pool.fetchOcclusionProxyForTile(tile);
        const PrototypeProxy* p_proxy = as_prototype(p_base);
        check.expect(p_proxy != nullptr, "churn cycle obtains the bounded proxy");
        if (p_proxy == nullptr) {
            return check.finish();
        }
        const ProxyHandle handle = p_proxy->handle();
        check.expect(
            handle.reuse_generation > previous_reuse_generation,
            "churn reuse generation is strictly monotonic");
        previous_reuse_generation = handle.reuse_generation;
        check.expect(
            churn_pool.publish_completed(
                handle,
                evidence_b,
                TileOcclusionState::Occluded),
            "churn cycle accepts only its exact completed handle");
        check.expect(
            p_proxy->getOcclusionState() == TileOcclusionState::Occluded,
            "churn cycle exposes its exact completed decision");
        churn_pool.pruneOcclusionProxyMappings();
        churn_pool.pruneOcclusionProxyMappings();
        check.expect(
            p_proxy->getOcclusionState() == TileOcclusionState::NotOccluded,
            "churn retirement clears the completed decision");
    }
    const PoolSnapshot churn_snapshot = churn_pool.snapshot();
    check.expect(churn_snapshot.created_proxies == 1, "1000 reuses allocate one proxy");
    check.expect(churn_snapshot.assigned_proxies == 0, "1000 reuses end fully reclaimed");
    check.expect(
        churn_snapshot.reset_for_tile == churn_cycles &&
            churn_snapshot.reset_for_pool == churn_cycles,
        "1000 reuses have balanced assignment and retirement resets");

    PrototypePool exhausted_generation_pool(1);
    exhausted_generation_pool.set_expected_evidence(evidence_b);
    const TileOcclusionRendererProxy* p_rollover_a_base =
        exhausted_generation_pool.fetchOcclusionProxyForTile(tile_a);
    const PrototypeProxy* p_rollover_a = as_prototype(p_rollover_a_base);
    check.expect(p_rollover_a != nullptr, "rollover fixture obtains its initial proxy");
    if (p_rollover_a == nullptr) {
        return check.finish();
    }
    const ProxyHandle rollover_handle = p_rollover_a->handle();
    check.expect(
        exhausted_generation_pool.force_reuse_exhaustion_for_test(rollover_handle),
        "rollover fixture reaches the checked generation ceiling");
    exhausted_generation_pool.pruneOcclusionProxyMappings();
    exhausted_generation_pool.pruneOcclusionProxyMappings();
    const TileOcclusionRendererProxy* p_rollover_b_base =
        exhausted_generation_pool.fetchOcclusionProxyForTile(tile_b);
    const PrototypeProxy* p_rollover_b = as_prototype(p_rollover_b_base);
    check.expect(p_rollover_b != nullptr, "exhausted slot remains a valid fail-open proxy object");
    if (p_rollover_b == nullptr) {
        return check.finish();
    }
    check.expect(!p_rollover_b->assigned(), "generation exhaustion never wraps to an assigned identity");
    check.expect(
        p_rollover_b->getOcclusionState() == TileOcclusionState::NotOccluded,
        "generation exhaustion permanently fails the slot open");
    check.expect(
        !exhausted_generation_pool.publish_completed(
            p_rollover_b->handle(),
            evidence_b,
            TileOcclusionState::Occluded),
        "generation-exhausted slot rejects completed decisions");

    return check.finish();
}
