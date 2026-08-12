#include <gdspatial/gaussian/gaussian_device_arena.h>

#include <algorithm>
#include <limits>
#include <map>
#include <unordered_set>
#include <utility>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace gdspatial::gaussian {
namespace {

[[nodiscard]] bool checked_add(
    std::uint64_t left,
    std::uint64_t right,
    std::uint64_t& result) noexcept {
    if (left > std::numeric_limits<std::uint64_t>::max() - right) {
        return false;
    }
    result = left + right;
    return true;
}

[[nodiscard]] bool align_up_checked(
    std::uint64_t value,
    std::uint64_t alignment,
    std::uint64_t& aligned) noexcept {
    if (alignment == 0) {
        return false;
    }
    const std::uint64_t remainder = value % alignment;
    if (remainder == 0) {
        aligned = value;
        return true;
    }
    return checked_add(value, alignment - remainder, aligned);
}

[[nodiscard]] bool valid_identity(std::string_view value) noexcept {
    if (value.empty() || value.size() > gaussian_device_arena_max_identity_bytes) {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](char character) {
        const auto byte = static_cast<unsigned char>(character);
        return byte >= 0x21U && byte <= 0x7eU;
    });
}

#if defined(__SIZEOF_INT128__)
__extension__ typedef unsigned __int128 gdspatial_exact_u128;
#endif

// Exact floor(value * 1'000'000 / divisor) with value < divisor. The
// intermediate product can exceed 64 bits for very large capacities, so the
// multiplication uses the widest exact primitive of each toolchain.
[[nodiscard]] std::uint64_t scale_million_divide(
    std::uint64_t value,
    std::uint64_t divisor) noexcept {
#if defined(_MSC_VER) && defined(_M_X64)
    std::uint64_t high = 0;
    const std::uint64_t low = _umul128(value, 1'000'000ULL, &high);
    std::uint64_t remainder = 0;
    return _udiv128(high, low, divisor, &remainder);
#elif defined(__SIZEOF_INT128__)
    const gdspatial_exact_u128 product =
        static_cast<gdspatial_exact_u128>(value) * 1'000'000U;
    return static_cast<std::uint64_t>(product / divisor);
#else
    // Portable exact path. Requires divisor < 2^63 - 1'000'000; every
    // realistic device budget (the frozen contract uses 3 GiB) satisfies it.
    std::uint64_t quotient = 0;
    std::uint64_t remainder = 0;
    for (int bit = 63; bit >= 0; --bit) {
        const std::uint64_t injected =
            ((value >> bit) & 1ULL) != 0 ? 1'000'000ULL : 0ULL;
        remainder = remainder * 2 + injected;
        quotient *= 2;
        if (remainder >= divisor) {
            const std::uint64_t multiples = remainder / divisor;
            quotient += multiples;
            remainder -= multiples * divisor;
        }
    }
    return quotient;
#endif
}

[[nodiscard]] std::uint32_t fragmentation_ratio_scaled(
    std::uint64_t total_free_bytes,
    std::uint64_t largest_free_block_bytes) noexcept {
    if (total_free_bytes == 0) {
        return 0;
    }
    const std::uint64_t occupied_share =
        scale_million_divide(largest_free_block_bytes, total_free_bytes);
    return static_cast<std::uint32_t>(1'000'000U - occupied_share);
}

struct FreeBlockList final {
    std::map<std::uint64_t, std::uint64_t> blocks;

    [[nodiscard]] std::uint64_t total_bytes() const noexcept {
        std::uint64_t total = 0;
        for (const auto& [offset, size] : blocks) {
            total += size;
        }
        return total;
    }

    [[nodiscard]] std::uint64_t largest_block() const noexcept {
        std::uint64_t largest = 0;
        for (const auto& [offset, size] : blocks) {
            largest = std::max(largest, size);
        }
        return largest;
    }

    // Deterministic best-fit: smallest sufficient block, lowest offset on
    // ties. Allocation carves from the front of the block.
    [[nodiscard]] bool allocate(
        std::uint64_t bytes,
        std::uint64_t& offset_out) {
        auto best = blocks.end();
        for (auto iterator = blocks.begin(); iterator != blocks.end();
             ++iterator) {
            if (iterator->second < bytes) {
                continue;
            }
            if (best == blocks.end() || iterator->second < best->second) {
                best = iterator;
            }
        }
        if (best == blocks.end()) {
            return false;
        }
        offset_out = best->first;
        const std::uint64_t remaining = best->second - bytes;
        const std::uint64_t next_offset = best->first + bytes;
        blocks.erase(best);
        if (remaining != 0) {
            blocks.emplace(next_offset, remaining);
        }
        return true;
    }

