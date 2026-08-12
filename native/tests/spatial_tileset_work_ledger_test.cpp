#include <gdspatial/core/spatial_ownership_registry.h>
#include <gdspatial/core/spatial_tileset_work_ledger.h>

#include <array>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>
#include <thread>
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
            std::cerr << "[gdspatial-work-drain] FAIL (" << failures_ << "/"
                      << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-work-drain] PASS (" << checks_
                  << " checks; concurrent callbacks and 100-cycle reverse drain)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

gdspatial::SpatialContentOwnerTag make_tag(
    gdspatial::SpatialTilesetOwnerId owner,
    gdspatial::SpatialGeneration generation,
    gdspatial::SpatialContentId content_id) {
    return gdspatial::SpatialContentOwnerTag{
        owner,
        7001,
        content_id,
        generation,
        1,
    };
}

bool drain_all(gdspatial::SpatialTilesetWorkLedger& ledger) {
    using gdspatial::SpatialTilesetWorkResult;
    return ledger.advance_shutdown_barrier() ==
               SpatialTilesetWorkResult::drain_advanced &&
           ledger.advance_shutdown_barrier() ==
               SpatialTilesetWorkResult::drain_advanced &&
           ledger.advance_shutdown_barrier() ==
               SpatialTilesetWorkResult::drain_advanced &&
           ledger.advance_shutdown_barrier() ==
               SpatialTilesetWorkResult::drained;
}

} // namespace

