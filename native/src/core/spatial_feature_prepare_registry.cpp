#include <gdspatial/core/spatial_feature_prepare_registry.h>

#include <gdspatial/core/spatial_feature_prepare_adapter.h>

#include <algorithm>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace gdspatial {
namespace {

struct RegistryState final {
    std::mutex mutex;
    std::string feature_id;
    SpatialFeaturePrepareAdapterFactory factory = nullptr;
    std::uint64_t adapters_created = 0;
    std::vector<std::weak_ptr<ISpatialFeaturePrepareAdapter>> adapters;
};

RegistryState& registry_state() {
    static RegistryState state;
    return state;
}

void prune_expired(RegistryState& state) {
    state.adapters.erase(
        std::remove_if(
            state.adapters.begin(),
            state.adapters.end(),
            [](const auto& adapter) {
                return adapter.expired();
            }),
        state.adapters.end());
}

} // namespace

SpatialFeaturePrepareRegistryResult register_spatial_feature_prepare_factory(
    std::string_view feature_id,
    SpatialFeaturePrepareAdapterFactory factory) noexcept {
    if (feature_id.empty() || factory == nullptr) {
        return SpatialFeaturePrepareRegistryResult::invalid_configuration;
    }

    RegistryState& state = registry_state();
    std::scoped_lock lock(state.mutex);
    if (state.factory != nullptr) {
        return state.feature_id == feature_id && state.factory == factory
            ? SpatialFeaturePrepareRegistryResult::already_registered
            : SpatialFeaturePrepareRegistryResult::identity_conflict;
    }

    try {
        state.feature_id.assign(feature_id);
    } catch (...) {
        return SpatialFeaturePrepareRegistryResult::invalid_configuration;
    }
    state.factory = factory;
    return SpatialFeaturePrepareRegistryResult::registered;
}

SpatialFeaturePrepareRegistryResult unregister_spatial_feature_prepare_factory(
    std::string_view feature_id) noexcept {
    RegistryState& state = registry_state();
    std::scoped_lock lock(state.mutex);
    if (state.factory == nullptr) {
        return SpatialFeaturePrepareRegistryResult::not_registered;
    }
    if (state.feature_id != feature_id) {
        return SpatialFeaturePrepareRegistryResult::identity_conflict;
    }
    prune_expired(state);
    if (!state.adapters.empty()) {
        return SpatialFeaturePrepareRegistryResult::live_adapters;
    }
    state.factory = nullptr;
    state.feature_id.clear();
    return SpatialFeaturePrepareRegistryResult::removed;
}

std::shared_ptr<ISpatialFeaturePrepareAdapter>
make_registered_spatial_feature_prepare_adapter() noexcept {
    SpatialFeaturePrepareAdapterFactory factory = nullptr;
    {
        RegistryState& state = registry_state();
        std::scoped_lock lock(state.mutex);
        factory = state.factory;
    }
    if (factory == nullptr) {
        return nullptr;
    }

    std::shared_ptr<ISpatialFeaturePrepareAdapter> adapter = factory();
    if (!adapter || adapter->adapter_owner_id() == 0) {
        return nullptr;
    }

    RegistryState& state = registry_state();
    std::scoped_lock lock(state.mutex);
    // Bootstrap/shutdown is main-thread-only, but still fail closed if an
    // Edition teardown raced an unexpected late tileset creation.
    if (state.factory != factory) {
        return nullptr;
    }
    prune_expired(state);
    state.adapters.emplace_back(adapter);
    ++state.adapters_created;
    return adapter;
}

SpatialFeaturePrepareRegistrySnapshot
spatial_feature_prepare_registry_snapshot() noexcept {
    RegistryState& state = registry_state();
    std::scoped_lock lock(state.mutex);
    prune_expired(state);
    return {
        state.factory != nullptr,
        state.feature_id,
        state.adapters_created,
        static_cast<std::uint64_t>(state.adapters.size()),
    };
}

const SpatialFeaturePrepareRegistryIdentity&
spatial_feature_prepare_registry_identity() noexcept {
    static constexpr SpatialFeaturePrepareRegistryIdentity identity{
        "gdspatial.core.feature_prepare_registry.internal.v1",
        true,
        false,
        true,
        true,
    };
    return identity;
}

std::string_view spatial_feature_prepare_registry_result_name(
    SpatialFeaturePrepareRegistryResult result) noexcept {
    switch (result) {
    case SpatialFeaturePrepareRegistryResult::registered:
        return "registered";
    case SpatialFeaturePrepareRegistryResult::already_registered:
        return "already_registered";
    case SpatialFeaturePrepareRegistryResult::removed:
        return "removed";
    case SpatialFeaturePrepareRegistryResult::not_registered:
        return "not_registered";
    case SpatialFeaturePrepareRegistryResult::invalid_configuration:
        return "invalid_configuration";
    case SpatialFeaturePrepareRegistryResult::identity_conflict:
        return "identity_conflict";
    case SpatialFeaturePrepareRegistryResult::live_adapters:
        return "live_adapters";
    }
    return "unknown";
}

} // namespace gdspatial
