#include <gdspatial/core/spatial_budget_coordinator.h>

#include <gdspatial/core/spatial_raw_byte_budget.h>

#include <algorithm>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#ifndef GDSPATIAL_BUDGET_CONTRACT_ID
#error "GDSPATIAL_BUDGET_CONTRACT_ID must come from the checked budget manifest"
#endif

namespace gdspatial {
namespace {

enum class AccountingState : std::uint8_t {
    reserved,
    committed,
    pending_retirement,
};

[[nodiscard]] bool config_valid(
    std::uint64_t device_id,
    const SpatialBudgetConfig& config) noexcept {
    return device_id != 0 && config.device_gpu_bytes != 0 &&
           config.device_staging_bytes != 0 &&
           config.world_decoded_bytes != 0 &&
           config.world_transition_bytes != 0 &&
           config.view_workspace_bytes != 0 &&
           config.cesium_maximum_cached_bytes != 0 &&
           config.cesium_maximum_cached_bytes <=
               static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) &&
           config.maximum_simultaneous_tile_loads != 0;
}

[[nodiscard]] std::uint64_t used_bytes(
    const SpatialBudgetTotals& totals) noexcept {
    return totals.reserved + totals.committed + totals.pending_retirement;
}

[[nodiscard]] bool try_reserve(
    SpatialBudgetTotals& totals,
    std::uint64_t bytes) noexcept {
    const std::uint64_t used = used_bytes(totals);
    if (bytes == 0 || used > totals.configured ||
        bytes > totals.configured - used) {
        return false;
    }
    totals.reserved += bytes;
    totals.peak = std::max(totals.peak, used + bytes);
    return true;
}

[[nodiscard]] SpatialBudgetResult failure_result(
    SpatialBudgetFailureMode mode) noexcept {
    switch (mode) {
        case SpatialBudgetFailureMode::throttle:
            return SpatialBudgetResult::throttled;
        case SpatialBudgetFailureMode::deny_feature:
            return SpatialBudgetResult::feature_denied;
        case SpatialBudgetFailureMode::fail_root:
            return SpatialBudgetResult::budget_exceeded;
    }
    return SpatialBudgetResult::invalid_request;
}

[[nodiscard]] bool valid_identity(std::string_view identity) noexcept {
    if (identity.empty() || identity.size() > 262144) {
        return false;
    }
    for (const unsigned char character : identity) {
        if (character < 0x20U || character == 0x7fU) {
            return false;
        }
    }
    return true;
}

} // namespace

class SpatialBudgetCoordinator::Impl final {
public:
    struct WorldRecord final {
        SpatialBudgetTotals decoded;
        SpatialBudgetTotals transition;
        std::uint64_t view_count = 0;
    };

    struct ViewRecord final {
        std::uint64_t world_id = 0;
        SpatialBudgetTotals workspace;
    };

    struct TicketRecord final {
        SpatialBudgetCategory category = SpatialBudgetCategory::decoded_cpu;
        std::uint64_t owner_id = 0;
        std::uint64_t bytes = 0;
        AccountingState state = AccountingState::reserved;
        std::string gpu_identity;
    };

    struct GpuAllocation final {
        std::uint64_t bytes = 0;
        std::uint64_t active_references = 0;
        std::uint64_t pending_references = 0;
        AccountingState state = AccountingState::reserved;
    };

    Impl(std::uint64_t device_id, SpatialBudgetConfig value)
        : rendering_device_owner_id(device_id), config(std::move(value)) {
        valid = config_valid(rendering_device_owner_id, config);
        physical_gpu.configured = config.device_gpu_bytes;
        staging.configured = config.device_staging_bytes;
    }

