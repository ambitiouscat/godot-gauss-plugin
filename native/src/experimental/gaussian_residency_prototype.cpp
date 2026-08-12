#include <gdspatial/experimental/gaussian_residency_prototype.h>

#include <algorithm>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace gdspatial::experimental {
namespace {

[[nodiscard]] bool checked_add(
    std::uint64_t left,
    std::uint64_t right,
    std::uint64_t& result) noexcept {
    if (right > std::numeric_limits<std::uint64_t>::max() - left) {
        return false;
    }
    result = left + right;
    return true;
}

[[nodiscard]] bool checked_multiply(
    std::uint64_t left,
    std::uint64_t right,
    std::uint64_t& result) noexcept {
    if (left != 0 &&
        right > std::numeric_limits<std::uint64_t>::max() / left) {
        return false;
    }
    result = left * right;
    return true;
}

[[nodiscard]] bool valid_identity(std::string_view value) noexcept {
    if (value.empty() ||
        value.size() > kGaussianPrototypeMaxIdentityBytes) {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](char character) {
        const auto byte = static_cast<unsigned char>(character);
        return byte >= 0x21U && byte <= 0x7eU;
    });
}

[[nodiscard]] bool valid_definition(
    const GaussianPrototypePageDefinition& definition) noexcept {
    if (!valid_identity(definition.identity) ||
        !valid_identity(definition.content_hash) ||
        definition.unaligned_bytes == 0 ||
        definition.aligned_bytes < definition.unaligned_bytes ||
        definition.aligned_bytes %
                kGaussianPrototypePageAlignmentBytes !=
            0) {
        return false;
    }
    std::uint64_t padded = 0;
    if (!checked_add(
            definition.unaligned_bytes,
            kGaussianPrototypePageAlignmentBytes - 1U,
            padded)) {
        return false;
    }
    const std::uint64_t expected =
        padded & ~(kGaussianPrototypePageAlignmentBytes - 1U);
    return definition.aligned_bytes == expected;
}

} // namespace

GaussianPrototypePageHandle::GaussianPrototypePageHandle(
    std::uint64_t allocation_id,
    std::uint64_t generation,
    std::uint64_t byte_offset,
    std::uint64_t byte_length,
    std::string identity,
    std::string content_hash)
    : allocation_id_(allocation_id),
      generation_(generation),
      byte_offset_(byte_offset),
      byte_length_(byte_length),
      identity_(std::move(identity)),
      content_hash_(std::move(content_hash)) {}

std::uint64_t
GaussianPrototypePageHandle::allocation_id() const noexcept {
    return allocation_id_;
}

std::uint64_t GaussianPrototypePageHandle::generation() const noexcept {
    return generation_;
}

std::uint64_t GaussianPrototypePageHandle::byte_offset() const noexcept {
    return byte_offset_;
}

std::uint64_t GaussianPrototypePageHandle::byte_length() const noexcept {
    return byte_length_;
}

std::string_view GaussianPrototypePageHandle::identity() const noexcept {
    return identity_;
}

std::string_view GaussianPrototypePageHandle::content_hash() const noexcept {
    return content_hash_;
}

bool GaussianPrototypeAdmissionResult::accepted() const noexcept {
    return error == GaussianResidencyPrototypeError::accepted &&
           static_cast<bool>(handle);
}

class GaussianDeviceResidencyPrototype::Impl final {
public:
    struct PageRecord final {
        GaussianPrototypePageDefinition definition;
        std::shared_ptr<const GaussianPrototypePageHandle> handle;
        GaussianPrototypePageState state =
            GaussianPrototypePageState::active;
        std::unordered_set<std::string> world_references;
        std::unordered_set<std::string> view_references;
        std::uint64_t upload_count = 0;
    };

    struct WorldRecord final {
        std::uint64_t quota_bytes = 0;
        std::uint64_t referenced_bytes = 0;
        std::unordered_set<std::string> page_references;
    };

