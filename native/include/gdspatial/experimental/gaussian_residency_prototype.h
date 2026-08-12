#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace gdspatial::experimental {

inline constexpr std::uint64_t kGaussianPrototypePageAlignmentBytes = 256;
inline constexpr std::uint64_t kGaussianPrototypeMetadataRecordBytes = 32;
inline constexpr std::size_t kGaussianPrototypeMaxIdentityBytes = 256;

enum class GaussianResidencyPrototypeError : std::uint8_t {
    accepted,
    invalid_identity,
    invalid_page_definition,
    arithmetic_overflow,
    duplicate_conflict,
    unknown_device,
    unknown_world,
    unknown_view,
    unknown_page,
    world_quota_exceeded,
    view_world_reference_missing,
    reference_still_live,
    generation_mismatch,
    page_not_active,
    page_not_pending_retirement,
    domain_not_empty,
};

enum class GaussianPrototypePageState : std::uint8_t {
    active,
    pending_retirement,
};

struct GaussianPrototypePageDefinition final {
    std::string identity;
    std::string content_hash;
    std::uint64_t unaligned_bytes = 0;
    std::uint64_t aligned_bytes = 0;
};

class GaussianPrototypePageHandle final {
public:
    GaussianPrototypePageHandle(
        std::uint64_t allocation_id,
        std::uint64_t generation,
        std::uint64_t byte_offset,
        std::uint64_t byte_length,
        std::string identity,
        std::string content_hash);

    [[nodiscard]] std::uint64_t allocation_id() const noexcept;
    [[nodiscard]] std::uint64_t generation() const noexcept;
    [[nodiscard]] std::uint64_t byte_offset() const noexcept;
    [[nodiscard]] std::uint64_t byte_length() const noexcept;
    [[nodiscard]] std::string_view identity() const noexcept;
    [[nodiscard]] std::string_view content_hash() const noexcept;

private:
    std::uint64_t allocation_id_;
    std::uint64_t generation_;
    std::uint64_t byte_offset_;
    std::uint64_t byte_length_;
    std::string identity_;
    std::string content_hash_;
};

struct GaussianPrototypeAdmissionResult final {
    GaussianResidencyPrototypeError error =
        GaussianResidencyPrototypeError::invalid_page_definition;
    std::shared_ptr<const GaussianPrototypePageHandle> handle;
    bool uploaded = false;
    std::uint64_t upload_bytes = 0;

    [[nodiscard]] bool accepted() const noexcept;
};

struct GaussianPrototypePageSnapshot final {
    bool found = false;
    GaussianPrototypePageState state =
        GaussianPrototypePageState::active;
    std::shared_ptr<const GaussianPrototypePageHandle> handle;
    std::uint64_t unaligned_bytes = 0;
    std::uint64_t aligned_bytes = 0;
    std::uint64_t world_reference_count = 0;
    std::uint64_t view_reference_count = 0;
    std::uint64_t upload_count = 0;
};

struct GaussianPrototypeWorldSnapshot final {
    bool found = false;
    std::uint64_t quota_bytes = 0;
    std::uint64_t page_references = 0;
    std::uint64_t referenced_bytes = 0;
};

struct GaussianPrototypeViewSnapshot final {
    bool found = false;
    std::string world_identity;
    std::uint64_t workspace_bytes = 0;
    std::uint64_t page_references = 0;
};

struct GaussianPrototypeDeviceSnapshot final {
    std::uint64_t worlds = 0;
    std::uint64_t views = 0;
    std::uint64_t active_pages = 0;
    std::uint64_t pending_retirement_pages = 0;
    std::uint64_t active_physical_bytes = 0;
    std::uint64_t pending_retirement_bytes = 0;
    std::uint64_t committed_device_bytes = 0;
    std::uint64_t total_view_workspace_bytes = 0;
    std::uint64_t allocation_count = 0;
    std::uint64_t upload_count = 0;
    std::uint64_t upload_bytes = 0;
    std::uint64_t metadata_update_count = 0;
    std::uint64_t metadata_update_bytes = 0;
    std::uint64_t last_metadata_payload_bytes = 0;
};

