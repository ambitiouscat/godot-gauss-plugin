#include <gdspatial/core/bootstrap_lifecycle.h>
#include <gdspatial/core/cesium_process_owner.h>

#include <array>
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
            std::cerr << "[gdspatial-lifecycle] FAIL (" << failures_ << "/" << checks_
                      << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-lifecycle] PASS (" << checks_
                  << " checks; ordered drain and restart-only owner)\n";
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
    BootstrapLifecycle lifecycle;

    check.expect(
        lifecycle.begin_initialization() == InitializationResult::initialized,
        "first initialization begins");
    check.expect(lifecycle.register_core(), "Core registers first");
    check.expect(lifecycle.register_process_services(), "process services register second");
    check.expect(lifecycle.register_feature_adapters(), "feature adapters register third");
    check.expect(lifecycle.register_shell_types(), "shell types register fourth");
    check.expect(lifecycle.finish_initialization(), "initialization reaches running");
    check.expect(
        lifecycle.begin_initialization() == InitializationResult::already_initialized,
        "repeated initialization is idempotent");

    const std::array<WorkLane, 4> lanes{
        WorkLane::worker,
        WorkLane::main,
        WorkLane::render,
        WorkLane::rendering_device_resource,
    };
    std::array<WorkTicket, 4> tickets{};
    for (std::size_t index = 0; index < lanes.size(); ++index) {
        const std::optional<WorkTicket> ticket = lifecycle.try_begin_work(lanes[index]);
        check.expect(ticket.has_value(), "running lifecycle admits lane work");
        if (ticket) {
            tickets[index] = *ticket;
            check.expect(lifecycle.accepts_callback(*ticket), "current callback is admitted");
        }
    }

    check.expect(
        lifecycle.request_stop(StopReason::plugin_disable) ==
            StopDisposition::restart_required,
        "plugin disable requires restart");
    check.expect(
        lifecycle.request_stop(StopReason::hot_reload) == StopDisposition::restart_required,
        "hot reload requires restart");
    check.expect(
        lifecycle.request_stop(StopReason::extension_unload) ==
            StopDisposition::restart_required,
        "extension unload requires restart");
    check.expect(lifecycle.snapshot().accepting_work, "rejected unload leaves owner resident");

    check.expect(
        lifecycle.request_stop(StopReason::process_exit) == StopDisposition::drain_started,
        "process exit closes admission and starts drain");
    check.expect(
        !lifecycle.try_begin_work(WorkLane::worker).has_value(),
        "draining lifecycle rejects new work");
    check.expect(!lifecycle.accepts_callback(tickets[0]), "draining rejects callbacks");
    check.expect(!lifecycle.finalize_process_exit(), "live work blocks finalization");
    check.expect(!lifecycle.advance_shutdown_barrier(), "worker ticket blocks worker barrier");
    check.expect(lifecycle.complete_work(tickets[0]), "worker work drains first");
    check.expect(lifecycle.advance_shutdown_barrier(), "worker barrier advances to main");
    check.expect(!lifecycle.advance_shutdown_barrier(), "main ticket blocks main barrier");
    check.expect(lifecycle.complete_work(tickets[1]), "main queue drains second");
    check.expect(lifecycle.advance_shutdown_barrier(), "main barrier advances to render");
    check.expect(!lifecycle.advance_shutdown_barrier(), "render ticket blocks render barrier");
    check.expect(lifecycle.complete_work(tickets[2]), "render queue drains third");
    check.expect(lifecycle.advance_shutdown_barrier(), "render barrier advances to RID retirement");
    check.expect(!lifecycle.advance_shutdown_barrier(), "live RID blocks retirement barrier");
    check.expect(lifecycle.complete_work(tickets[3]), "RenderingDevice resource retires fourth");
    check.expect(lifecycle.advance_shutdown_barrier(), "RID barrier advances to feature destruction");
    check.expect(lifecycle.advance_shutdown_barrier(), "features destroy before process services");
    check.expect(
        lifecycle.snapshot().shutdown_barrier == ShutdownBarrier::process_services_release,
        "process services are the final external owner barrier");
    check.expect(lifecycle.finalize_process_exit(), "zero-owner drain permits finalization");
    check.expect(
        lifecycle.snapshot().stage == BootstrapStage::terminated,
        "lifecycle terminates after reverse drain");
    check.expect(!lifecycle.complete_work(tickets[0]), "late completion cannot re-enter");

    BootstrapLifecycle invalid_order;
    check.expect(
        invalid_order.begin_initialization() == InitializationResult::initialized,
        "invalid-order fixture begins");
    check.expect(!invalid_order.register_process_services(), "out-of-order registration fails");
    check.expect(
        invalid_order.snapshot().stage == BootstrapStage::failed,
        "out-of-order registration is deterministic");

    CesiumProcessOwner process_owner;
    check.expect(
        process_owner.ensure_owner("gdspatial.cesium.registry.v1") ==
            ProcessOwnerResult::registered,
        "one Cesium registry owner installs");
    check.expect(
        process_owner.ensure_owner("gdspatial.cesium.registry.v1") ==
            ProcessOwnerResult::already_registered,
        "same Cesium registry owner is idempotent");
    check.expect(
        process_owner.ensure_owner("gdspatial.cesium.registry.other") ==
            ProcessOwnerResult::conflict,
        "second Cesium registry owner conflicts");
    check.expect(
        process_owner.request_unregister() == ProcessOwnerResult::restart_required,
        "unsafe unregister is refused");
    check.expect(process_owner.snapshot().registered, "owner remains resident after refusal");
    check.expect(process_owner.release_at_process_exit(), "owner releases only at process exit");
    check.expect(
        process_owner.ensure_owner("gdspatial.cesium.registry.v1") ==
            ProcessOwnerResult::process_exited,
        "owner cannot be resurrected after process exit");

    return check.finish();
}