    [[nodiscard]] SpatialBudgetTotals* totals_for(
        SpatialBudgetCategory category,
        std::uint64_t owner_id) {
        if (category == SpatialBudgetCategory::physical_gpu) {
            return worlds.contains(owner_id) ? &physical_gpu : nullptr;
        }
        if (category == SpatialBudgetCategory::staging_upload) {
            return worlds.contains(owner_id) ? &staging : nullptr;
        }
        if (category == SpatialBudgetCategory::decoded_cpu) {
            const auto world = worlds.find(owner_id);
            return world == worlds.end() ? nullptr : &world->second.decoded;
        }
        if (category == SpatialBudgetCategory::transition) {
            const auto world = worlds.find(owner_id);
            return world == worlds.end() ? nullptr : &world->second.transition;
        }
        const auto view = views.find(owner_id);
        return view == views.end() ? nullptr : &view->second.workspace;
    }

    [[nodiscard]] std::uint64_t next_ticket() noexcept {
        if (next_ticket_id == std::numeric_limits<std::uint64_t>::max()) {
            return 0;
        }
        return next_ticket_id++;
    }

    [[nodiscard]] std::uint64_t next_load() noexcept {
        if (next_load_token == std::numeric_limits<std::uint64_t>::max()) {
            return 0;
        }
        return next_load_token++;
    }

    std::uint64_t rendering_device_owner_id = 0;
    SpatialBudgetConfig config;
    bool valid = false;
    mutable std::mutex mutex;
    SpatialBudgetTotals physical_gpu;
    SpatialBudgetTotals staging;
    std::unordered_map<std::uint64_t, WorldRecord> worlds;
    std::unordered_map<std::uint64_t, ViewRecord> views;
    std::unordered_map<std::uint64_t, TicketRecord> tickets;
    std::unordered_map<std::string, GpuAllocation> gpu_allocations;
    std::unordered_set<std::uint64_t> load_tokens;
    std::uint64_t next_ticket_id = 1;
    std::uint64_t next_load_token = 1;
};

SpatialBudgetCoordinator::SpatialBudgetCoordinator(
    std::uint64_t rendering_device_owner_id,
    SpatialBudgetConfig config)
    : impl_(std::make_unique<Impl>(rendering_device_owner_id, std::move(config))) {}

SpatialBudgetCoordinator::~SpatialBudgetCoordinator() = default;

bool SpatialBudgetCoordinator::valid() const noexcept { return impl_->valid; }

const SpatialBudgetConfig& SpatialBudgetCoordinator::config() const noexcept {
    return impl_->config;
}

SpatialBudgetResult SpatialBudgetCoordinator::register_world(std::uint64_t world_id) {
    std::scoped_lock lock(impl_->mutex);
    if (!impl_->valid || world_id == 0 || impl_->views.contains(world_id)) {
        return SpatialBudgetResult::invalid_owner;
    }
    if (impl_->worlds.contains(world_id)) {
        return SpatialBudgetResult::already_registered;
    }
    Impl::WorldRecord world;
    world.decoded.configured = impl_->config.world_decoded_bytes;
    world.transition.configured = impl_->config.world_transition_bytes;
    impl_->worlds.emplace(world_id, world);
    return SpatialBudgetResult::accepted;
}

SpatialBudgetResult SpatialBudgetCoordinator::register_view(
    std::uint64_t view_id,
    std::uint64_t world_id) {
    std::scoped_lock lock(impl_->mutex);
    if (!impl_->valid || view_id == 0 || impl_->worlds.contains(view_id)) {
        return SpatialBudgetResult::invalid_owner;
    }
    if (impl_->views.contains(view_id)) {
        return SpatialBudgetResult::already_registered;
    }
    const auto world = impl_->worlds.find(world_id);
    if (world == impl_->worlds.end()) {
        return SpatialBudgetResult::invalid_owner;
    }
    Impl::ViewRecord view;
    view.world_id = world_id;
    view.workspace.configured = impl_->config.view_workspace_bytes;
    impl_->views.emplace(view_id, view);
    ++world->second.view_count;
    return SpatialBudgetResult::accepted;
}

