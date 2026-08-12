#include <gdspatial/core/spatial_cesium_credit_bridge.h>

#include <CesiumUtility/CreditSystem.h>

#include <map>
#include <unordered_map>
#include <utility>

namespace gdspatial {

class SpatialCesiumCreditBridge::Impl final {
public:
    Impl(
        std::shared_ptr<CesiumUtility::CreditSystem> system,
        SpatialCreditAggregator& target)
        : credit_system(std::move(system)), aggregator(target) {}

    [[nodiscard]] bool valid() const noexcept {
        return credit_system != nullptr;
    }

    [[nodiscard]] SpatialCesiumCreditBridgeResult register_source(
        SpatialCreditOwnerId owner_id,
        const CesiumUtility::CreditSource& source) {
        if (!valid()) {
            return SpatialCesiumCreditBridgeResult::invalid_configuration;
        }
        if (owner_id == 0) {
            return SpatialCesiumCreditBridgeResult::invalid_owner;
        }
        if (source.getCreditSystem() != credit_system.get()) {
            return SpatialCesiumCreditBridgeResult::invalid_configuration;
        }
        const auto known_owner = owner_to_source.find(owner_id);
        if (known_owner != owner_to_source.end()) {
            return known_owner->second == &source
                ? SpatialCesiumCreditBridgeResult::unchanged
                : SpatialCesiumCreditBridgeResult::identity_conflict;
        }
        if (source_to_owner.contains(&source)) {
            return SpatialCesiumCreditBridgeResult::identity_conflict;
        }
        const SpatialCreditResult aggregate_result =
            aggregator.replace_owner_credits(owner_id, {});
        if (aggregate_result == SpatialCreditResult::stopping) {
            return SpatialCesiumCreditBridgeResult::stopping;
        }
        if (aggregate_result != SpatialCreditResult::accepted &&
            aggregate_result != SpatialCreditResult::unchanged) {
            ++aggregation_failures;
            return SpatialCesiumCreditBridgeResult::aggregation_failure;
        }
        owner_to_source.emplace(owner_id, &source);
        source_to_owner.emplace(&source, owner_id);
        return SpatialCesiumCreditBridgeResult::registered;
    }

    [[nodiscard]] SpatialCesiumCreditBridgeResult unregister_source(
        SpatialCreditOwnerId owner_id) {
        const auto known = owner_to_source.find(owner_id);
        if (known == owner_to_source.end()) {
            return SpatialCesiumCreditBridgeResult::not_found;
        }
        const SpatialCreditResult aggregate_result =
            aggregator.remove_owner(owner_id);
        if (aggregate_result != SpatialCreditResult::removed) {
            ++aggregation_failures;
            return aggregate_result == SpatialCreditResult::stopping
                ? SpatialCesiumCreditBridgeResult::stopping
                : SpatialCesiumCreditBridgeResult::aggregation_failure;
        }
        source_to_owner.erase(known->second);
        owner_to_source.erase(known);
        return SpatialCesiumCreditBridgeResult::removed;
    }

