#include <gdspatial/core/spatial_ownership_registry.h>

#include <cstdlib>
#include <iostream>
#include <string_view>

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
            std::cerr << "[gdspatial-ownership] FAIL (" << failures_ << "/" << checks_
                      << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-ownership] PASS (" << checks_
                  << " checks; explicit views and reverse owner teardown)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

} // namespace

int main() {
    using namespace gdspatial;

    CheckContext check;
    const SpatialOwnershipContractIdentity& identity = spatial_ownership_contract_identity();
    check.expect(
        identity.id == "gdspatial.spatial_core.ownership.internal.v1",
        "ownership identity is manifest-derived");
    check.expect(identity.process_owner_id == 1U, "one process owner is reserved");

    SpatialOwnershipRegistry registry;
    SpatialOwnershipSnapshot snapshot = registry.snapshot();
    check.expect(snapshot.process_alive, "process owner starts alive");
    check.expect(snapshot.accepting_registrations, "registration starts open");
    check.expect(snapshot.views == 0, "no implicit default view is synthesized");

    check.expect(
        registry.register_world(20, 10) == SpatialOwnershipResult::missing_parent,
        "world cannot precede its device domain");
    check.expect(
        registry.register_rendering_device(0) == SpatialOwnershipResult::invalid_id,
        "zero owner identity is rejected");
    check.expect(
        registry.register_rendering_device(1) == SpatialOwnershipResult::invalid_id,
        "process identity cannot be reused");
    check.expect(
        registry.register_rendering_device(10) == SpatialOwnershipResult::registered,
        "device domain registers under process");
    check.expect(
        registry.register_rendering_device(10) == SpatialOwnershipResult::already_registered,
        "identical device registration is idempotent");
    check.expect(
        registry.register_world(20, 10) == SpatialOwnershipResult::registered,
        "first world registers under device");
    check.expect(
        registry.register_world(21, 10) == SpatialOwnershipResult::registered,
        "second world shares one device domain");
    check.expect(
        registry.register_tileset(30, 20) == SpatialOwnershipResult::registered,
        "tileset registers under its world");
    check.expect(
        registry.register_tileset(31, 21) == SpatialOwnershipResult::registered,
        "second world owns an independent tileset");
    check.expect(
        registry.register_view(40, 20) == SpatialOwnershipResult::registered,
        "first explicit view registers");
    check.expect(
        registry.register_view(41, 20) == SpatialOwnershipResult::registered,
        "second explicit view registers without replacing the first");
    check.expect(
        registry.register_view(42, 21) == SpatialOwnershipResult::registered,
        "second world registers its own view");
    check.expect(
        registry.register_view(43, 10) == SpatialOwnershipResult::parent_kind_mismatch,
        "view cannot attach directly to a device");
    check.expect(
        registry.register_tileset(40, 20) == SpatialOwnershipResult::identity_conflict,
        "one identity cannot name both a view and tileset");
    check.expect(
        registry.register_rendering_device(11) == SpatialOwnershipResult::registered,
        "second device domain registers independently");
    check.expect(
        registry.register_world(20, 11) == SpatialOwnershipResult::identity_conflict,
        "world identity cannot silently change device parent");

    snapshot = registry.snapshot();
    check.expect(snapshot.rendering_devices == 2, "two device domains are counted");
    check.expect(snapshot.worlds == 2, "two worlds are counted");
    check.expect(snapshot.tilesets == 2, "two tilesets are counted");
    check.expect(snapshot.views == 3, "three explicit views are counted separately");
    check.expect(
        registry.remove(10) == SpatialOwnershipResult::live_children,
        "device cannot leave while worlds are live");
    check.expect(
        registry.remove(20) == SpatialOwnershipResult::live_children,
        "world cannot leave while tileset or views are live");
    check.expect(
        registry.release_process() == SpatialOwnershipResult::process_not_empty,
        "process cannot release before descendants");

    registry.begin_shutdown();
    snapshot = registry.snapshot();
    check.expect(!snapshot.accepting_registrations, "shutdown closes owner admission");
    check.expect(
        registry.register_view(44, 20) == SpatialOwnershipResult::admission_closed,
        "closed admission rejects late views");

    check.expect(registry.remove(40) == SpatialOwnershipResult::removed, "first view removes");
    check.expect(registry.remove(41) == SpatialOwnershipResult::removed, "second view removes");
    check.expect(registry.remove(30) == SpatialOwnershipResult::removed, "first tileset removes");
    check.expect(registry.remove(20) == SpatialOwnershipResult::removed, "first world removes");
    check.expect(registry.remove(42) == SpatialOwnershipResult::removed, "third view removes");
    check.expect(registry.remove(31) == SpatialOwnershipResult::removed, "second tileset removes");
    check.expect(registry.remove(21) == SpatialOwnershipResult::removed, "second world removes");
    check.expect(registry.remove(10) == SpatialOwnershipResult::removed, "shared device removes");
    check.expect(registry.remove(11) == SpatialOwnershipResult::removed, "empty device removes");
    check.expect(
        registry.remove(999) == SpatialOwnershipResult::not_found,
        "unknown owner removal is deterministic");
    check.expect(
        registry.release_process() == SpatialOwnershipResult::removed,
        "empty process owner releases last");

    snapshot = registry.snapshot();
    check.expect(!snapshot.process_alive, "process owner is gone after reverse teardown");
    check.expect(snapshot.rendering_devices == 0, "device count returns to zero");
    check.expect(snapshot.worlds == 0, "world count returns to zero");
    check.expect(snapshot.tilesets == 0, "tileset count returns to zero");
    check.expect(snapshot.views == 0, "view count returns to zero");
    check.expect(
        registry.release_process() == SpatialOwnershipResult::process_released,
        "process release is idempotently reported");

    return check.finish();
}