    struct ViewRecord final {
        std::string world_identity;
        std::uint64_t workspace_bytes = 0;
        std::unordered_set<std::string> page_references;
    };

    explicit Impl(std::string identity)
        : device_identity(std::move(identity)) {}

    [[nodiscard]] PageRecord* page_for_handle(
        const std::shared_ptr<const GaussianPrototypePageHandle>& handle,
        GaussianResidencyPrototypeError& error) {
        if (!handle) {
            error = GaussianResidencyPrototypeError::unknown_page;
            return nullptr;
        }
        const auto iterator =
            pages.find(std::string(handle->identity()));
        if (iterator == pages.end()) {
            error = GaussianResidencyPrototypeError::unknown_page;
            return nullptr;
        }
        if (iterator->second.handle != handle ||
            iterator->second.handle->generation() !=
                handle->generation() ||
            iterator->second.handle->allocation_id() !=
                handle->allocation_id()) {
            error = GaussianResidencyPrototypeError::generation_mismatch;
            return nullptr;
        }
        error = GaussianResidencyPrototypeError::accepted;
        return &iterator->second;
    }

    void retire_if_unreferenced(PageRecord& page) {
        if (page.state == GaussianPrototypePageState::active &&
            page.world_references.empty() &&
            page.view_references.empty()) {
            page.state =
                GaussianPrototypePageState::pending_retirement;
        }
    }

    std::string device_identity;
    std::unordered_map<std::string, PageRecord> pages;
    std::unordered_map<std::string, WorldRecord> worlds;
    std::unordered_map<std::string, ViewRecord> views;
    std::uint64_t next_allocation_id = 1;
    std::uint64_t next_generation = 1;
    std::uint64_t next_byte_offset = 0;
    std::uint64_t allocation_count = 0;
    std::uint64_t upload_count = 0;
    std::uint64_t upload_bytes = 0;
    std::uint64_t metadata_update_count = 0;
    std::uint64_t metadata_update_bytes = 0;
    std::uint64_t last_metadata_payload_bytes = 0;
    bool registry_active = true;
};

GaussianDeviceResidencyPrototype::GaussianDeviceResidencyPrototype(
    std::string device_identity)
    : impl_(std::make_unique<Impl>(std::move(device_identity))) {}

GaussianDeviceResidencyPrototype::~GaussianDeviceResidencyPrototype() =
    default;

std::string_view
GaussianDeviceResidencyPrototype::device_identity() const noexcept {
    return impl_->device_identity;
}

void GaussianDeviceResidencyPrototype::set_registry_active(
    bool active) noexcept {
    impl_->registry_active = active;
}

GaussianResidencyPrototypeError
GaussianDeviceResidencyPrototype::register_world(
    std::string world_identity,
    std::uint64_t referenced_page_quota_bytes) {
    if (!impl_->registry_active) {
        return GaussianResidencyPrototypeError::unknown_device;
    }
    if (!valid_identity(world_identity) ||
        referenced_page_quota_bytes == 0) {
        return GaussianResidencyPrototypeError::invalid_identity;
    }
    const auto [iterator, inserted] = impl_->worlds.emplace(
        std::move(world_identity),
        Impl::WorldRecord{referenced_page_quota_bytes, 0, {}});
    if (!inserted &&
        iterator->second.quota_bytes != referenced_page_quota_bytes) {
        return GaussianResidencyPrototypeError::duplicate_conflict;
    }
    return GaussianResidencyPrototypeError::accepted;
}

