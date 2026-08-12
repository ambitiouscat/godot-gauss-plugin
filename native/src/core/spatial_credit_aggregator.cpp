#include <gdspatial/core/spatial_credit_aggregator.h>

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <utility>

#ifndef GDSPATIAL_CREDIT_AGGREGATION_ID
#error "GDSPATIAL_CREDIT_AGGREGATION_ID must come from the checked contract"
#endif
#ifndef GDSPATIAL_CREDIT_MAX_MARKUP_BYTES
#error "GDSPATIAL_CREDIT_MAX_MARKUP_BYTES must come from the checked contract"
#endif
#ifndef GDSPATIAL_CREDIT_MAX_CREDITS_PER_OWNER
#error "GDSPATIAL_CREDIT_MAX_CREDITS_PER_OWNER must come from the checked contract"
#endif
#ifndef GDSPATIAL_CREDIT_MAX_REGISTERED_OWNERS
#error "GDSPATIAL_CREDIT_MAX_REGISTERED_OWNERS must come from the checked contract"
#endif
#ifndef GDSPATIAL_CREDIT_MAX_TOTAL_REFERENCES
#error "GDSPATIAL_CREDIT_MAX_TOTAL_REFERENCES must come from the checked contract"
#endif
#ifndef GDSPATIAL_CREDIT_MAX_PENDING_EVENTS
#error "GDSPATIAL_CREDIT_MAX_PENDING_EVENTS must come from the checked contract"
#endif

namespace gdspatial {
namespace {

using CreditSet = std::map<std::string, bool>;
using OwnerCreditSets = std::map<SpatialCreditOwnerId, CreditSet>;

struct AggregateCredit final {
    bool show_on_screen = false;
    std::set<SpatialCreditOwnerId> owners;

    bool operator==(const AggregateCredit&) const = default;
};

using AggregatedCredits = std::map<std::string, AggregateCredit>;

[[nodiscard]] bool continuation(unsigned char value) noexcept {
    return (value & 0xc0U) == 0x80U;
}

[[nodiscard]] bool valid_utf8(std::string_view value) noexcept {
    std::size_t index = 0;
    while (index < value.size()) {
        const unsigned char first =
            static_cast<unsigned char>(value[index]);
        if (first == 0) {
            return false;
        }
        if (first <= 0x7fU) {
            ++index;
            continue;
        }
        if (first >= 0xc2U && first <= 0xdfU) {
            if (index + 1 >= value.size() ||
                !continuation(static_cast<unsigned char>(value[index + 1]))) {
                return false;
            }
            index += 2;
            continue;
        }
        if (first >= 0xe0U && first <= 0xefU) {
            if (index + 2 >= value.size()) {
                return false;
            }
            const unsigned char second =
                static_cast<unsigned char>(value[index + 1]);
            const unsigned char third =
                static_cast<unsigned char>(value[index + 2]);
            if (!continuation(second) || !continuation(third) ||
                (first == 0xe0U && second < 0xa0U) ||
                (first == 0xedU && second > 0x9fU)) {
                return false;
            }
            index += 3;
            continue;
        }
        if (first >= 0xf0U && first <= 0xf4U) {
            if (index + 3 >= value.size()) {
                return false;
            }
            const unsigned char second =
                static_cast<unsigned char>(value[index + 1]);
            if (!continuation(second) ||
                !continuation(static_cast<unsigned char>(value[index + 2])) ||
                !continuation(static_cast<unsigned char>(value[index + 3])) ||
                (first == 0xf0U && second < 0x90U) ||
                (first == 0xf4U && second > 0x8fU)) {
                return false;
            }
            index += 4;
            continue;
        }
        return false;
    }
    return true;
}

[[nodiscard]] bool valid_markup(std::string_view markup) noexcept {
    return !markup.empty() &&
        markup.size() <= GDSPATIAL_CREDIT_MAX_MARKUP_BYTES &&
        valid_utf8(markup);
}

[[nodiscard]] AggregatedCredits aggregate(
    const OwnerCreditSets& owner_sets) {
    AggregatedCredits result;
    for (const auto& [owner_id, credits] : owner_sets) {
        for (const auto& [markup, show_on_screen] : credits) {
            AggregateCredit& credit = result[markup];
            credit.show_on_screen = credit.show_on_screen || show_on_screen;
            credit.owners.insert(owner_id);
        }
    }
    return result;
}

[[nodiscard]] std::size_t total_references(
    const OwnerCreditSets& owner_sets) noexcept {
    std::size_t result = 0;
    for (const auto& [owner_id, credits] : owner_sets) {
        (void)owner_id;
        result += credits.size();
    }
    return result;
}

[[nodiscard]] std::size_t changed_credit_count(
    const AggregatedCredits& before,
    const AggregatedCredits& after) {
    std::size_t changed = 0;
    auto previous = before.begin();
    auto current = after.begin();
    while (previous != before.end() || current != after.end()) {
        if (current == after.end() ||
            (previous != before.end() && previous->first < current->first)) {
            ++changed;
            ++previous;
        } else if (previous == before.end() || current->first < previous->first) {
            ++changed;
            ++current;
        } else {
            if (!(previous->second == current->second)) {
                ++changed;
            }
            ++previous;
            ++current;
        }
    }
    return changed;
}

} // namespace

class SpatialCreditAggregator::Impl final {
public:
    [[nodiscard]] SpatialCreditResult apply_owner_sets(
        std::vector<SpatialCreditOwnerSet> updates) {
        if (shutdown_complete || stopping) {
            return SpatialCreditResult::stopping;
        }
        if (updates.empty()) {
            return SpatialCreditResult::unchanged;
        }

        OwnerCreditSets next = owner_sets;
        std::set<SpatialCreditOwnerId> updated_owners;
        for (SpatialCreditOwnerSet& update : updates) {
            if (update.owner_id == 0) {
                return SpatialCreditResult::invalid_input;
            }
            if (!updated_owners.insert(update.owner_id).second) {
                return SpatialCreditResult::duplicate_owner;
            }
            if (update.credits.size() >
                GDSPATIAL_CREDIT_MAX_CREDITS_PER_OWNER) {
                return SpatialCreditResult::capacity_exceeded;
            }
            CreditSet normalized;
            for (SpatialCreditContribution& contribution : update.credits) {
                if (!valid_markup(contribution.markup)) {
                    return SpatialCreditResult::invalid_input;
                }
                if (!normalized
                         .emplace(
                             std::move(contribution.markup),
                             contribution.show_on_screen)
                         .second) {
                    return SpatialCreditResult::duplicate_credit;
                }
            }
            next[update.owner_id] = std::move(normalized);
        }
        if (next.size() > GDSPATIAL_CREDIT_MAX_REGISTERED_OWNERS ||
            total_references(next) > GDSPATIAL_CREDIT_MAX_TOTAL_REFERENCES) {
            return SpatialCreditResult::capacity_exceeded;
        }
        if (next == owner_sets) {
            return SpatialCreditResult::unchanged;
        }
        return commit(std::move(next));
    }

