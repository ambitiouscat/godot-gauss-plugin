#include <gdspatial/core/cesium_process_owner.h>

namespace gdspatial {

ProcessOwnerResult CesiumProcessOwner::ensure_owner(std::string_view owner_id) {
    std::scoped_lock lock(mutex_);
    if (process_exited_) {
        return ProcessOwnerResult::process_exited;
    }
    if (owner_id.empty()) {
        return ProcessOwnerResult::conflict;
    }
    if (!registered_) {
        owner_id_.assign(owner_id);
        registered_ = true;
        return ProcessOwnerResult::registered;
    }
    if (owner_id_ == owner_id) {
        return ProcessOwnerResult::already_registered;
    }
    return ProcessOwnerResult::conflict;
}

ProcessOwnerResult CesiumProcessOwner::request_unregister() {
    std::scoped_lock lock(mutex_);
    if (process_exited_) {
        return ProcessOwnerResult::process_exited;
    }
    return ProcessOwnerResult::restart_required;
}

bool CesiumProcessOwner::release_at_process_exit() {
    std::scoped_lock lock(mutex_);
    if (process_exited_) {
        return false;
    }
    process_exited_ = true;
    registered_ = false;
    owner_id_.clear();
    return true;
}

CesiumProcessOwnerSnapshot CesiumProcessOwner::snapshot() const {
    std::scoped_lock lock(mutex_);
    return CesiumProcessOwnerSnapshot{
        registered_,
        false,
        process_exited_,
        owner_id_,
    };
}

CesiumProcessOwner& cesium_process_owner() noexcept {
    static CesiumProcessOwner owner;
    return owner;
}

} // namespace gdspatial