    [[nodiscard]] SpatialCesiumCreditBridgeResult refresh() {
        if (!valid()) {
            return SpatialCesiumCreditBridgeResult::invalid_configuration;
        }
        std::map<SpatialCreditOwnerId, std::map<std::string, bool>> current;
        for (const auto& [owner_id, source] : owner_to_source) {
            (void)source;
            current.emplace(owner_id, std::map<std::string, bool>{});
        }

        const CesiumUtility::CreditsSnapshot& upstream =
            credit_system->getSnapshot(CesiumUtility::CreditFilteringMode::None);
        last_upstream_current_credits = upstream.currentCredits.size();
        last_unbound_active_credits = 0;
        for (const CesiumUtility::Credit& credit : upstream.currentCredits) {
            const CesiumUtility::CreditSource* source =
                credit_system->getCreditSource(credit);
            const auto owner = source_to_owner.find(source);
            if (owner == source_to_owner.end()) {
                ++last_unbound_active_credits;
                continue;
            }
            const std::string& markup = credit_system->getHtml(credit);
            const bool show = credit_system->shouldBeShownOnScreen(credit);
            auto& owner_credits = current[owner->second];
            const auto existing = owner_credits.find(markup);
            if (existing == owner_credits.end()) {
                owner_credits.emplace(markup, show);
            } else {
                existing->second = existing->second || show;
            }
        }

        std::vector<SpatialCreditOwnerSet> updates;
        updates.reserve(current.size());
        for (auto& [owner_id, credits] : current) {
            SpatialCreditOwnerSet update;
            update.owner_id = owner_id;
            update.credits.reserve(credits.size());
            for (auto& [markup, show] : credits) {
                update.credits.push_back({std::move(markup), show});
            }
            updates.push_back(std::move(update));
        }
        const SpatialCreditResult aggregate_result =
            aggregator.replace_owner_sets(std::move(updates));
        ++refreshes;
        if (aggregate_result == SpatialCreditResult::accepted) {
            return SpatialCesiumCreditBridgeResult::accepted;
        }
        if (aggregate_result == SpatialCreditResult::unchanged) {
            return SpatialCesiumCreditBridgeResult::unchanged;
        }
        if (aggregate_result == SpatialCreditResult::stopping) {
            return SpatialCesiumCreditBridgeResult::stopping;
        }
        ++aggregation_failures;
        return SpatialCesiumCreditBridgeResult::aggregation_failure;
    }

    std::shared_ptr<CesiumUtility::CreditSystem> credit_system;
    SpatialCreditAggregator& aggregator;
    std::map<SpatialCreditOwnerId, const CesiumUtility::CreditSource*>
        owner_to_source;
    std::unordered_map<const CesiumUtility::CreditSource*, SpatialCreditOwnerId>
        source_to_owner;
    std::uint64_t refreshes = 0;
    std::uint64_t last_upstream_current_credits = 0;
    std::uint64_t last_unbound_active_credits = 0;
    std::uint64_t aggregation_failures = 0;
};

SpatialCesiumCreditBridge::SpatialCesiumCreditBridge(
    std::shared_ptr<CesiumUtility::CreditSystem> credit_system,
    SpatialCreditAggregator& aggregator)
    : impl_(std::make_unique<Impl>(std::move(credit_system), aggregator)) {}

SpatialCesiumCreditBridge::~SpatialCesiumCreditBridge() = default;

bool SpatialCesiumCreditBridge::valid() const noexcept {
    return impl_->valid();
}

SpatialCesiumCreditBridgeResult
SpatialCesiumCreditBridge::register_tileset_source(
    SpatialCreditOwnerId owner_id,
    const CesiumUtility::CreditSource& source) {
    return impl_->register_source(owner_id, source);
}

SpatialCesiumCreditBridgeResult
SpatialCesiumCreditBridge::unregister_tileset_source(
    SpatialCreditOwnerId owner_id) {
    return impl_->unregister_source(owner_id);
}

SpatialCesiumCreditBridgeResult SpatialCesiumCreditBridge::refresh() {
    return impl_->refresh();
}

SpatialCesiumCreditBridgeSnapshot SpatialCesiumCreditBridge::snapshot() const {
    return {
        impl_->valid(),
        impl_->owner_to_source.size(),
        impl_->refreshes,
        impl_->last_upstream_current_credits,
        impl_->last_unbound_active_credits,
        impl_->aggregation_failures,
    };
}

const SpatialCesiumCreditBridgeIdentity&
spatial_cesium_credit_bridge_identity() noexcept {
    static constexpr SpatialCesiumCreditBridgeIdentity identity{
        "gdspatial.core.credit_aggregation.internal.v1",
        "explicit_tileset_owner_to_CreditSource",
        "None",
        false,
        false,
        true,
    };
    return identity;
}

} // namespace gdspatial
