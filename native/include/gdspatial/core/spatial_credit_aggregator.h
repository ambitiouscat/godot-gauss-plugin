#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial {

using SpatialCreditOwnerId = std::uint64_t;

enum class SpatialCreditResult : std::uint8_t {
    accepted,
    unchanged,
    removed,
    shutdown_started,
    shutdown_complete,
    invalid_input,
    capacity_exceeded,
    duplicate_owner,
    duplicate_credit,
    not_found,
    drain_pending,
    stopping,
};

struct SpatialCreditContribution final {
    std::string markup;
    bool show_on_screen = false;

    bool operator==(const SpatialCreditContribution&) const = default;
};

struct SpatialCreditOwnerSet final {
    SpatialCreditOwnerId owner_id = 0;
    std::vector<SpatialCreditContribution> credits;
};

struct SpatialCreditEntry final {
    std::string markup;
    bool show_on_screen = false;
    std::uint64_t owner_count = 0;
};

enum class SpatialCreditEventKind : std::uint8_t {
    added,
    updated,
    removed,
};

struct SpatialCreditEvent final {
    SpatialCreditEventKind kind = SpatialCreditEventKind::added;
    std::uint64_t sequence = 0;
    std::uint64_t generation = 0;
    std::string markup;
    bool show_on_screen = false;
    std::uint64_t owner_count = 0;
};

struct SpatialCreditSnapshot final {
    bool accepting_updates = true;
    bool stopping = false;
    bool shutdown_complete = false;
    std::uint64_t generation = 0;
    std::uint64_t registered_owner_sets = 0;
    std::uint64_t unique_credits = 0;
    std::uint64_t total_owner_credit_references = 0;
    std::uint64_t pending_events = 0;
};

struct SpatialCreditAggregationIdentity final {
    std::string_view id;
    std::string_view scope;
    std::string_view identity_field;
    std::string_view show_on_screen_merge;
    bool markup_execution_allowed;
    bool atomic_owner_set_replace;
    bool shared_credit_survives_until_final_owner_removal;
    std::size_t max_markup_bytes;
    std::size_t max_credits_per_owner;
    std::size_t max_registered_owners;
    std::size_t max_total_owner_credit_references;
    std::size_t max_pending_events;
};

// Process-scoped, main-thread-only attribution aggregation. Markup is opaque
// UTF-8 data for a later escaped/sanitized UI; this class never executes it.
class SpatialCreditAggregator final {
public:
    SpatialCreditAggregator();
    ~SpatialCreditAggregator();

    SpatialCreditAggregator(const SpatialCreditAggregator&) = delete;
    SpatialCreditAggregator& operator=(const SpatialCreditAggregator&) = delete;

    [[nodiscard]] SpatialCreditResult replace_owner_credits(
        SpatialCreditOwnerId owner_id,
        std::vector<SpatialCreditContribution> credits);
    [[nodiscard]] SpatialCreditResult replace_owner_sets(
        std::vector<SpatialCreditOwnerSet> owner_sets);
    [[nodiscard]] SpatialCreditResult remove_owner(
        SpatialCreditOwnerId owner_id);

    [[nodiscard]] std::vector<SpatialCreditEntry> entries() const;
    [[nodiscard]] std::vector<SpatialCreditEvent> consume_events();
    [[nodiscard]] SpatialCreditSnapshot snapshot() const;

    [[nodiscard]] SpatialCreditResult begin_shutdown();
    [[nodiscard]] SpatialCreditResult finish_shutdown();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] const SpatialCreditAggregationIdentity&
spatial_credit_aggregation_identity() noexcept;
[[nodiscard]] std::string_view spatial_credit_result_name(
    SpatialCreditResult result) noexcept;

} // namespace gdspatial