GaussianResidencyPrototypeError
GaussianDeviceResidencyPrototype::remove_world(
    std::string_view world_identity) {
    if (!impl_->registry_active) {
        return GaussianResidencyPrototypeError::unknown_device;
    }
    const auto world =
        impl_->worlds.find(std::string(world_identity));
    if (world == impl_->worlds.end()) {
        return GaussianResidencyPrototypeError::unknown_world;
    }
    if (!world->second.page_references.empty()) {
        return GaussianResidencyPrototypeError::reference_still_live;
    }
    const bool owns_view = std::any_of(
        impl_->views.begin(),
        impl_->views.end(),
        [world_identity](const auto& item) {
            return item.second.world_identity == world_identity;
        });
    if (owns_view) {
        return GaussianResidencyPrototypeError::reference_still_live;
    }
    impl_->worlds.erase(world);
    return GaussianResidencyPrototypeError::accepted;
}

GaussianResidencyPrototypeError
GaussianDeviceResidencyPrototype::register_view(
    std::string view_identity,
    std::string world_identity,
    std::uint64_t workspace_bytes) {
    if (!impl_->registry_active) {
        return GaussianResidencyPrototypeError::unknown_device;
    }
    if (!valid_identity(view_identity) ||
        !valid_identity(world_identity) || workspace_bytes == 0) {
        return GaussianResidencyPrototypeError::invalid_identity;
    }
    if (!impl_->worlds.contains(world_identity)) {
        return GaussianResidencyPrototypeError::unknown_world;
    }
    const auto existing = impl_->views.find(view_identity);
    if (existing != impl_->views.end()) {
        return existing->second.world_identity == world_identity &&
                       existing->second.workspace_bytes == workspace_bytes
                   ? GaussianResidencyPrototypeError::accepted
                   : GaussianResidencyPrototypeError::duplicate_conflict;
    }
    impl_->views.emplace(
        std::move(view_identity),
        Impl::ViewRecord{std::move(world_identity), workspace_bytes, {}});
    return GaussianResidencyPrototypeError::accepted;
}

GaussianResidencyPrototypeError
GaussianDeviceResidencyPrototype::remove_view(
    std::string_view view_identity) {
    if (!impl_->registry_active) {
        return GaussianResidencyPrototypeError::unknown_device;
    }
    const auto view =
        impl_->views.find(std::string(view_identity));
    if (view == impl_->views.end()) {
        return GaussianResidencyPrototypeError::unknown_view;
    }
    if (!view->second.page_references.empty()) {
        return GaussianResidencyPrototypeError::reference_still_live;
    }
    impl_->views.erase(view);
    return GaussianResidencyPrototypeError::accepted;
}

GaussianPrototypeAdmissionResult
GaussianDeviceResidencyPrototype::admit_page(
    const GaussianPrototypePageDefinition& definition) {
    if (!impl_->registry_active) {
        return {
            GaussianResidencyPrototypeError::unknown_device,
            {},
            false,
            0};
    }
    if (!valid_definition(definition)) {
        return {
            GaussianResidencyPrototypeError::invalid_page_definition,
            {},
            false,
            0};
    }
    const auto existing = impl_->pages.find(definition.identity);
    if (existing != impl_->pages.end()) {
        const Impl::PageRecord& page = existing->second;
        if (page.definition.content_hash != definition.content_hash ||
            page.definition.unaligned_bytes !=
                definition.unaligned_bytes ||
            page.definition.aligned_bytes != definition.aligned_bytes) {
            return {
                GaussianResidencyPrototypeError::duplicate_conflict,
                {},
                false,
                0};
        }
        if (page.state != GaussianPrototypePageState::active) {
            return {
                GaussianResidencyPrototypeError::reference_still_live,
                {},
                false,
                0};
        }
        return {
            GaussianResidencyPrototypeError::accepted,
            page.handle,
            false,
            0};
    }

    std::uint64_t next_offset = 0;
    if (!checked_add(
            impl_->next_byte_offset,
            definition.aligned_bytes,
            next_offset)) {
        return {
            GaussianResidencyPrototypeError::arithmetic_overflow,
            {},
            false,
            0};
    }
    auto handle = std::make_shared<const GaussianPrototypePageHandle>(
        impl_->next_allocation_id++,
        impl_->next_generation++,
        impl_->next_byte_offset,
        definition.aligned_bytes,
        definition.identity,
        definition.content_hash);
    impl_->next_byte_offset = next_offset;
    Impl::PageRecord record;
    record.definition = definition;
    record.handle = handle;
    record.upload_count = 1;
    impl_->pages.emplace(definition.identity, std::move(record));
    ++impl_->allocation_count;
    ++impl_->upload_count;
    impl_->upload_bytes += definition.unaligned_bytes;
    return {
        GaussianResidencyPrototypeError::accepted,
        std::move(handle),
        true,
        definition.unaligned_bytes};
}