SpatialBudgetResult SpatialBudgetCoordinator::remove_view(std::uint64_t view_id) {
    std::scoped_lock lock(impl_->mutex);
    const auto view = impl_->views.find(view_id);
    if (view == impl_->views.end()) {
        return SpatialBudgetResult::not_found;
    }
    if (used_bytes(view->second.workspace) != 0 ||
        std::any_of(
            impl_->tickets.begin(),
            impl_->tickets.end(),
            [view_id](const auto& entry) {
                return entry.second.owner_id == view_id;
            })) {
        return SpatialBudgetResult::live_allocations;
    }
    const std::uint64_t world_id = view->second.world_id;
    impl_->views.erase(view);
    --impl_->worlds.at(world_id).view_count;
    return SpatialBudgetResult::released;
}

SpatialBudgetResult SpatialBudgetCoordinator::remove_world(std::uint64_t world_id) {
    std::scoped_lock lock(impl_->mutex);
    const auto world = impl_->worlds.find(world_id);
    if (world == impl_->worlds.end()) {
        return SpatialBudgetResult::not_found;
    }
    if (world->second.view_count != 0 || used_bytes(world->second.decoded) != 0 ||
        used_bytes(world->second.transition) != 0 ||
        std::any_of(
            impl_->tickets.begin(),
            impl_->tickets.end(),
            [world_id](const auto& entry) {
                return entry.second.owner_id == world_id;
            })) {
        return SpatialBudgetResult::live_allocations;
    }
    impl_->worlds.erase(world);
    return SpatialBudgetResult::released;
}

SpatialLoadAdmission SpatialBudgetCoordinator::begin_load() {
    std::scoped_lock lock(impl_->mutex);
    if (!impl_->valid) {
        return {SpatialBudgetResult::invalid_configuration, 0};
    }
    if (impl_->load_tokens.size() >=
        impl_->config.maximum_simultaneous_tile_loads) {
        return {SpatialBudgetResult::throttled, 0};
    }
    const std::uint64_t token = impl_->next_load();
    if (token == 0) {
        return {SpatialBudgetResult::invalid_configuration, 0};
    }
    impl_->load_tokens.insert(token);
    return {SpatialBudgetResult::accepted, token};
}

SpatialBudgetResult SpatialBudgetCoordinator::finish_load(std::uint64_t token) {
    std::scoped_lock lock(impl_->mutex);
    return impl_->load_tokens.erase(token) == 1
               ? SpatialBudgetResult::released
               : SpatialBudgetResult::not_found;
}

SpatialBudgetTicket SpatialBudgetCoordinator::reserve(
    const SpatialBudgetRequest& request) {
    std::scoped_lock lock(impl_->mutex);
    if (!impl_->valid) {
        return {SpatialBudgetResult::invalid_configuration, 0, false};
    }
    SpatialBudgetTotals* totals = impl_->totals_for(request.category, request.owner_id);
    if (totals == nullptr) {
        return {SpatialBudgetResult::invalid_owner, 0, false};
    }
    if (request.bytes == 0) {
        return {SpatialBudgetResult::invalid_request, 0, false};
    }
    if (request.category == SpatialBudgetCategory::physical_gpu) {
        if (!valid_identity(request.accounting_identity)) {
            return {SpatialBudgetResult::invalid_request, 0, false};
        }
        const auto allocation =
            impl_->gpu_allocations.find(std::string(request.accounting_identity));
        if (allocation != impl_->gpu_allocations.end()) {
            if (allocation->second.bytes != request.bytes) {
                return {SpatialBudgetResult::identity_conflict, 0, false};
            }
            if (allocation->second.state != AccountingState::committed) {
                return {failure_result(request.failure_mode), 0, false};
            }
            const std::uint64_t ticket_id = impl_->next_ticket();
            if (ticket_id == 0) {
                return {SpatialBudgetResult::invalid_configuration, 0, false};
            }
            ++allocation->second.active_references;
            impl_->tickets.emplace(
                ticket_id,
                Impl::TicketRecord{
                    request.category,
                    request.owner_id,
                    request.bytes,
                    AccountingState::committed,
                    std::string(request.accounting_identity),
                });
            return {SpatialBudgetResult::shared, ticket_id, true};
        }
    }
    if (!try_reserve(*totals, request.bytes)) {
        return {failure_result(request.failure_mode), 0, false};
    }
    const std::uint64_t ticket_id = impl_->next_ticket();
    if (ticket_id == 0) {
        totals->reserved -= request.bytes;
        return {SpatialBudgetResult::invalid_configuration, 0, false};
    }
    std::string identity;
    if (request.category == SpatialBudgetCategory::physical_gpu) {
        identity = std::string(request.accounting_identity);
        impl_->gpu_allocations.emplace(
            identity,
            Impl::GpuAllocation{
                request.bytes,
                1,
                0,
                AccountingState::reserved,
            });
    }
    impl_->tickets.emplace(
        ticket_id,
        Impl::TicketRecord{
            request.category,
            request.owner_id,
            request.bytes,
            AccountingState::reserved,
            std::move(identity),
        });
    return {SpatialBudgetResult::accepted, ticket_id, false};
}