class GaussianDeviceResidencyPrototype final {
public:
    explicit GaussianDeviceResidencyPrototype(std::string device_identity);
    ~GaussianDeviceResidencyPrototype();

    GaussianDeviceResidencyPrototype(
        const GaussianDeviceResidencyPrototype&) = delete;
    GaussianDeviceResidencyPrototype& operator=(
        const GaussianDeviceResidencyPrototype&) = delete;
    GaussianDeviceResidencyPrototype(
        GaussianDeviceResidencyPrototype&&) = delete;
    GaussianDeviceResidencyPrototype& operator=(
        GaussianDeviceResidencyPrototype&&) = delete;

    [[nodiscard]] std::string_view device_identity() const noexcept;

    [[nodiscard]] GaussianResidencyPrototypeError register_world(
        std::string world_identity,
        std::uint64_t referenced_page_quota_bytes);
    [[nodiscard]] GaussianResidencyPrototypeError remove_world(
        std::string_view world_identity);
    [[nodiscard]] GaussianResidencyPrototypeError register_view(
        std::string view_identity,
        std::string world_identity,
        std::uint64_t workspace_bytes);
    [[nodiscard]] GaussianResidencyPrototypeError remove_view(
        std::string_view view_identity);

    [[nodiscard]] GaussianPrototypeAdmissionResult admit_page(
        const GaussianPrototypePageDefinition& definition);
    [[nodiscard]] GaussianResidencyPrototypeError add_world_reference(
        std::string_view world_identity,
        const std::shared_ptr<const GaussianPrototypePageHandle>& handle);
    [[nodiscard]] GaussianResidencyPrototypeError remove_world_reference(
        std::string_view world_identity,
        const std::shared_ptr<const GaussianPrototypePageHandle>& handle);
    [[nodiscard]] GaussianResidencyPrototypeError add_view_reference(
        std::string_view view_identity,
        const std::shared_ptr<const GaussianPrototypePageHandle>& handle);
    [[nodiscard]] GaussianResidencyPrototypeError remove_view_reference(
        std::string_view view_identity,
        const std::shared_ptr<const GaussianPrototypePageHandle>& handle);

    [[nodiscard]] GaussianResidencyPrototypeError
    publish_active_page_metadata(
        const std::vector<
            std::shared_ptr<const GaussianPrototypePageHandle>>& handles);

    // CPU-side Section 3 oracle only. Section 4 must replace the caller-side
    // acknowledgement with a validated RenderingDevice completion proof.
    [[nodiscard]] GaussianResidencyPrototypeError
    acknowledge_prototype_retirement(
        const std::shared_ptr<const GaussianPrototypePageHandle>& handle);

    [[nodiscard]] GaussianPrototypePageSnapshot page_snapshot(
        std::string_view page_identity) const;
    [[nodiscard]] GaussianPrototypeWorldSnapshot world_snapshot(
        std::string_view world_identity) const;
    [[nodiscard]] GaussianPrototypeViewSnapshot view_snapshot(
        std::string_view view_identity) const;
    [[nodiscard]] GaussianPrototypeDeviceSnapshot snapshot() const noexcept;
    [[nodiscard]] bool empty() const noexcept;

private:
    friend class GaussianResidencyPrototypeRegistry;
    void set_registry_active(bool active) noexcept;

    class Impl;
    std::unique_ptr<Impl> impl_;
};

struct GaussianPrototypeRegistrySnapshot final {
    std::uint64_t device_domains = 0;
};

class GaussianResidencyPrototypeRegistry final {
public:
    [[nodiscard]] std::shared_ptr<GaussianDeviceResidencyPrototype>
    acquire_device(std::string device_identity);
    [[nodiscard]] GaussianResidencyPrototypeError release_empty_device(
        std::string_view device_identity);
    [[nodiscard]] GaussianPrototypeRegistrySnapshot snapshot() const noexcept;

private:
    class Impl;
    std::shared_ptr<Impl> impl_;
};

[[nodiscard]] std::string_view gaussian_residency_prototype_error_name(
    GaussianResidencyPrototypeError error) noexcept;

} // namespace gdspatial::experimental