GaussianResidencyPrototypeError
GaussianDeviceResidencyPrototype::add_world_reference(
    std::string_view world_identity,
    const std::shared_ptr<const GaussianPrototypePageHandle>& handle) {
    if (!impl_->registry_active) {
        return GaussianResidencyPrototypeError::unknown_device;
    }
    const auto world =
        impl_->worlds.find(std::string(world_identity));
    if (world == impl_->worlds.end()) {
        return GaussianResidencyPrototypeError::unknown_world;
    }
    GaussianResidencyPrototypeError error;
    Impl::PageRecord* page = impl_->page_for_handle(handle, error);
    if (page == nullptr) {
        return error;
    }
    if (page->state != GaussianPrototypePageState::active) {
        return GaussianResidencyPrototypeError::page_not_active;
    }
    if (world->second.page_references.contains(
            page->definition.identity)) {
        return GaussianResidencyPrototypeError::accepted;
    }
    std::uint64_t referenced_bytes = 0;
    if (!checked_add(
            world->second.referenced_bytes,
            page->definition.aligned_bytes,
            referenced_bytes)) {
        return GaussianResidencyPrototypeError::arithmetic_overflow;
    }
    if (referenced_bytes > world->second.quota_bytes) {
        return GaussianResidencyPrototypeError::world_quota_exceeded;
    }
    world->second.page_references.emplace(page->definition.identity);
    world->second.referenced_bytes = referenced_bytes;
    page->world_references.emplace(std::string(world_identity));
    return GaussianResidencyPrototypeError::accepted;
}

GaussianResidencyPrototypeError
GaussianDeviceResidencyPrototype::remove_world_reference(
    std::string_view world_identity,
    const std::shared_ptr<const GaussianPrototypePageHandle>& handle) {
    if (!impl_->registry_active) {
        return GaussianResidencyPrototypeError::unknown_device;
    }
    const auto world =
        impl_->worlds.find(std::string(world_identity));
    if (world == impl_->worlds.end()) {
        return GaussianResidencyPrototypeError::unknown_world;
    }
    GaussianResidencyPrototypeError error;
    Impl::PageRecord* page = impl_->page_for_handle(handle, error);
    if (page == nullptr) {
        return error;
    }
    const bool view_still_references =
        std::any_of(
            impl_->views.begin(),
            impl_->views.end(),
            [&](const auto& item) {
                return item.second.world_identity == world_identity &&
                       item.second.page_references.contains(
                           page->definition.identity);
            });
    if (view_still_references) {
        return GaussianResidencyPrototypeError::reference_still_live;
    }
    if (world->second.page_references.erase(
            page->definition.identity) == 0) {
        return GaussianResidencyPrototypeError::unknown_page;
    }
    world->second.referenced_bytes -=
        page->definition.aligned_bytes;
    page->world_references.erase(std::string(world_identity));
    impl_->retire_if_unreferenced(*page);
    return GaussianResidencyPrototypeError::accepted;
}