SpatialBudgetResult SpatialBudgetCoordinator::commit(std::uint64_t ticket_id) {
    std::scoped_lock lock(impl_->mutex);
    const auto ticket = impl_->tickets.find(ticket_id);
    if (ticket == impl_->tickets.end()) {
        return SpatialBudgetResult::not_found;
    }
    if (ticket->second.state != AccountingState::reserved) {
        return SpatialBudgetResult::invalid_transition;
    }
    SpatialBudgetTotals* totals =
        impl_->totals_for(ticket->second.category, ticket->second.owner_id);
    if (totals == nullptr || totals->reserved < ticket->second.bytes) {
        return SpatialBudgetResult::invalid_transition;
    }
    totals->reserved -= ticket->second.bytes;
    totals->committed += ticket->second.bytes;
    ticket->second.state = AccountingState::committed;
    if (ticket->second.category == SpatialBudgetCategory::physical_gpu) {
        impl_->gpu_allocations.at(ticket->second.gpu_identity).state =
            AccountingState::committed;
    }
    return SpatialBudgetResult::committed;
}

SpatialBudgetResult SpatialBudgetCoordinator::cancel(std::uint64_t ticket_id) {
    std::scoped_lock lock(impl_->mutex);
    const auto ticket = impl_->tickets.find(ticket_id);
    if (ticket == impl_->tickets.end()) {
        return SpatialBudgetResult::not_found;
    }
    if (ticket->second.state != AccountingState::reserved) {
        return SpatialBudgetResult::invalid_transition;
    }
    SpatialBudgetTotals* totals =
        impl_->totals_for(ticket->second.category, ticket->second.owner_id);
    if (totals == nullptr || totals->reserved < ticket->second.bytes) {
        return SpatialBudgetResult::invalid_transition;
    }
    totals->reserved -= ticket->second.bytes;
    if (ticket->second.category == SpatialBudgetCategory::physical_gpu) {
        impl_->gpu_allocations.erase(ticket->second.gpu_identity);
    }
    impl_->tickets.erase(ticket);
    return SpatialBudgetResult::cancelled;
}