    void release(std::uint64_t offset, std::uint64_t bytes) {
        auto next = blocks.lower_bound(offset);
        if (next != blocks.end() && offset + bytes == next->first) {
            bytes += next->second;
            blocks.erase(next);
        }
        auto successor = blocks.upper_bound(offset);
        if (successor != blocks.begin()) {
            auto previous = successor;
            --previous;
            if (previous->first + previous->second == offset) {
                offset = previous->first;
                bytes += previous->second;
                blocks.erase(previous);
            }
        }
        blocks.emplace(offset, bytes);
    }
};

[[nodiscard]] bool valid_page_identity(
    const GaussianArenaPageIdentity& identity) noexcept {
    return valid_identity(identity.content_identity) &&
        valid_identity(identity.content_hash) &&
        identity.layout_version != 0 &&
        identity.shader_version != 0;
}

} // namespace

bool GaussianArenaPageIdentity::operator<(
    const GaussianArenaPageIdentity& other) const noexcept {
    if (content_identity != other.content_identity) {
        return content_identity < other.content_identity;
    }
    if (content_hash != other.content_hash) {
        return content_hash < other.content_hash;
    }
    if (layout_version != other.layout_version) {
        return layout_version < other.layout_version;
    }
    return shader_version < other.shader_version;
}

GaussianArenaPageHandle::GaussianArenaPageHandle(
    std::uint64_t allocation_id,
    std::uint64_t generation,
    std::uint64_t byte_offset,
    std::uint64_t class_bytes,
    std::uint64_t unaligned_bytes,
    std::uint32_t size_class_index,
    GaussianArenaPageIdentity identity)
    : allocation_id_(allocation_id),
      generation_(generation),
      byte_offset_(byte_offset),
      class_bytes_(class_bytes),
      unaligned_bytes_(unaligned_bytes),
      size_class_index_(size_class_index),
      identity_(std::move(identity)) {}

std::uint64_t GaussianArenaPageHandle::allocation_id() const noexcept {
    return allocation_id_;
}

std::uint64_t GaussianArenaPageHandle::generation() const noexcept {
    return generation_;
}

std::uint64_t GaussianArenaPageHandle::byte_offset() const noexcept {
    return byte_offset_;
}

std::uint64_t GaussianArenaPageHandle::class_bytes() const noexcept {
    return class_bytes_;
}

std::uint64_t GaussianArenaPageHandle::unaligned_bytes() const noexcept {
    return unaligned_bytes_;
}

std::uint32_t GaussianArenaPageHandle::size_class_index() const noexcept {
    return size_class_index_;
}

const GaussianArenaPageIdentity& GaussianArenaPageHandle::identity()
    const noexcept {
    return identity_;
}

bool GaussianArenaAdmissionResult::accepted() const noexcept {
    return result == GaussianDeviceArenaResult::accepted &&
        static_cast<bool>(handle);
}

bool GaussianArenaGroupPreflightResult::accepted() const noexcept {
    return result == GaussianDeviceArenaResult::accepted;
}

bool GaussianArenaStagingResult::accepted() const noexcept {
    return result == GaussianDeviceArenaResult::accepted &&
        reservation.token != 0;
}

bool GaussianArenaCompletionResult::accepted() const noexcept {
    return result == GaussianDeviceArenaResult::accepted;
}

bool GaussianDeviceArenaCreation::accepted() const noexcept {
    return result == GaussianDeviceArenaResult::accepted &&
        static_cast<bool>(arena);
}

class GaussianDeviceArena::Impl final {
public:
    struct PageRecord final {
        GaussianArenaPageDefinition definition;
        std::uint64_t class_bytes = 0;
        std::uint32_t size_class_index = 0;
        std::shared_ptr<const GaussianArenaPageHandle> handle;
        GaussianArenaPageState state = GaussianArenaPageState::active;
        std::unordered_set<std::string> world_references;
        std::unordered_set<std::string> view_references;
        std::uint64_t last_gpu_submission_id = 0;
        std::uint64_t upload_count = 0;
        std::uint64_t upload_bytes = 0;
    };

    Impl(std::string device, GaussianRendererBudgetConfig config)
        : device_identity(std::move(device)), budget_config(config) {
        resident_free.blocks.emplace(0, budget_config.resident_bytes);
        staging_free.blocks.emplace(0, budget_config.staging_bytes);
    }

