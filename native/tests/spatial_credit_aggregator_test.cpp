#include <gdspatial/core/spatial_credit_aggregator.h>

#include <cstdlib>
#include <iostream>
#include <string>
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
            std::cerr << "[gdspatial-credit-aggregator] FAIL (" << failures_
                      << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-credit-aggregator] PASS (" << checks_
                  << " checks; exact UTF-8 identity, shared owners, atomic replacement)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

[[nodiscard]] const gdspatial::SpatialCreditEntry* find_credit(
    const std::vector<gdspatial::SpatialCreditEntry>& entries,
    std::string_view markup) {
    for (const gdspatial::SpatialCreditEntry& entry : entries) {
        if (entry.markup == markup) {
            return &entry;
        }
    }
    return nullptr;
}

} // namespace

int main() {
    using namespace gdspatial;

    CheckContext check;
    const SpatialCreditAggregationIdentity& identity =
        spatial_credit_aggregation_identity();
    check.expect(
        identity.id == "gdspatial.core.credit_aggregation.internal.v1" &&
            identity.scope == "process" &&
            identity.identity_field == "exact_utf8_attribution_markup",
        "credit identity is process-scoped and exact");
    check.expect(
        identity.show_on_screen_merge == "logical_or" &&
            !identity.markup_execution_allowed &&
            identity.atomic_owner_set_replace &&
            identity.shared_credit_survives_until_final_owner_removal,
        "presentation and shared-owner policies are frozen");
    check.expect(
        identity.max_markup_bytes == 65536 &&
            identity.max_credits_per_owner == 1024 &&
            identity.max_registered_owners == 65536 &&
            identity.max_total_owner_credit_references == 262144 &&
            identity.max_pending_events == 262144,
        "credit input and event limits are bounded");

    SpatialCreditAggregator aggregator;
    check.expect(
        aggregator.snapshot().accepting_updates &&
            aggregator.entries().empty(),
        "empty process aggregator starts accepting updates");

    const std::string alpha = "<a href='https://a.example'>Alpha</a>";
    const std::string shared = "<span>Shared attribution</span>";
    const std::string beta = "<span>Beta</span>";
    check.expect(
        aggregator.replace_owner_credits(
            10,
            {{shared, false}, {alpha, true}}) == SpatialCreditResult::accepted,
        "first tileset atomically publishes two credits");
    std::vector<SpatialCreditEntry> entries = aggregator.entries();
    check.expect(
        entries.size() == 2 && entries[0].markup == alpha &&
            entries[1].markup == shared,
        "credit presentation order is deterministic");
    check.expect(
        find_credit(entries, shared)->owner_count == 1 &&
            !find_credit(entries, shared)->show_on_screen,
        "single-owner credit preserves its display flag");

    check.expect(
        aggregator.replace_owner_credits(
            20,
            {{shared, true}, {beta, false}}) == SpatialCreditResult::accepted,
        "second tileset publishes a shared and a unique credit");
    entries = aggregator.entries();
    const SpatialCreditEntry* shared_entry = find_credit(entries, shared);
    check.expect(
        entries.size() == 3 && shared_entry && shared_entry->owner_count == 2 &&
            shared_entry->show_on_screen,
        "shared exact markup deduplicates and show-on-screen merges with OR");
    check.expect(
        aggregator.snapshot().registered_owner_sets == 2 &&
            aggregator.snapshot().total_owner_credit_references == 4,
        "snapshot distinguishes unique credits from owner references");

    std::vector<SpatialCreditEvent> events = aggregator.consume_events();
    check.expect(
        events.size() == 4 && events.front().sequence == 1 &&
            events.back().sequence == 4 && events.back().generation == 2,
        "added and shared-credit update events are ordered");
    check.expect(
        aggregator.replace_owner_credits(
            20,
            {{beta, false}, {shared, true}}) == SpatialCreditResult::unchanged &&
            aggregator.consume_events().empty(),
        "owner-set order does not create false changes");

    check.expect(
        aggregator.replace_owner_sets({
            {10, {{alpha, true}}},
            {20, {{shared, true}, {beta, false}}},
        }) == SpatialCreditResult::accepted,
        "multi-owner replacement commits as one generation");
    entries = aggregator.entries();
    shared_entry = find_credit(entries, shared);
    check.expect(
        shared_entry && shared_entry->owner_count == 1 &&
            shared_entry->show_on_screen,
        "one shared-credit owner can leave without removing the survivor");
    events = aggregator.consume_events();
    bool shared_was_updated = false;
    bool shared_was_removed = false;
    for (const SpatialCreditEvent& event : events) {
        if (event.markup == shared) {
            shared_was_updated =
                event.kind == SpatialCreditEventKind::updated &&
                event.owner_count == 1;
            shared_was_removed =
                event.kind == SpatialCreditEventKind::removed;
        }
    }
    check.expect(
        shared_was_updated && !shared_was_removed,
        "shared credit emits update rather than removal while one owner remains");

    check.expect(
        aggregator.remove_owner(20) == SpatialCreditResult::removed,
        "final shared-credit owner removal succeeds");
    check.expect(
        !find_credit(aggregator.entries(), shared) &&
            find_credit(aggregator.entries(), alpha),
        "shared credit disappears only after its final owner leaves");
    events = aggregator.consume_events();
    bool final_shared_removed = false;
    for (const SpatialCreditEvent& event : events) {
        final_shared_removed = final_shared_removed ||
            (event.markup == shared &&
             event.kind == SpatialCreditEventKind::removed &&
             event.owner_count == 0);
    }
    check.expect(
        final_shared_removed,
        "final owner removal emits one explicit credit removal");

    const SpatialCreditSnapshot before_invalid = aggregator.snapshot();
    check.expect(
        aggregator.replace_owner_sets({{30, {}}, {30, {}}}) ==
            SpatialCreditResult::duplicate_owner,
        "duplicate owner in an atomic batch fails closed");
    check.expect(
        aggregator.replace_owner_credits(
            30,
            {{"duplicate", false}, {"duplicate", true}}) ==
            SpatialCreditResult::duplicate_credit,
        "duplicate exact markup in one owner set fails closed");
    check.expect(
        aggregator.snapshot().generation == before_invalid.generation &&
            aggregator.snapshot().registered_owner_sets ==
                before_invalid.registered_owner_sets,
        "rejected atomic updates leave all state unchanged");

    const std::string invalid_utf8("\xc0\xaf", 2);
    const std::string embedded_nul("a\0b", 3);
    check.expect(
        aggregator.replace_owner_credits(30, {{invalid_utf8, false}}) ==
                SpatialCreditResult::invalid_input &&
            aggregator.replace_owner_credits(30, {{embedded_nul, false}}) ==
                SpatialCreditResult::invalid_input,
        "invalid UTF-8 and embedded NUL markup fail closed");
    check.expect(
        aggregator.replace_owner_credits(
            30,
            {{std::string(identity.max_markup_bytes + 1, 'x'), false}}) ==
            SpatialCreditResult::invalid_input,
        "oversized markup fails before publication");
    std::vector<SpatialCreditContribution> too_many;
    too_many.reserve(identity.max_credits_per_owner + 1);
    for (std::size_t index = 0;
         index <= identity.max_credits_per_owner;
         ++index) {
        too_many.push_back({"credit-" + std::to_string(index), false});
    }
    check.expect(
        aggregator.replace_owner_credits(30, std::move(too_many)) ==
            SpatialCreditResult::capacity_exceeded,
        "per-owner credit count is bounded");

    check.expect(
        aggregator.replace_owner_credits(30, {}) ==
            SpatialCreditResult::accepted,
        "empty owner set registers lifecycle ownership without fake credit");
    check.expect(
        aggregator.begin_shutdown() == SpatialCreditResult::shutdown_started &&
            aggregator.replace_owner_credits(40, {}) ==
                SpatialCreditResult::stopping &&
            aggregator.finish_shutdown() == SpatialCreditResult::drain_pending,
        "shutdown closes updates but waits for registered tileset owners");
    check.expect(
        aggregator.remove_owner(10) == SpatialCreditResult::removed &&
            aggregator.remove_owner(30) == SpatialCreditResult::removed &&
            aggregator.finish_shutdown() ==
                SpatialCreditResult::shutdown_complete,
        "owner-first reverse teardown reaches exact zero");
    const SpatialCreditSnapshot stopped = aggregator.snapshot();
    check.expect(
        stopped.shutdown_complete && stopped.registered_owner_sets == 0 &&
            stopped.unique_credits == 0 && stopped.pending_events == 0,
        "stopped credit aggregator reconciles owners, credits, and events");

    return check.finish();
}