    [[nodiscard]] SpatialCreditResult remove_owner(
        SpatialCreditOwnerId owner_id) {
        if (shutdown_complete) {
            return SpatialCreditResult::stopping;
        }
        if (owner_id == 0) {
            return SpatialCreditResult::invalid_input;
        }
        const auto known = owner_sets.find(owner_id);
        if (known == owner_sets.end()) {
            return SpatialCreditResult::not_found;
        }
        OwnerCreditSets next = owner_sets;
        next.erase(owner_id);
        const SpatialCreditResult result = commit(std::move(next));
        return result == SpatialCreditResult::accepted
            ? SpatialCreditResult::removed
            : result;
    }

    [[nodiscard]] SpatialCreditResult commit(OwnerCreditSets next) {
        if (generation == std::numeric_limits<std::uint64_t>::max()) {
            return SpatialCreditResult::capacity_exceeded;
        }
        const AggregatedCredits before = aggregate(owner_sets);
        const AggregatedCredits after = aggregate(next);
        const std::size_t changed = changed_credit_count(before, after);
        if (changed > GDSPATIAL_CREDIT_MAX_PENDING_EVENTS ||
            events.size() > GDSPATIAL_CREDIT_MAX_PENDING_EVENTS - changed ||
            next_event_sequence >
                std::numeric_limits<std::uint64_t>::max() - changed) {
            return SpatialCreditResult::capacity_exceeded;
        }

        const std::uint64_t next_generation = generation + 1;
        auto previous = before.begin();
        auto current = after.begin();
        while (previous != before.end() || current != after.end()) {
            if (current == after.end() ||
                (previous != before.end() && previous->first < current->first)) {
                events.push_back({
                    SpatialCreditEventKind::removed,
                    next_event_sequence++,
                    next_generation,
                    previous->first,
                    previous->second.show_on_screen,
                    0,
                });
                ++previous;
            } else if (
                previous == before.end() || current->first < previous->first) {
                events.push_back({
                    SpatialCreditEventKind::added,
                    next_event_sequence++,
                    next_generation,
                    current->first,
                    current->second.show_on_screen,
                    current->second.owners.size(),
                });
                ++current;
            } else {
                if (!(previous->second == current->second)) {
                    events.push_back({
                        SpatialCreditEventKind::updated,
                        next_event_sequence++,
                        next_generation,
                        current->first,
                        current->second.show_on_screen,
                        current->second.owners.size(),
                    });
                }
                ++previous;
                ++current;
            }
        }
        owner_sets = std::move(next);
        generation = next_generation;
        return SpatialCreditResult::accepted;
    }