GaussianResidencyPrototypeError
GaussianDeviceResidencyPrototype::add_view_reference(
    std::string_view view_identity,
    const std::shared_ptr<const GaussianPrototypePageHandle>& handle) {
    if (!impl_->registry_active) {
        return GaussianResidencyPrototypeError::unknown_device;
    }
    const auto view =
        impl_->views.find(std::string(view_identity));
    if (view == impl_->views.end()) {
        return GaussianResidencyPrototypeError::unknown_view;
    }
    GaussianResidencyPrototypeError error;
    Impl::PageRecord* page = impl_->page_for_handle(handle, error);
    if (page == nullptr) {
        return error;
    }
    if (page->state != GaussianPrototypePageState::active) {
        return GaussianResidencyPrototypeError::page_not_active;
    }
    const auto world =
        impl_->worlds.find(view->second.world_identity);
    if (world == impl_->worlds.end() ||
        !world->second.page_references.contains(
            page->definition.identity)) {
        return GaussianResidencyPrototypeError::
            view_world_reference_missing;
    }
    view->second.page_references.emplace(page->definition.identity);
    page->view_references.emplace(std::string(view_identity));
    return GaussianResidencyPrototypeError::accepted;
}

GaussianResidencyPrototypeError
GaussianDeviceResidencyPrototype::remove_view_reference(
    std::string_view view_identity,
    const std::shared_ptr<const GaussianPrototypePageHandle>& handle) {
    if (!impl_->registry_active) {
        return GaussianResidencyPrototypeError::unknown_device;
    }
    const auto view =
        impl_->views.find(std::string(view_identity));
    if (view == impl_->views.end()) {
        return GaussianResidencyPrototypeError::unknown_view;
    }
    GaussianResidencyPrototypeError error;
    Impl::PageRecord* page = impl_->page_for_handle(handle, error);
    if (page == nullptr) {
        return error;
    }
    if (view->second.page_references.erase(
            page->definition.identity) == 0) {
        return GaussianResidencyPrototypeError::unknown_page;
    }
    page->view_references.erase(std::string(view_identity));
    impl_->retire_if_unreferenced(*page);
    return GaussianResidencyPrototypeError::accepted;
}

GaussianResidencyPrototypeError
GaussianDeviceResidencyPrototype::publish_active_page_metadata(
    const std::vector<
        std::shared_ptr<const GaussianPrototypePageHandle>>& handles) {
    if (!impl_->registry_active) {
        return GaussianResidencyPrototypeError::unknown_device;
    }
    std::unordered_set<std::string> identities;
    identities.reserve(handles.size());
    for (const auto& handle : handles) {
        GaussianResidencyPrototypeError error;
        Impl::PageRecord* page =
            impl_->page_for_handle(handle, error);
        if (page == nullptr) {
            return error;
        }
        if (page->state != GaussianPrototypePageState::active ||
            !identities.emplace(page->definition.identity).second) {
            return GaussianResidencyPrototypeError::duplicate_conflict;
        }
    }
    const std::uint64_t active_pages =
        static_cast<std::uint64_t>(std::count_if(
            impl_->pages.begin(),
            impl_->pages.end(),
            [](const auto& item) {
                return item.second.state ==
                       GaussianPrototypePageState::active;
            }));
    if (identities.size() != active_pages) {
        return GaussianResidencyPrototypeError::unknown_page;
    }
    std::uint64_t bytes = 0;
    if (!checked_multiply(
            active_pages,
            kGaussianPrototypeMetadataRecordBytes,
            bytes)) {
        return GaussianResidencyPrototypeError::arithmetic_overflow;
    }
    std::uint64_t total_metadata_bytes = 0;
    if (!checked_add(
            impl_->metadata_update_bytes,
            bytes,
            total_metadata_bytes) ||
        impl_->metadata_update_count ==
            std::numeric_limits<std::uint64_t>::max()) {
        return GaussianResidencyPrototypeError::arithmetic_overflow;
    }
    ++impl_->metadata_update_count;
    impl_->metadata_update_bytes = total_metadata_bytes;
    impl_->last_metadata_payload_bytes = 0;
    return GaussianResidencyPrototypeError::accepted;
}