SpatialBudgetResult SpatialBudgetCoordinator::begin_retire(
    std::uint64_t ticket_id) {
    std::scoped_lock lock(impl_->mutex);
    const auto ticket = impl_->tickets.find(ticket_id);
    if (ticket == impl_->tickets.end()) {
        return SpatialBudgetResult::not_found;
    }
    if (ticket->second.state != AccountingState::committed) {
        return SpatialBudgetResult::invalid_transition;
    }
    SpatialBudgetTotals* totals =
        impl_->totals_for(ticket->second.category, ticket->second.owner_id);
    if (totals == nullptr) {
        return SpatialBudgetResult::invalid_transition;
    }
    if (ticket->second.category == SpatialBudgetCategory::physical_gpu) {
        const auto allocation =
            impl_->gpu_allocations.find(ticket->second.gpu_identity);
        if (allocation == impl_->gpu_allocations.end() ||
            allocation->second.state != AccountingState::committed ||
            allocation->second.active_references == 0) {
            return SpatialBudgetResult::invalid_transition;
        }
        --allocation->second.active_references;
        ++allocation->second.pending_references;
        if (allocation->second.active_references == 0) {
            if (totals->committed < allocation->second.bytes) {
                ++allocation->second.active_references;
                --allocation->second.pending_references;
                return SpatialBudgetResult::invalid_transition;
            }
            totals->committed -= allocation->second.bytes;
            totals->pending_retirement += allocation->second.bytes;
            allocation->second.state = AccountingState::pending_retirement;
        }
        ticket->second.state = AccountingState::pending_retirement;
        return SpatialBudgetResult::retirement_started;
    }
    if (totals->committed < ticket->second.bytes) {
        return SpatialBudgetResult::invalid_transition;
    }
    totals->committed -= ticket->second.bytes;
    totals->pending_retirement += ticket->second.bytes;
    ticket->second.state = AccountingState::pending_retirement;
    return SpatialBudgetResult::retirement_started;
}

SpatialBudgetResult SpatialBudgetCoordinator::finish_retire(
    std::uint64_t ticket_id) {
    std::scoped_lock lock(impl_->mutex);
    const auto ticket = impl_->tickets.find(ticket_id);
    if (ticket == impl_->tickets.end()) {
        return SpatialBudgetResult::not_found;
    }
    if (ticket->second.state != AccountingState::pending_retirement) {
        return SpatialBudgetResult::invalid_transition;
    }
    SpatialBudgetTotals* totals =
        impl_->totals_for(ticket->second.category, ticket->second.owner_id);
    if (totals == nullptr) {
        return SpatialBudgetResult::invalid_transition;
    }
    if (ticket->second.category == SpatialBudgetCategory::physical_gpu) {
        const auto allocation =
            impl_->gpu_allocations.find(ticket->second.gpu_identity);
        if (allocation == impl_->gpu_allocations.end() ||
            allocation->second.pending_references == 0) {
            return SpatialBudgetResult::invalid_transition;
        }
        --allocation->second.pending_references;
        if (allocation->second.active_references == 0 &&
            allocation->second.pending_references == 0) {
            if (allocation->second.state != AccountingState::pending_retirement ||
                totals->pending_retirement < allocation->second.bytes) {
                ++allocation->second.pending_references;
                return SpatialBudgetResult::invalid_transition;
            }
            totals->pending_retirement -= allocation->second.bytes;
            impl_->gpu_allocations.erase(allocation);
        }
    } else {
        if (totals->pending_retirement < ticket->second.bytes) {
            return SpatialBudgetResult::invalid_transition;
        }
        totals->pending_retirement -= ticket->second.bytes;
    }
    impl_->tickets.erase(ticket);
    return SpatialBudgetResult::released;
}

SpatialBudgetSnapshot SpatialBudgetCoordinator::snapshot() const {
    std::scoped_lock lock(impl_->mutex);
    const SpatialRawByteBudgetSnapshot raw = spatial_raw_byte_budget_snapshot();
    SpatialBudgetSnapshot result;
    result.rendering_device_owner_id = impl_->rendering_device_owner_id;
    result.process_raw_configured = raw.limit_bytes;
    result.process_raw_inflight = raw.inflight_bytes;
    result.process_raw_peak = raw.peak_inflight_bytes;
    result.physical_gpu = impl_->physical_gpu;
    result.staging = impl_->staging;
    for (const auto& [world_id, world] : impl_->worlds) {
        (void)world_id;
        result.world_decoded_reserved += world.decoded.reserved;
        result.world_decoded_committed += world.decoded.committed;
        result.world_decoded_pending_retirement +=
            world.decoded.pending_retirement;
        result.world_transition_reserved += world.transition.reserved;
        result.world_transition_committed += world.transition.committed;
        result.world_transition_pending_retirement +=
            world.transition.pending_retirement;
    }
    for (const auto& [view_id, view] : impl_->views) {
        (void)view_id;
        result.view_workspace_reserved += view.workspace.reserved;
        result.view_workspace_committed += view.workspace.committed;
        result.view_workspace_pending_retirement +=
            view.workspace.pending_retirement;
    }
    result.registered_worlds = impl_->worlds.size();
    result.registered_views = impl_->views.size();
    result.active_tickets = impl_->tickets.size();
    result.active_loads = impl_->load_tokens.size();
    result.shared_gpu_allocations = std::count_if(
        impl_->gpu_allocations.begin(),
        impl_->gpu_allocations.end(),
        [](const auto& entry) {
            return entry.second.active_references +
                       entry.second.pending_references >
                   1;
        });
    return result;
}