    OwnerCreditSets owner_sets;
    std::vector<SpatialCreditEvent> events;
    std::uint64_t generation = 0;
    std::uint64_t next_event_sequence = 1;
    bool stopping = false;
    bool shutdown_complete = false;
};

SpatialCreditAggregator::SpatialCreditAggregator()
    : impl_(std::make_unique<Impl>()) {}

SpatialCreditAggregator::~SpatialCreditAggregator() = default;

SpatialCreditResult SpatialCreditAggregator::replace_owner_credits(
    SpatialCreditOwnerId owner_id,
    std::vector<SpatialCreditContribution> credits) {
    std::vector<SpatialCreditOwnerSet> updates;
    updates.push_back({owner_id, std::move(credits)});
    return impl_->apply_owner_sets(std::move(updates));
}

SpatialCreditResult SpatialCreditAggregator::replace_owner_sets(
    std::vector<SpatialCreditOwnerSet> owner_sets) {
    return impl_->apply_owner_sets(std::move(owner_sets));
}

SpatialCreditResult SpatialCreditAggregator::remove_owner(
    SpatialCreditOwnerId owner_id) {
    return impl_->remove_owner(owner_id);
}

std::vector<SpatialCreditEntry> SpatialCreditAggregator::entries() const {
    std::vector<SpatialCreditEntry> result;
    const AggregatedCredits credits = aggregate(impl_->owner_sets);
    result.reserve(credits.size());
    for (const auto& [markup, credit] : credits) {
        result.push_back({
            markup,
            credit.show_on_screen,
            credit.owners.size(),
        });
    }
    return result;
}

std::vector<SpatialCreditEvent> SpatialCreditAggregator::consume_events() {
    std::vector<SpatialCreditEvent> result;
    result.swap(impl_->events);
    return result;
}

SpatialCreditSnapshot SpatialCreditAggregator::snapshot() const {
    const AggregatedCredits credits = aggregate(impl_->owner_sets);
    return {
        !impl_->stopping && !impl_->shutdown_complete,
        impl_->stopping,
        impl_->shutdown_complete,
        impl_->generation,
        impl_->owner_sets.size(),
        credits.size(),
        total_references(impl_->owner_sets),
        impl_->events.size(),
    };
}

SpatialCreditResult SpatialCreditAggregator::begin_shutdown() {
    if (impl_->shutdown_complete) {
        return SpatialCreditResult::shutdown_complete;
    }
    if (impl_->stopping) {
        return SpatialCreditResult::stopping;
    }
    impl_->stopping = true;
    return SpatialCreditResult::shutdown_started;
}

SpatialCreditResult SpatialCreditAggregator::finish_shutdown() {
    if (impl_->shutdown_complete) {
        return SpatialCreditResult::shutdown_complete;
    }
    if (!impl_->stopping || !impl_->owner_sets.empty()) {
        return SpatialCreditResult::drain_pending;
    }
    impl_->events.clear();
    impl_->shutdown_complete = true;
    return SpatialCreditResult::shutdown_complete;
}

const SpatialCreditAggregationIdentity&
spatial_credit_aggregation_identity() noexcept {
    static constexpr SpatialCreditAggregationIdentity identity{
        GDSPATIAL_CREDIT_AGGREGATION_ID,
        "process",
        "exact_utf8_attribution_markup",
        "logical_or",
        false,
        true,
        true,
        GDSPATIAL_CREDIT_MAX_MARKUP_BYTES,
        GDSPATIAL_CREDIT_MAX_CREDITS_PER_OWNER,
        GDSPATIAL_CREDIT_MAX_REGISTERED_OWNERS,
        GDSPATIAL_CREDIT_MAX_TOTAL_REFERENCES,
        GDSPATIAL_CREDIT_MAX_PENDING_EVENTS,
    };
    return identity;
}

std::string_view spatial_credit_result_name(SpatialCreditResult result) noexcept {
    switch (result) {
    case SpatialCreditResult::accepted:
        return "ACCEPTED";
    case SpatialCreditResult::unchanged:
        return "UNCHANGED";
    case SpatialCreditResult::removed:
        return "REMOVED";
    case SpatialCreditResult::shutdown_started:
        return "SHUTDOWN_STARTED";
    case SpatialCreditResult::shutdown_complete:
        return "SHUTDOWN_COMPLETE";
    case SpatialCreditResult::invalid_input:
        return "INVALID_INPUT";
    case SpatialCreditResult::capacity_exceeded:
        return "CAPACITY_EXCEEDED";
    case SpatialCreditResult::duplicate_owner:
        return "DUPLICATE_OWNER";
    case SpatialCreditResult::duplicate_credit:
        return "DUPLICATE_CREDIT";
    case SpatialCreditResult::not_found:
        return "NOT_FOUND";
    case SpatialCreditResult::drain_pending:
        return "DRAIN_PENDING";
    case SpatialCreditResult::stopping:
        return "STOPPING";
    }
    return "INVALID_INPUT";
}

} // namespace gdspatial