GaussianResidencyPrototypeError
GaussianDeviceResidencyPrototype::acknowledge_prototype_retirement(
    const std::shared_ptr<const GaussianPrototypePageHandle>& handle) {
    if (!impl_->registry_active) {
        return GaussianResidencyPrototypeError::unknown_device;
    }
    GaussianResidencyPrototypeError error;
    Impl::PageRecord* page = impl_->page_for_handle(handle, error);
    if (page == nullptr) {
        return error;
    }
    if (page->state !=
        GaussianPrototypePageState::pending_retirement) {
        return GaussianResidencyPrototypeError::
            page_not_pending_retirement;
    }
    const std::string identity = page->definition.identity;
    impl_->pages.erase(identity);
    return GaussianResidencyPrototypeError::accepted;
}

GaussianPrototypePageSnapshot
GaussianDeviceResidencyPrototype::page_snapshot(
    std::string_view page_identity) const {
    const auto page =
        impl_->pages.find(std::string(page_identity));
    if (page == impl_->pages.end()) {
        return {};
    }
    return {
        true,
        page->second.state,
        page->second.handle,
        page->second.definition.unaligned_bytes,
        page->second.definition.aligned_bytes,
        static_cast<std::uint64_t>(
            page->second.world_references.size()),
        static_cast<std::uint64_t>(
            page->second.view_references.size()),
        page->second.upload_count};
}

GaussianPrototypeWorldSnapshot
GaussianDeviceResidencyPrototype::world_snapshot(
    std::string_view world_identity) const {
    const auto world =
        impl_->worlds.find(std::string(world_identity));
    if (world == impl_->worlds.end()) {
        return {};
    }
    return {
        true,
        world->second.quota_bytes,
        static_cast<std::uint64_t>(
            world->second.page_references.size()),
        world->second.referenced_bytes};
}

GaussianPrototypeViewSnapshot
GaussianDeviceResidencyPrototype::view_snapshot(
    std::string_view view_identity) const {
    const auto view =
        impl_->views.find(std::string(view_identity));
    if (view == impl_->views.end()) {
        return {};
    }
    return {
        true,
        view->second.world_identity,
        view->second.workspace_bytes,
        static_cast<std::uint64_t>(
            view->second.page_references.size())};
}

GaussianPrototypeDeviceSnapshot
GaussianDeviceResidencyPrototype::snapshot() const noexcept {
    GaussianPrototypeDeviceSnapshot result;
    result.worlds = static_cast<std::uint64_t>(impl_->worlds.size());
    result.views = static_cast<std::uint64_t>(impl_->views.size());
    for (const auto& item : impl_->pages) {
        if (item.second.state == GaussianPrototypePageState::active) {
            ++result.active_pages;
            result.active_physical_bytes +=
                item.second.definition.aligned_bytes;
        } else {
            ++result.pending_retirement_pages;
            result.pending_retirement_bytes +=
                item.second.definition.aligned_bytes;
        }
    }
    result.committed_device_bytes =
        result.active_physical_bytes +
        result.pending_retirement_bytes;
    for (const auto& item : impl_->views) {
        result.total_view_workspace_bytes +=
            item.second.workspace_bytes;
    }
    result.allocation_count = impl_->allocation_count;
    result.upload_count = impl_->upload_count;
    result.upload_bytes = impl_->upload_bytes;
    result.metadata_update_count =
        impl_->metadata_update_count;
    result.metadata_update_bytes =
        impl_->metadata_update_bytes;
    result.last_metadata_payload_bytes =
        impl_->last_metadata_payload_bytes;
    return result;
}

bool GaussianDeviceResidencyPrototype::empty() const noexcept {
    return impl_->pages.empty() && impl_->worlds.empty() &&
           impl_->views.empty();
}