int main() {
    using namespace gdspatial;

    CheckContext check;
    const SpatialTilesetWorkLedgerIdentity& identity =
        spatial_tileset_work_ledger_identity();
    check.expect(
        identity.id == "gdspatial.spatial_core.tileset_work_ledger.internal.v1",
        "work ledger identity is manifest-derived");
    check.expect(!identity.owns_threads, "work ledger does not own worker threads");
    check.expect(!identity.owns_payload_state, "work ledger does not own payload state");

    SpatialTilesetWorkLedger invalid_owner(0);
    check.expect(
        invalid_owner.configure_generation(1) ==
            SpatialTilesetWorkResult::invalid_owner,
        "zero tileset owner is rejected");

    SpatialTilesetWorkLedger ledger(3001);
    check.expect(
        ledger.configure_generation(0) ==
            SpatialTilesetWorkResult::invalid_generation,
        "zero generation is rejected");
    check.expect(
        ledger.configure_generation(1) == SpatialTilesetWorkResult::configured,
        "first generation configures explicitly");
    check.expect(
        ledger.configure_generation(1) ==
            SpatialTilesetWorkResult::already_configured,
        "same active generation is idempotent");

    const SpatialContentOwnerTag wrong_owner = make_tag(3002, 1, 10);
    check.expect(
        ledger.admit_worker(wrong_owner).result ==
            SpatialTilesetWorkResult::invalid_owner,
        "foreign tileset owner cannot admit work");
    const SpatialContentOwnerTag stale = make_tag(3001, 2, 11);
    check.expect(
        ledger.admit_worker(stale).result ==
            SpatialTilesetWorkResult::invalid_generation,
        "foreign generation cannot admit work");

    const SpatialContentOwnerTag cancelled_tag = make_tag(3001, 1, 20);
    SpatialTilesetWorkTransition cancelled = ledger.admit_worker(cancelled_tag);
    check.expect(
        cancelled.result == SpatialTilesetWorkResult::admitted,
        "worker ownership is admitted");
    check.expect(cancelled.ticket.valid(), "admitted ticket is complete and valid");
    check.expect(
        ledger.admit_worker(cancelled_tag).result ==
            SpatialTilesetWorkResult::duplicate_content,
        "duplicate active content is rejected");
    check.expect(
        ledger.accepts_publication(cancelled.ticket),
        "current worker ticket may publish");

    const SpatialTilesetWorkTicket original_worker_ticket = cancelled.ticket;
    cancelled = ledger.advance(cancelled.ticket, WorkLane::main);
    check.expect(
        cancelled.result == SpatialTilesetWorkResult::advanced &&
            cancelled.ticket.lane == WorkLane::main,
        "worker ownership advances to main");
    check.expect(
        !ledger.owns_ticket(original_worker_ticket),
        "old-lane callback token becomes stale after advancement");
    check.expect(
        ledger.complete(original_worker_ticket) ==
            SpatialTilesetWorkResult::ticket_mismatch,
        "stale lane token cannot retire current work");
    check.expect(
        ledger.cancel_content(cancelled_tag) ==
            SpatialTilesetWorkResult::cancelled,
        "logical cancellation suppresses publication");
    check.expect(
        ledger.cancel_content(cancelled_tag) ==
            SpatialTilesetWorkResult::already_cancelled,
        "repeated logical cancellation is idempotent");
    check.expect(
        !ledger.accepts_publication(cancelled.ticket),
        "cancelled main callback cannot publish");
    SpatialTilesetWorkTransition cancelled_render =
        ledger.advance(cancelled.ticket, WorkLane::render);
    check.expect(
        cancelled_render.result == SpatialTilesetWorkResult::advanced &&
            !cancelled_render.publication_allowed,
        "cancelled work may reach render cleanup without publication");
    check.expect(
        ledger.advance(
                  cancelled_render.ticket,
                  WorkLane::rendering_device_resource)
                .result == SpatialTilesetWorkResult::invalid_transition,
        "cancelled work cannot allocate a new RenderingDevice resource");
    check.expect(
        ledger.complete(cancelled_render.ticket) ==
            SpatialTilesetWorkResult::cancelled,
        "cancelled render cleanup retires without publication");

    const SpatialContentOwnerTag resident_tag = make_tag(3001, 1, 21);
    SpatialTilesetWorkTransition resident = ledger.admit_worker(resident_tag);
    resident = ledger.advance(resident.ticket, WorkLane::main);
    resident = ledger.advance(resident.ticket, WorkLane::render);
    resident = ledger.advance(
        resident.ticket,
        WorkLane::rendering_device_resource);
    check.expect(
        resident.result == SpatialTilesetWorkResult::advanced &&
            resident.ticket.lane == WorkLane::rendering_device_resource &&
            resident.publication_allowed,
        "current upload becomes feature-owned device resource work");
    check.expect(
        ledger.complete(resident.ticket) == SpatialTilesetWorkResult::completed,
        "feature retirement acknowledges the device resource");
    check.expect(
        ledger.configure_generation(2) == SpatialTilesetWorkResult::invalid_state,
        "an accepting generation cannot be replaced without shutdown");

    std::array<SpatialTilesetWorkTransition, 4> pending{
        ledger.admit_worker(make_tag(3001, 1, 30)),
        ledger.admit_worker(make_tag(3001, 1, 31)),
        ledger.admit_worker(make_tag(3001, 1, 32)),
        ledger.admit_worker(make_tag(3001, 1, 33)),
    };
    pending[1] = ledger.advance(pending[1].ticket, WorkLane::main);
    pending[2] = ledger.advance(pending[2].ticket, WorkLane::main);
    pending[2] = ledger.advance(pending[2].ticket, WorkLane::render);
    pending[3] = ledger.advance(pending[3].ticket, WorkLane::main);
    pending[3] = ledger.advance(pending[3].ticket, WorkLane::render);
    pending[3] = ledger.advance(
        pending[3].ticket,
        WorkLane::rendering_device_resource);
    check.expect(
        ledger.begin_shutdown(1) == SpatialTilesetWorkResult::shutdown_started,
        "shutdown closes admission and invalidates publication");
    check.expect(
        ledger.begin_shutdown(1) == SpatialTilesetWorkResult::already_stopping,
        "repeated shutdown is reported without resetting barriers");
    check.expect(
        ledger.admit_worker(make_tag(3001, 1, 34)).result ==
            SpatialTilesetWorkResult::admission_closed,
        "shutdown rejects new worker admission");
    check.expect(
        ledger.advance_shutdown_barrier() ==
            SpatialTilesetWorkResult::drain_pending,
        "worker barrier waits for worker ownership");
    check.expect(
        ledger.complete(pending[0].ticket) == SpatialTilesetWorkResult::cancelled,
        "worker cleanup is suppressed after invalidation");
    check.expect(
        ledger.advance_shutdown_barrier() ==
            SpatialTilesetWorkResult::drain_advanced,
        "worker barrier advances after worker ownership reaches zero");
    check.expect(
        ledger.advance_shutdown_barrier() ==
            SpatialTilesetWorkResult::drain_pending,
        "main barrier waits for main ownership");
    check.expect(
        ledger.complete(pending[1].ticket) == SpatialTilesetWorkResult::cancelled,
        "main cleanup is suppressed after invalidation");
    check.expect(
        ledger.advance_shutdown_barrier() ==
            SpatialTilesetWorkResult::drain_advanced,
        "main barrier advances after main ownership reaches zero");
    check.expect(
        ledger.advance_shutdown_barrier() ==
            SpatialTilesetWorkResult::drain_pending,
        "render barrier waits for render ownership");
    check.expect(
        ledger.complete(pending[2].ticket) == SpatialTilesetWorkResult::cancelled,
        "render cleanup is suppressed after invalidation");
    check.expect(
        ledger.advance_shutdown_barrier() ==
            SpatialTilesetWorkResult::drain_advanced,
        "render barrier advances after render ownership reaches zero");
    check.expect(
        ledger.advance_shutdown_barrier() ==
            SpatialTilesetWorkResult::drain_pending,
        "device-resource barrier waits for feature retirement");
    check.expect(
        ledger.complete(pending[3].ticket) == SpatialTilesetWorkResult::cancelled,
        "device resource retires without stale publication");
    check.expect(
        ledger.advance_shutdown_barrier() == SpatialTilesetWorkResult::drained,
        "device-resource zero completes reverse drain");
    SpatialTilesetWorkSnapshot snapshot = ledger.snapshot();
    check.expect(snapshot.safe_to_release, "fully drained tileset owner is safe to release");
    check.expect(snapshot.active_work == 0, "all lane ownership reconciles to zero");
    check.expect(snapshot.logical_cancellations == 1, "explicit cancellation is counted once");
    check.expect(snapshot.invalidated_work == 4, "shutdown invalidates each pending owner once");
    check.expect(snapshot.suppressed_completions == 5, "cancelled and shutdown work suppresses publication");
    check.expect(snapshot.rejected_callbacks >= 2, "stale and unsafe transitions are observable");
    check.expect(
        ledger.configure_generation(1) ==
            SpatialTilesetWorkResult::invalid_generation,
        "drained generation cannot be reused");
    check.expect(
        ledger.configure_generation(2) == SpatialTilesetWorkResult::configured,
        "newer generation may start only after complete drain");

    constexpr std::size_t concurrent_count = 32;
    std::vector<SpatialTilesetWorkTicket> concurrent_tickets;
    concurrent_tickets.reserve(concurrent_count);
    for (std::size_t index = 0; index < concurrent_count; ++index) {
        const SpatialTilesetWorkTransition admitted =
            ledger.admit_worker(make_tag(3001, 2, 100 + index));
        check.expect(
            admitted.result == SpatialTilesetWorkResult::admitted,
            "concurrent fixture worker admission succeeds");
        concurrent_tickets.push_back(admitted.ticket);
    }
    check.expect(
        ledger.begin_shutdown(2) == SpatialTilesetWorkResult::shutdown_started,
        "concurrent fixture invalidates before callbacks run");
    std::atomic<bool> concurrent_ok{true};
    std::vector<std::thread> callback_threads;
    callback_threads.reserve(concurrent_count);
    for (const SpatialTilesetWorkTicket& worker_ticket : concurrent_tickets) {
        callback_threads.emplace_back([&ledger, &concurrent_ok, worker_ticket]() {
            SpatialTilesetWorkTransition main =
                ledger.advance(worker_ticket, WorkLane::main);
            if (main.result != SpatialTilesetWorkResult::advanced ||
                main.publication_allowed) {
                concurrent_ok.store(false);
                return;
            }
            SpatialTilesetWorkTransition render =
                ledger.advance(main.ticket, WorkLane::render);
            if (render.result != SpatialTilesetWorkResult::advanced ||
                render.publication_allowed ||
                ledger.complete(render.ticket) != SpatialTilesetWorkResult::cancelled) {
                concurrent_ok.store(false);
            }
        });
    }
    for (std::thread& callback_thread : callback_threads) {
        callback_thread.join();
    }
    check.expect(concurrent_ok.load(), "concurrent late callbacks drain without publication");
    check.expect(drain_all(ledger), "concurrent fixture completes all four barriers");
    snapshot = ledger.snapshot();
    check.expect(snapshot.active_work == 0, "concurrent callback ownership returns to zero");
    check.expect(snapshot.safe_to_release, "concurrent fixture is safe to release");

    bool cycles_ok = true;
    for (std::uint64_t cycle = 0; cycle < 100 && cycles_ok; ++cycle) {
        SpatialOwnershipRegistry registry;
        constexpr SpatialOwnerId device_id = 10;
        constexpr std::array<SpatialOwnerId, 2> world_ids{20, 21};
        const std::array<SpatialOwnerId, 4> tileset_ids{
            1000 + cycle * 10,
            1001 + cycle * 10,
            1002 + cycle * 10,
            1003 + cycle * 10,
        };
        const std::array<SpatialOwnerId, 4> view_ids{
            5000 + cycle * 10,
            5001 + cycle * 10,
            5002 + cycle * 10,
            5003 + cycle * 10,
        };
        cycles_ok = registry.register_rendering_device(device_id) ==
                        SpatialOwnershipResult::registered &&
                    registry.register_world(world_ids[0], device_id) ==
                        SpatialOwnershipResult::registered &&
                    registry.register_world(world_ids[1], device_id) ==
                        SpatialOwnershipResult::registered;
        for (std::size_t world = 0; world < world_ids.size() && cycles_ok; ++world) {
            for (std::size_t child = 0; child < 2; ++child) {
                const std::size_t index = world * 2 + child;
                cycles_ok = registry.register_tileset(
                                tileset_ids[index], world_ids[world]) ==
                                SpatialOwnershipResult::registered &&
                            registry.register_view(
                                view_ids[index], world_ids[world]) ==
                                SpatialOwnershipResult::registered;
            }
        }

        std::vector<std::unique_ptr<SpatialTilesetWorkLedger>> ledgers;
        for (std::size_t index = 0; index < tileset_ids.size() && cycles_ok; ++index) {
            auto cycle_ledger =
                std::make_unique<SpatialTilesetWorkLedger>(tileset_ids[index]);
            cycles_ok = cycle_ledger->configure_generation(1) ==
                SpatialTilesetWorkResult::configured;
            SpatialTilesetWorkTransition work = cycle_ledger->admit_worker(
                make_tag(tileset_ids[index], 1, 9000 + index));
            for (std::size_t lane = 0; lane < index && cycles_ok; ++lane) {
                const WorkLane next = lane == 0
                    ? WorkLane::main
                    : (lane == 1 ? WorkLane::render
                                 : WorkLane::rendering_device_resource);
                work = cycle_ledger->advance(work.ticket, next);
                cycles_ok = work.result == SpatialTilesetWorkResult::advanced;
            }
            cycles_ok = cycles_ok &&
                        cycle_ledger->begin_shutdown(1) ==
                            SpatialTilesetWorkResult::shutdown_started &&
                        cycle_ledger->complete(work.ticket) ==
                            SpatialTilesetWorkResult::cancelled &&
                        drain_all(*cycle_ledger) &&
                        cycle_ledger->snapshot().safe_to_release;
            ledgers.push_back(std::move(cycle_ledger));
        }

        registry.begin_shutdown();
        for (SpatialOwnerId view_id : view_ids) {
            cycles_ok = cycles_ok &&
                        registry.remove(view_id) == SpatialOwnershipResult::removed;
        }
        for (SpatialOwnerId tileset_id : tileset_ids) {
            cycles_ok = cycles_ok &&
                        registry.remove(tileset_id) == SpatialOwnershipResult::removed;
        }
        for (SpatialOwnerId world_id : world_ids) {
            cycles_ok = cycles_ok &&
                        registry.remove(world_id) == SpatialOwnershipResult::removed;
        }
        cycles_ok = cycles_ok &&
                    registry.remove(device_id) == SpatialOwnershipResult::removed &&
                    registry.release_process() == SpatialOwnershipResult::removed;
        const SpatialOwnershipSnapshot ownership = registry.snapshot();
        cycles_ok = cycles_ok && !ownership.process_alive &&
                    ownership.rendering_devices == 0 && ownership.worlds == 0 &&
                    ownership.tilesets == 0 && ownership.views == 0;
    }
    check.expect(
        cycles_ok,
        "100 cycles of two worlds, four tilesets and four views drain to zero");

    return check.finish();
}