    [[nodiscard]] PageRecord* page_for_handle(
        const std::shared_ptr<const GaussianArenaPageHandle>& handle,
        GaussianDeviceArenaResult& error) {
        if (!handle || !valid_page_identity(handle->identity())) {
            error = GaussianDeviceArenaResult::unknown_page;
            return nullptr;
        }
        const auto iterator = pages.find(handle->identity());
        if (iterator == pages.end()) {
            error = GaussianDeviceArenaResult::unknown_page;
            return nullptr;
        }
        if (iterator->second.handle != handle ||
            iterator->second.handle->generation() != handle->generation() ||
            iterator->second.handle->allocation_id() !=
                handle->allocation_id()) {
            error = GaussianDeviceArenaResult::generation_mismatch;
            return nullptr;
        }
        error = GaussianDeviceArenaResult::accepted;
        return &iterator->second;
    }

    void note_resident_topology_change() noexcept {
        const std::uint32_t ratio = fragmentation_ratio_scaled(
            resident_free.total_bytes(),
            resident_free.largest_block());
        const bool breached =
            ratio > budget_config.external_fragmentation_ratio_limit_scaled;
        if (breached && !fragmentation_breach_active) {
            ++fragmentation_threshold_breach_count;
        }
        fragmentation_breach_active = breached;
    }

    std::string device_identity;
    GaussianRendererBudgetConfig budget_config;
    std::map<GaussianArenaPageIdentity, PageRecord> pages;
    FreeBlockList resident_free;
    FreeBlockList staging_free;
    std::map<std::uint64_t, std::pair<std::uint64_t, std::uint64_t>>
        staging_reservations;
    std::uint64_t next_allocation_id = 1;
    std::uint64_t next_generation = 1;
    std::uint64_t next_staging_token = 1;
    std::uint64_t active_bytes = 0;
    std::uint64_t quarantined_bytes = 0;
    std::uint64_t allocation_count = 0;
    std::uint64_t retired_page_count = 0;
    std::uint64_t upload_count = 0;
    std::uint64_t upload_bytes = 0;
    std::uint64_t budget_rejection_count = 0;
    std::uint64_t fragmented_rejection_count = 0;
    std::uint64_t completion_watermark = 0;
    std::uint64_t fragmentation_threshold_breach_count = 0;
    bool fragmentation_breach_active = false;
    std::uint64_t staging_committed_bytes = 0;
    std::uint64_t staging_peak_bytes = 0;
    std::uint64_t staging_allocation_count = 0;
    std::uint64_t staging_budget_rejection_count = 0;
    std::uint64_t staging_fragmented_rejection_count = 0;
};

GaussianDeviceArena::GaussianDeviceArena(std::unique_ptr<Impl> impl) noexcept
    : impl_(std::move(impl)) {}

GaussianDeviceArena::~GaussianDeviceArena() = default;

std::string_view GaussianDeviceArena::device_identity() const noexcept {
    return impl_->device_identity;
}

const GaussianRendererBudgetConfig& GaussianDeviceArena::budget()
    const noexcept {
    return impl_->budget_config;
}