class GaussianResidencyPrototypeRegistry::Impl final {
public:
    std::unordered_map<
        std::string,
        std::shared_ptr<GaussianDeviceResidencyPrototype>>
        devices;
    std::unordered_map<
        std::string,
        std::weak_ptr<GaussianDeviceResidencyPrototype>>
        retired_devices;
};

std::shared_ptr<GaussianDeviceResidencyPrototype>
GaussianResidencyPrototypeRegistry::acquire_device(
    std::string device_identity) {
    if (!impl_) {
        impl_ = std::make_shared<Impl>();
    }
    if (!valid_identity(device_identity)) {
        return {};
    }
    const auto existing = impl_->devices.find(device_identity);
    if (existing != impl_->devices.end()) {
        return existing->second;
    }
    const auto retired = impl_->retired_devices.find(device_identity);
    if (retired != impl_->retired_devices.end()) {
        if (auto arena = retired->second.lock()) {
            arena->set_registry_active(true);
            impl_->devices.emplace(device_identity, arena);
            impl_->retired_devices.erase(retired);
            return arena;
        }
        impl_->retired_devices.erase(retired);
    }
    auto arena =
        std::make_shared<GaussianDeviceResidencyPrototype>(
            device_identity);
    impl_->devices.emplace(std::move(device_identity), arena);
    return arena;
}

GaussianResidencyPrototypeError
GaussianResidencyPrototypeRegistry::release_empty_device(
    std::string_view device_identity) {
    if (!impl_) {
        return GaussianResidencyPrototypeError::unknown_device;
    }
    const auto device =
        impl_->devices.find(std::string(device_identity));
    if (device == impl_->devices.end()) {
        return GaussianResidencyPrototypeError::unknown_device;
    }
    if (!device->second->empty()) {
        return GaussianResidencyPrototypeError::domain_not_empty;
    }
    device->second->set_registry_active(false);
    impl_->retired_devices[std::string(device_identity)] =
        device->second;
    impl_->devices.erase(device);
    return GaussianResidencyPrototypeError::accepted;
}

GaussianPrototypeRegistrySnapshot
GaussianResidencyPrototypeRegistry::snapshot() const noexcept {
    return {
        impl_ ? static_cast<std::uint64_t>(impl_->devices.size()) : 0};
}

std::string_view gaussian_residency_prototype_error_name(
    GaussianResidencyPrototypeError error) noexcept {
    switch (error) {
    case GaussianResidencyPrototypeError::accepted:
        return "accepted";
    case GaussianResidencyPrototypeError::invalid_identity:
        return "invalid_identity";
    case GaussianResidencyPrototypeError::invalid_page_definition:
        return "invalid_page_definition";
    case GaussianResidencyPrototypeError::arithmetic_overflow:
        return "arithmetic_overflow";
    case GaussianResidencyPrototypeError::duplicate_conflict:
        return "duplicate_conflict";
    case GaussianResidencyPrototypeError::unknown_device:
        return "unknown_device";
    case GaussianResidencyPrototypeError::unknown_world:
        return "unknown_world";
    case GaussianResidencyPrototypeError::unknown_view:
        return "unknown_view";
    case GaussianResidencyPrototypeError::unknown_page:
        return "unknown_page";
    case GaussianResidencyPrototypeError::world_quota_exceeded:
        return "world_quota_exceeded";
    case GaussianResidencyPrototypeError::view_world_reference_missing:
        return "view_world_reference_missing";
    case GaussianResidencyPrototypeError::reference_still_live:
        return "reference_still_live";
    case GaussianResidencyPrototypeError::generation_mismatch:
        return "generation_mismatch";
    case GaussianResidencyPrototypeError::page_not_active:
        return "page_not_active";
    case GaussianResidencyPrototypeError::page_not_pending_retirement:
        return "page_not_pending_retirement";
    case GaussianResidencyPrototypeError::domain_not_empty:
        return "domain_not_empty";
    }
    return "unknown";
}

} // namespace gdspatial::experimental
