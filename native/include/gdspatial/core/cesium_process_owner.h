#pragma once

#include <mutex>
#include <string>
#include <string_view>

namespace gdspatial {

enum class ProcessOwnerResult {
    registered,
    already_registered,
    conflict,
    restart_required,
    process_exited,
};

struct CesiumProcessOwnerSnapshot final {
    bool registered = false;
    bool safe_unregister_available = false;
    bool process_exited = false;
    std::string owner_id;
};

class CesiumProcessOwner final {
public:
    [[nodiscard]] ProcessOwnerResult ensure_owner(std::string_view owner_id);
    [[nodiscard]] ProcessOwnerResult request_unregister();
    [[nodiscard]] bool release_at_process_exit();
    [[nodiscard]] CesiumProcessOwnerSnapshot snapshot() const;

private:
    mutable std::mutex mutex_;
    bool registered_ = false;
    bool process_exited_ = false;
    std::string owner_id_;
};

[[nodiscard]] CesiumProcessOwner& cesium_process_owner() noexcept;

} // namespace gdspatial