GaussianArenaAdmissionResult GaussianDeviceArena::admit_page(
    const GaussianArenaPageDefinition& definition) {
    GaussianArenaAdmissionResult outcome;
    if (!valid_page_identity(definition.identity)) {
        outcome.result = GaussianDeviceArenaResult::invalid_identity;
        return outcome;
    }
    if (definition.unaligned_bytes == 0) {
        outcome.result = GaussianDeviceArenaResult::invalid_page_definition;
        return outcome;
    }

    const GaussianRendererBudgetConfig& config = impl_->budget_config;
    std::uint64_t aligned_bytes = 0;
    if (!align_up_checked(
            definition.unaligned_bytes,
            config.allocation_alignment_bytes,
            aligned_bytes)) {
        outcome.result = GaussianDeviceArenaResult::arithmetic_overflow;
        return outcome;
    }
    if (aligned_bytes > config.maximum_page_bytes) {
        outcome.result = GaussianDeviceArenaResult::page_exceeds_maximum;
        return outcome;
    }

    std::uint64_t class_bytes = 0;
    std::uint32_t class_index = 0;
    bool class_found = false;
    for (std::uint32_t index = 0; index < config.page_size_class_count;
         ++index) {
        if (config.page_size_classes_bytes[index] >= aligned_bytes) {
            class_bytes = config.page_size_classes_bytes[index];
            class_index = index;
            class_found = true;
            break;
        }
    }
    if (!class_found) {
        outcome.result = GaussianDeviceArenaResult::page_exceeds_maximum;
        return outcome;
    }

    if (impl_->pages.find(definition.identity) != impl_->pages.end()) {
        outcome.result = GaussianDeviceArenaResult::duplicate_conflict;
        return outcome;
    }

    // Every rejection below is pre-allocation and leaves the arena untouched.
    if (class_bytes > impl_->resident_free.total_bytes()) {
        ++impl_->budget_rejection_count;
        outcome.result = GaussianDeviceArenaResult::budget_exceeded;
        return outcome;
    }

    std::uint64_t offset = 0;
    if (!impl_->resident_free.allocate(class_bytes, offset)) {
        ++impl_->fragmented_rejection_count;
        outcome.result = GaussianDeviceArenaResult::arena_fragmented;
        return outcome;
    }

    Impl::PageRecord record;
    record.definition = definition;
    record.class_bytes = class_bytes;
    record.size_class_index = class_index;
    record.handle = std::make_shared<const GaussianArenaPageHandle>(
        impl_->next_allocation_id,
        impl_->next_generation,
        offset,
        class_bytes,
        definition.unaligned_bytes,
        class_index,
        definition.identity);
    ++impl_->next_allocation_id;
    ++impl_->next_generation;
    ++impl_->allocation_count;
    // A page's only attribute upload is its admission; instance references,
    // retirement and re-admission of other pages never re-upload it.
    record.upload_count = 1;
    record.upload_bytes = definition.unaligned_bytes;
    ++impl_->upload_count;
    impl_->upload_bytes += definition.unaligned_bytes;
    impl_->active_bytes += class_bytes;
    outcome.handle = record.handle;
    impl_->pages.emplace(definition.identity, std::move(record));
    impl_->note_resident_topology_change();
    outcome.result = GaussianDeviceArenaResult::accepted;
    return outcome;
}

GaussianArenaGroupPreflightResult GaussianDeviceArena::preflight_pages(
    const std::vector<GaussianArenaPageDefinition>& definitions) {
    GaussianArenaGroupPreflightResult outcome;
    outcome.requested_page_count = definitions.size();
    if (definitions.empty()) {
        outcome.result =
            GaussianDeviceArenaResult::invalid_page_definition;
        return outcome;
    }

    const GaussianRendererBudgetConfig& config = impl_->budget_config;
    // The selected/resident set and the upload queue have different
    // cardinalities. `maximum_pending_uploads` bounds concurrent staging
    // work; it must not cap a Cesium-selected group that is admitted through
    // that queue progressively. Bound preflight by the arena's physical
    // capacity instead. This is deterministic, budget-derived, and prevents
    // an impossible group from consuming work proportional to attacker input.
    const std::uint64_t maximum_resident_page_count =
        config.resident_bytes / config.page_size_classes_bytes[0];
    if (definitions.size() > maximum_resident_page_count) {
        ++impl_->budget_rejection_count;
        outcome.result = GaussianDeviceArenaResult::budget_exceeded;
        return outcome;
    }

    FreeBlockList simulated_free = impl_->resident_free;
    std::map<GaussianArenaPageIdentity, bool> group_identities;
    for (const GaussianArenaPageDefinition& definition : definitions) {
        if (!valid_page_identity(definition.identity)) {
            outcome.result = GaussianDeviceArenaResult::invalid_identity;
            return outcome;
        }
        if (definition.unaligned_bytes == 0) {
            outcome.result =
                GaussianDeviceArenaResult::invalid_page_definition;
            return outcome;
        }
        if (!group_identities.emplace(definition.identity, true).second) {
            outcome.result = GaussianDeviceArenaResult::duplicate_conflict;
            return outcome;
        }
        if (impl_->pages.contains(definition.identity)) {
            // Already resident immutable pages are retained steady state and
            // consume no incoming group reservation.
            continue;
        }

        std::uint64_t aligned_bytes = 0;
        if (!align_up_checked(
                definition.unaligned_bytes,
                config.allocation_alignment_bytes,
                aligned_bytes)) {
            outcome.result =
                GaussianDeviceArenaResult::arithmetic_overflow;
            return outcome;
        }
        if (aligned_bytes > config.maximum_page_bytes) {
            outcome.result =
                GaussianDeviceArenaResult::page_exceeds_maximum;
            return outcome;
        }
        std::uint64_t class_bytes = 0;
        for (std::uint32_t index = 0;
             index < config.page_size_class_count;
             ++index) {
            if (config.page_size_classes_bytes[index] >= aligned_bytes) {
                class_bytes = config.page_size_classes_bytes[index];
                break;
            }
        }
        if (class_bytes == 0) {
            outcome.result =
                GaussianDeviceArenaResult::page_exceeds_maximum;
            return outcome;
        }
        if (class_bytes > simulated_free.total_bytes()) {
            ++impl_->budget_rejection_count;
            outcome.result =
                GaussianDeviceArenaResult::budget_exceeded;
            return outcome;
        }
        std::uint64_t simulated_offset = 0;
        if (!simulated_free.allocate(class_bytes, simulated_offset)) {
            ++impl_->fragmented_rejection_count;
            outcome.result =
                GaussianDeviceArenaResult::arena_fragmented;
            return outcome;
        }
        std::uint64_t next_incoming_bytes = 0;
        if (!checked_add(
                outcome.incoming_class_bytes,
                class_bytes,
                next_incoming_bytes)) {
            outcome.result =
                GaussianDeviceArenaResult::arithmetic_overflow;
            return outcome;
        }
        outcome.incoming_class_bytes = next_incoming_bytes;
        ++outcome.incoming_page_count;
    }
    outcome.projected_total_free_bytes = simulated_free.total_bytes();
    outcome.projected_largest_free_block_bytes =
        simulated_free.largest_block();
    outcome.result = GaussianDeviceArenaResult::accepted;
    return outcome;
}