std::optional<SpatialWorldBudgetSnapshot>
SpatialBudgetCoordinator::world_snapshot(std::uint64_t world_id) const {
    std::scoped_lock lock(impl_->mutex);
    const auto world = impl_->worlds.find(world_id);
    if (world == impl_->worlds.end()) {
        return std::nullopt;
    }
    return SpatialWorldBudgetSnapshot{
        world_id,
        world->second.decoded,
        world->second.transition,
        world->second.view_count,
    };
}

std::optional<SpatialViewBudgetSnapshot>
SpatialBudgetCoordinator::view_snapshot(std::uint64_t view_id) const {
    std::scoped_lock lock(impl_->mutex);
    const auto view = impl_->views.find(view_id);
    if (view == impl_->views.end()) {
        return std::nullopt;
    }
    return SpatialViewBudgetSnapshot{
        view_id,
        view->second.world_id,
        view->second.workspace,
    };
}

const SpatialBudgetContract& spatial_budget_contract() noexcept {
    static constexpr SpatialBudgetContract contract{
        GDSPATIAL_BUDGET_CONTRACT_ID,
        "process_request_raw,rendering_device_physical_gpu_staging,"
        "world_decoded_transition,view_workspace",
        "configured,reserved,committed,pending_retirement,peak",
        "maximumCachedBytes,maximumSimultaneousTileLoads",
        true,
        false,
        false,
        true,
    };
    return contract;
}

std::string_view spatial_budget_result_name(SpatialBudgetResult result) noexcept {
    switch (result) {
        case SpatialBudgetResult::accepted:
            return "ACCEPTED";
        case SpatialBudgetResult::shared:
            return "SHARED";
        case SpatialBudgetResult::committed:
            return "COMMITTED";
        case SpatialBudgetResult::retirement_started:
            return "RETIREMENT_STARTED";
        case SpatialBudgetResult::released:
            return "RELEASED";
        case SpatialBudgetResult::cancelled:
            return "CANCELLED";
        case SpatialBudgetResult::already_registered:
            return "ALREADY_REGISTERED";
        case SpatialBudgetResult::throttled:
            return "THROTTLED";
        case SpatialBudgetResult::feature_denied:
            return "FEATURE_DENIED";
        case SpatialBudgetResult::budget_exceeded:
            return "BUDGET_EXCEEDED";
        case SpatialBudgetResult::invalid_configuration:
            return "INVALID_CONFIGURATION";
        case SpatialBudgetResult::invalid_owner:
            return "INVALID_OWNER";
        case SpatialBudgetResult::invalid_request:
            return "INVALID_REQUEST";
        case SpatialBudgetResult::invalid_transition:
            return "INVALID_TRANSITION";
        case SpatialBudgetResult::identity_conflict:
            return "IDENTITY_CONFLICT";
        case SpatialBudgetResult::live_allocations:
            return "LIVE_ALLOCATIONS";
        case SpatialBudgetResult::not_found:
            return "NOT_FOUND";
    }
    return "UNKNOWN";
}

} // namespace gdspatial
