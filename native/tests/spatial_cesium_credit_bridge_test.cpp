#include <gdspatial/core/spatial_cesium_credit_bridge.h>

#include <CesiumUtility/CreditSystem.h>

#include <cstdlib>
#include <iostream>
#include <memory>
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
            std::cerr << "[gdspatial-cesium-credit-bridge] FAIL (" << failures_
                      << "/" << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-cesium-credit-bridge] PASS (" << checks_
                  << " checks; one upstream system, two sources, final-owner removal)\n";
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
    SpatialCreditAggregator aggregator;
    const auto credit_system = std::make_shared<CesiumUtility::CreditSystem>();
    SpatialCesiumCreditBridge bridge(credit_system, aggregator);
    const SpatialCesiumCreditBridgeIdentity& identity =
        spatial_cesium_credit_bridge_identity();
    check.expect(
        bridge.valid() &&
            identity.id == "gdspatial.core.credit_aggregation.internal.v1" &&
            identity.snapshot_filtering == "None",
        "bridge binds the accepted process credit contract");
    check.expect(
        !identity.owns_credit_system &&
            !identity.mutates_upstream_references &&
            identity.exposes_unbound_active_credit_telemetry,
        "bridge does not duplicate Cesium reference authority");

    auto source_a =
        std::make_unique<CesiumUtility::CreditSource>(credit_system);
    auto source_b =
        std::make_unique<CesiumUtility::CreditSource>(credit_system);
    check.expect(
        bridge.register_tileset_source(10, *source_a) ==
                SpatialCesiumCreditBridgeResult::registered &&
            bridge.register_tileset_source(20, *source_b) ==
                SpatialCesiumCreditBridgeResult::registered,
        "two explicit tileset credit sources register");
    check.expect(
        bridge.register_tileset_source(10, *source_a) ==
            SpatialCesiumCreditBridgeResult::unchanged,
        "source registration is idempotent");

    const std::string shared = "<span>Shared Cesium credit</span>";
    const std::string unique_a = "<span>Source A</span>";
    const CesiumUtility::Credit shared_a =
        credit_system->createCredit(*source_a, shared, false);
    const CesiumUtility::Credit shared_b =
        credit_system->createCredit(*source_b, shared, true);
    const CesiumUtility::Credit only_a =
        credit_system->createCredit(*source_a, unique_a, false);
    const CesiumUtility::Credit unbound =
        credit_system->createCredit("<span>Unbound process credit</span>");
    check.expect(
        credit_system->addCreditReference(shared_a) &&
            credit_system->addCreditReference(shared_b) &&
            credit_system->addCreditReference(only_a) &&
            credit_system->addCreditReference(unbound),
        "upstream references are activated by the fixture only");

    check.expect(
        bridge.refresh() == SpatialCesiumCreditBridgeResult::accepted,
        "unfiltered Cesium snapshot refreshes the neutral aggregator");
    std::vector<SpatialCreditEntry> entries = aggregator.entries();
    const SpatialCreditEntry* shared_entry = find_credit(entries, shared);
    check.expect(
        entries.size() == 2 && shared_entry && shared_entry->owner_count == 2 &&
            shared_entry->show_on_screen,
        "two Cesium sources aggregate exact shared markup once");
    const SpatialCesiumCreditBridgeSnapshot first = bridge.snapshot();
    check.expect(
        first.registered_tileset_sources == 2 &&
            first.last_upstream_current_credits == 4 &&
            first.last_unbound_active_credits == 1 &&
            first.aggregation_failures == 0,
        "unbound upstream credit is counted but never misattributed");
    check.expect(
        credit_system
                ->getSnapshot(CesiumUtility::CreditFilteringMode::None)
                .currentCredits.size() == 4,
        "bridge refresh does not remove or add upstream references");

    check.expect(
        credit_system->removeCreditReference(shared_a) &&
            credit_system->removeCreditReference(only_a) &&
            bridge.unregister_tileset_source(10) ==
                SpatialCesiumCreditBridgeResult::removed,
        "first simulated tileset unload releases only its owner set");
    source_a.reset();
    entries = aggregator.entries();
    shared_entry = find_credit(entries, shared);
    check.expect(
        entries.size() == 1 && shared_entry && shared_entry->owner_count == 1 &&
            shared_entry->show_on_screen,
        "shared credit remains exposed for the surviving tileset");
    std::vector<SpatialCreditEvent> events = aggregator.consume_events();
    bool shared_removed_early = false;
    for (const SpatialCreditEvent& event : events) {
        shared_removed_early = shared_removed_early ||
            (event.markup == shared &&
             event.kind == SpatialCreditEventKind::removed);
    }
    check.expect(
        !shared_removed_early,
        "first owner unload never emits shared-credit removal");

    check.expect(
        bridge.refresh() == SpatialCesiumCreditBridgeResult::unchanged &&
            bridge.snapshot().last_upstream_current_credits == 2 &&
            bridge.snapshot().last_unbound_active_credits == 1,
        "surviving source and unbound credit remain observable");
    check.expect(
        credit_system->removeCreditReference(shared_b) &&
            bridge.unregister_tileset_source(20) ==
                SpatialCesiumCreditBridgeResult::removed,
        "final simulated tileset unload removes its owner set");
    source_b.reset();
    check.expect(
        aggregator.entries().empty() &&
            bridge.snapshot().registered_tileset_sources == 0,
        "final owner unload removes the shared presentation credit");
    events = aggregator.consume_events();
    bool shared_removed_final = false;
    for (const SpatialCreditEvent& event : events) {
        shared_removed_final = shared_removed_final ||
            (event.markup == shared &&
             event.kind == SpatialCreditEventKind::removed);
    }
    check.expect(
        shared_removed_final,
        "final owner unload emits the shared-credit removal event");

    const auto foreign_system =
        std::make_shared<CesiumUtility::CreditSystem>();
    CesiumUtility::CreditSource foreign_source(foreign_system);
    check.expect(
        bridge.register_tileset_source(30, foreign_source) ==
            SpatialCesiumCreditBridgeResult::invalid_configuration,
        "source from a second CreditSystem fails closed");
    check.expect(
        credit_system->removeCreditReference(unbound) &&
            aggregator.begin_shutdown() == SpatialCreditResult::shutdown_started &&
            aggregator.finish_shutdown() ==
                SpatialCreditResult::shutdown_complete,
        "owner-first bridge teardown leaves the process aggregator empty");

    return check.finish();
}