GaussianDeviceArenaResult GaussianDeviceArena::add_reference(
    GaussianArenaOwnerKind owner_kind,
    std::string_view owner_identity,
    const std::shared_ptr<const GaussianArenaPageHandle>& handle) {
    if (!valid_identity(owner_identity)) {
        return GaussianDeviceArenaResult::invalid_identity;
    }
    GaussianDeviceArenaResult error = GaussianDeviceArenaResult::unknown_page;
    Impl::PageRecord* page = impl_->page_for_handle(handle, error);
    if (page == nullptr) {
        return error;
    }
    if (page->state != GaussianArenaPageState::active) {
        return GaussianDeviceArenaResult::page_not_active;
    }
    auto& references = owner_kind == GaussianArenaOwnerKind::world
        ? page->world_references
        : page->view_references;
    if (!references.emplace(owner_identity).second) {
        return GaussianDeviceArenaResult::reference_owner_exists;
    }
    return GaussianDeviceArenaResult::accepted;
}

GaussianDeviceArenaResult GaussianDeviceArena::remove_reference(
    GaussianArenaOwnerKind owner_kind,
    std::string_view owner_identity,
    const std::shared_ptr<const GaussianArenaPageHandle>& handle) {
    if (!valid_identity(owner_identity)) {
        return GaussianDeviceArenaResult::invalid_identity;
    }
    GaussianDeviceArenaResult error = GaussianDeviceArenaResult::unknown_page;
    Impl::PageRecord* page = impl_->page_for_handle(handle, error);
    if (page == nullptr) {
        return error;
    }
    auto& references = owner_kind == GaussianArenaOwnerKind::world
        ? page->world_references
        : page->view_references;
    if (references.erase(std::string(owner_identity)) == 0) {
        return GaussianDeviceArenaResult::reference_owner_missing;
    }
    return GaussianDeviceArenaResult::accepted;
}

GaussianDeviceArenaResult GaussianDeviceArena::retire_page(
    const std::shared_ptr<const GaussianArenaPageHandle>& handle,
    std::uint64_t last_gpu_submission_id) {
    if (last_gpu_submission_id == 0) {
        return GaussianDeviceArenaResult::invalid_submission_id;
    }
    GaussianDeviceArenaResult error = GaussianDeviceArenaResult::unknown_page;
    Impl::PageRecord* page = impl_->page_for_handle(handle, error);
    if (page == nullptr) {
        return error;
    }
    if (page->state != GaussianArenaPageState::active) {
        return GaussianDeviceArenaResult::page_not_active;
    }
    if (!page->world_references.empty() || !page->view_references.empty()) {
        return GaussianDeviceArenaResult::reference_still_live;
    }
    // Quarantine is a capped category; retirement fails closed and the page
    // stays active until completions drain enough quarantined bytes.
    std::uint64_t projected = 0;
    if (!checked_add(
            impl_->quarantined_bytes, page->class_bytes, projected)) {
        return GaussianDeviceArenaResult::arithmetic_overflow;
    }
    if (projected > impl_->budget_config.quarantined_bytes) {
        return GaussianDeviceArenaResult::quarantine_exceeded;
    }
    page->state = GaussianArenaPageState::quarantined;
    page->last_gpu_submission_id = last_gpu_submission_id;
    impl_->active_bytes -= page->class_bytes;
    impl_->quarantined_bytes = projected;
    return GaussianDeviceArenaResult::accepted;
}

GaussianDeviceArenaResult
GaussianDeviceArena::discard_unsubmitted_page(
    const std::shared_ptr<const GaussianArenaPageHandle>& handle) {
    GaussianDeviceArenaResult error =
        GaussianDeviceArenaResult::unknown_page;
    Impl::PageRecord* page = impl_->page_for_handle(handle, error);
    if (page == nullptr) {
        return error;
    }
    if (page->state != GaussianArenaPageState::active) {
        return GaussianDeviceArenaResult::page_not_active;
    }
    if (!page->world_references.empty() ||
        !page->view_references.empty()) {
        return GaussianDeviceArenaResult::reference_still_live;
    }
    if (page->last_gpu_submission_id != 0) {
        return GaussianDeviceArenaResult::invalid_submission_id;
    }
    const GaussianArenaPageIdentity identity =
        page->handle->identity();
    impl_->resident_free.release(
        page->handle->byte_offset(), page->class_bytes);
    impl_->active_bytes -= page->class_bytes;
    ++impl_->retired_page_count;
    impl_->pages.erase(identity);
    impl_->note_resident_topology_change();
    return GaussianDeviceArenaResult::accepted;
}

GaussianArenaCompletionResult
GaussianDeviceArena::complete_retirements_up_to(
    std::uint64_t completed_submission_id) {
    GaussianArenaCompletionResult outcome;
    if (completed_submission_id == 0 ||
        completed_submission_id < impl_->completion_watermark) {
        outcome.result = GaussianDeviceArenaResult::invalid_submission_id;
        return outcome;
    }
    impl_->completion_watermark = completed_submission_id;

    bool freed_any = false;
    for (auto iterator = impl_->pages.begin();
         iterator != impl_->pages.end();) {
        Impl::PageRecord& page = iterator->second;
        if (page.state != GaussianArenaPageState::quarantined ||
            page.last_gpu_submission_id > completed_submission_id) {
            ++iterator;
            continue;
        }
        impl_->resident_free.release(
            page.handle->byte_offset(), page.class_bytes);
        impl_->quarantined_bytes -= page.class_bytes;
        outcome.freed_bytes += page.class_bytes;
        ++outcome.freed_pages;
        ++impl_->retired_page_count;
        freed_any = true;
        iterator = impl_->pages.erase(iterator);
    }
    if (freed_any) {
        impl_->note_resident_topology_change();
    }
    outcome.result = GaussianDeviceArenaResult::accepted;
    return outcome;
}

GaussianArenaStagingResult GaussianDeviceArena::allocate_staging(
    std::uint64_t unaligned_bytes) {
    GaussianArenaStagingResult outcome;
    if (unaligned_bytes == 0) {
        outcome.result = GaussianDeviceArenaResult::invalid_staging_request;
        return outcome;
    }
    std::uint64_t aligned_bytes = 0;
    if (!align_up_checked(
            unaligned_bytes,
            impl_->budget_config.allocation_alignment_bytes,
            aligned_bytes)) {
        outcome.result = GaussianDeviceArenaResult::arithmetic_overflow;
        return outcome;
    }
    if (aligned_bytes > impl_->staging_free.total_bytes()) {
        ++impl_->staging_budget_rejection_count;
        outcome.result = GaussianDeviceArenaResult::budget_exceeded;
        return outcome;
    }
    std::uint64_t offset = 0;
    if (!impl_->staging_free.allocate(aligned_bytes, offset)) {
        ++impl_->staging_fragmented_rejection_count;
        outcome.result = GaussianDeviceArenaResult::arena_fragmented;
        return outcome;
    }
    const std::uint64_t token = impl_->next_staging_token;
    ++impl_->next_staging_token;
    ++impl_->staging_allocation_count;
    impl_->staging_committed_bytes += aligned_bytes;
    impl_->staging_peak_bytes = std::max(
        impl_->staging_peak_bytes, impl_->staging_committed_bytes);
    impl_->staging_reservations.emplace(
        token, std::make_pair(offset, aligned_bytes));
    outcome.reservation.token = token;
    outcome.reservation.byte_offset = offset;
    outcome.reservation.aligned_bytes = aligned_bytes;
    outcome.result = GaussianDeviceArenaResult::accepted;
    return outcome;
}

GaussianDeviceArenaResult GaussianDeviceArena::release_staging(
    std::uint64_t token) {
    const auto iterator = impl_->staging_reservations.find(token);
    if (iterator == impl_->staging_reservations.end()) {
        return GaussianDeviceArenaResult::unknown_staging_reservation;
    }
    impl_->staging_free.release(
        iterator->second.first, iterator->second.second);
    impl_->staging_committed_bytes -= iterator->second.second;
    impl_->staging_reservations.erase(iterator);
    return GaussianDeviceArenaResult::accepted;
}

GaussianArenaPageSnapshot GaussianDeviceArena::page_snapshot(
    const GaussianArenaPageIdentity& identity) const {
    GaussianArenaPageSnapshot page;
    const auto iterator = impl_->pages.find(identity);
    if (iterator == impl_->pages.end()) {
        return page;
    }
    const Impl::PageRecord& record = iterator->second;
    page.found = true;
    page.state = record.state;
    page.handle = record.handle;
    page.unaligned_bytes = record.definition.unaligned_bytes;
    page.class_bytes = record.class_bytes;
    page.world_reference_count = record.world_references.size();
    page.view_reference_count = record.view_references.size();
    page.last_gpu_submission_id = record.last_gpu_submission_id;
    page.upload_count = record.upload_count;
    page.upload_bytes = record.upload_bytes;
    return page;
}

GaussianDeviceArenaSnapshot GaussianDeviceArena::snapshot() const noexcept {
    GaussianDeviceArenaSnapshot state;
    const GaussianRendererBudgetConfig& config = impl_->budget_config;
    state.resident_capacity_bytes = config.resident_bytes;
    state.staging_capacity_bytes = config.staging_bytes;
    state.quarantine_capacity_bytes = config.quarantined_bytes;
    state.allocation_alignment_bytes = config.allocation_alignment_bytes;
    state.size_class_count = config.page_size_class_count;

    state.active_bytes = impl_->active_bytes;
    state.quarantined_bytes = impl_->quarantined_bytes;
    for (const auto& [identity, page] : impl_->pages) {
        if (page.state == GaussianArenaPageState::active) {
            ++state.active_pages;
            state.active_pages_per_class[page.size_class_index] += 1;
            state.active_bytes_per_class[page.size_class_index] +=
                page.class_bytes;
        } else {
            ++state.quarantined_pages;
        }
        state.total_reference_count += page.world_references.size();
        state.total_reference_count += page.view_references.size();
    }

    state.total_free_bytes = impl_->resident_free.total_bytes();
    state.largest_free_block_bytes = impl_->resident_free.largest_block();
    state.free_block_count = impl_->resident_free.blocks.size();
    state.external_fragmentation_ratio_scaled = fragmentation_ratio_scaled(
        state.total_free_bytes, state.largest_free_block_bytes);
    state.external_fragmentation_ratio_limit_scaled =
        config.external_fragmentation_ratio_limit_scaled;
    state.fragmentation_threshold_breach_count =
        impl_->fragmentation_threshold_breach_count;
    state.fragmentation_threshold_breached =
        impl_->fragmentation_breach_active;

    state.allocation_count = impl_->allocation_count;
    state.retired_page_count = impl_->retired_page_count;
    state.upload_count = impl_->upload_count;
    state.upload_bytes = impl_->upload_bytes;
    state.budget_rejection_count = impl_->budget_rejection_count;
    state.fragmented_rejection_count = impl_->fragmented_rejection_count;
    state.completion_watermark = impl_->completion_watermark;

    state.staging_committed_bytes = impl_->staging_committed_bytes;
    state.staging_peak_bytes = impl_->staging_peak_bytes;
    state.staging_reservation_count = impl_->staging_reservations.size();
    state.staging_allocation_count = impl_->staging_allocation_count;
    state.staging_free_bytes = impl_->staging_free.total_bytes();
    state.staging_largest_free_block_bytes =
        impl_->staging_free.largest_block();
    state.staging_budget_rejection_count =
        impl_->staging_budget_rejection_count;
    state.staging_fragmented_rejection_count =
        impl_->staging_fragmented_rejection_count;
    return state;
}

bool GaussianDeviceArena::empty() const noexcept {
    return impl_->pages.empty() && impl_->staging_reservations.empty();
}

std::uint64_t GaussianDeviceArena::clear_all_references() noexcept {
    std::uint64_t removed = 0;
    for (auto& [identity, page] : impl_->pages) {
        removed += page.world_references.size();
        removed += page.view_references.size();
        page.world_references.clear();
        page.view_references.clear();
    }
    return removed;
}

GaussianDeviceArenaResult
GaussianDeviceArena::retire_all_pages_for_shutdown(
    std::uint64_t last_gpu_submission_id,
    std::uint64_t completion_watermark) {
    if (last_gpu_submission_id == 0 || completion_watermark == 0 ||
        last_gpu_submission_id > completion_watermark) {
        return GaussianDeviceArenaResult::invalid_submission_id;
    }
    while (true) {
        auto active = impl_->pages.end();
        for (auto iterator = impl_->pages.begin();
             iterator != impl_->pages.end();
             ++iterator) {
            if (iterator->second.state == GaussianArenaPageState::active) {
                active = iterator;
                break;
            }
        }
        if (active == impl_->pages.end()) {
            break;
        }
        const GaussianDeviceArenaResult retired =
            retire_page(active->second.handle, last_gpu_submission_id);
        if (retired == GaussianDeviceArenaResult::quarantine_exceeded) {
            const auto drained =
                complete_retirements_up_to(completion_watermark);
            if (!drained.accepted() || drained.freed_pages == 0) {
                return retired;
            }
            continue;
        }
        if (retired != GaussianDeviceArenaResult::accepted) {
            return retired;
        }
    }
    const auto drained = complete_retirements_up_to(completion_watermark);
    if (!drained.accepted()) {
        return GaussianDeviceArenaResult::invalid_submission_id;
    }
    return impl_->pages.empty()
        ? GaussianDeviceArenaResult::accepted
        : GaussianDeviceArenaResult::quarantine_exceeded;
}

GaussianDeviceArenaCreation create_gaussian_device_arena(
    std::string device_identity,
    const GaussianRendererBudgetConfig& config) {
    GaussianDeviceArenaCreation creation;
    if (!valid_identity(device_identity)) {
        creation.result = GaussianDeviceArenaResult::invalid_identity;
        return creation;
    }
    if (validate_gaussian_renderer_budget(config) !=
        GaussianRendererBudgetResult::accepted) {
        creation.result =
            GaussianDeviceArenaResult::invalid_budget_configuration;
        return creation;
    }
    creation.arena = std::unique_ptr<GaussianDeviceArena>(
        new GaussianDeviceArena(std::make_unique<GaussianDeviceArena::Impl>(
            std::move(device_identity), config)));
    creation.result = GaussianDeviceArenaResult::accepted;
    return creation;
}

std::string_view gaussian_device_arena_result_name(
    GaussianDeviceArenaResult result) noexcept {
    switch (result) {
        case GaussianDeviceArenaResult::accepted:
            return "ACCEPTED";
        case GaussianDeviceArenaResult::invalid_identity:
            return "INVALID_IDENTITY";
        case GaussianDeviceArenaResult::invalid_budget_configuration:
            return "INVALID_BUDGET_CONFIGURATION";
        case GaussianDeviceArenaResult::invalid_page_definition:
            return "INVALID_PAGE_DEFINITION";
        case GaussianDeviceArenaResult::invalid_staging_request:
            return "INVALID_STAGING_REQUEST";
        case GaussianDeviceArenaResult::invalid_submission_id:
            return "INVALID_SUBMISSION_ID";
        case GaussianDeviceArenaResult::arithmetic_overflow:
            return "ARITHMETIC_OVERFLOW";
        case GaussianDeviceArenaResult::page_exceeds_maximum:
            return "PAGE_EXCEEDS_MAXIMUM";
        case GaussianDeviceArenaResult::duplicate_conflict:
            return "DUPLICATE_CONFLICT";
        case GaussianDeviceArenaResult::unknown_page:
            return "UNKNOWN_PAGE";
        case GaussianDeviceArenaResult::unknown_staging_reservation:
            return "UNKNOWN_STAGING_RESERVATION";
        case GaussianDeviceArenaResult::generation_mismatch:
            return "GENERATION_MISMATCH";
        case GaussianDeviceArenaResult::page_not_active:
            return "PAGE_NOT_ACTIVE";
        case GaussianDeviceArenaResult::reference_owner_exists:
            return "REFERENCE_OWNER_EXISTS";
        case GaussianDeviceArenaResult::reference_owner_missing:
            return "REFERENCE_OWNER_MISSING";
        case GaussianDeviceArenaResult::reference_still_live:
            return "REFERENCE_STILL_LIVE";
        case GaussianDeviceArenaResult::budget_exceeded:
            return "BUDGET_EXCEEDED";
        case GaussianDeviceArenaResult::quarantine_exceeded:
            return "QUARANTINE_EXCEEDED";
        case GaussianDeviceArenaResult::arena_fragmented:
            return "ARENA_FRAGMENTED";
    }
    return "UNKNOWN";
}

} // namespace gdspatial::gaussian
