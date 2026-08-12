#include <gdspatial/core/spatial_tileset_instance.h>

#include "gaussian_quality_governor.h"

#include <gdspatial/core/spatial_cesium_budget_adapter.h>
#include <gdspatial/core/spatial_cesium_credit_bridge.h>
#include <gdspatial/core/spatial_composite_prepare_renderer_resources.h>
#include <gdspatial/core/spatial_feature_prepare_adapter.h>
#include <gdspatial/core/spatial_resource_uri.h>

#include <Cesium3DTilesSelection/Tile.h>
#include <Cesium3DTilesSelection/Tileset.h>
#include <Cesium3DTilesSelection/TilesetExternals.h>
#include <Cesium3DTilesSelection/TilesetOptions.h>
#include <Cesium3DTilesSelection/TilesetViewGroup.h>
#include <Cesium3DTilesSelection/ViewState.h>
#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/IAssetAccessor.h>
#include <CesiumAsync/SharedFuture.h>
#include <CesiumUtility/CreditSystem.h>

#include <godot_cpp/classes/rendering_server.hpp>

#include <atomic>
#include <algorithm>
#include <cctype>
#include <exception>
#include <limits>
#include <optional>
#include <string>
#include <utility>

#ifndef GDSPATIAL_TILESET_INSTANCE_ID
#error "GDSPATIAL_TILESET_INSTANCE_ID must come from the checked tileset instance contract"
#endif

namespace gdspatial {
namespace {

struct CanonicalSource final {
    SpatialTilesetSourceKind kind = SpatialTilesetSourceKind::none;
    std::string uri;
};

[[nodiscard]] bool ascii_starts_with_ignore_case(
    std::string_view value,
    std::string_view prefix) noexcept {
    if (value.size() < prefix.size()) {
        return false;
    }
    for (std::size_t index = 0; index < prefix.size(); ++index) {
        const auto left = static_cast<unsigned char>(value[index]);
        const auto right = static_cast<unsigned char>(prefix[index]);
        if (std::tolower(left) != std::tolower(right)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::optional<CanonicalSource> canonicalize_source(
    std::string_view source_uri) {
    if (source_uri.empty() || source_uri.size() > spatial_resource_uri_max_bytes) {
        return std::nullopt;
    }

    if (ascii_starts_with_ignore_case(source_uri, "res://")) {
        const std::size_t last_slash = source_uri.rfind('/');
        if (last_slash == std::string_view::npos || last_slash <= 5 ||
            last_slash + 1 >= source_uri.size()) {
            return std::nullopt;
        }
        SpatialResourceUriResolver resolver(source_uri.substr(0, last_slash));
        if (!resolver.valid()) {
            return std::nullopt;
        }
        SpatialResourceUriResolution canonical =
            resolver.canonicalize_absolute(source_uri);
        if (!canonical.accepted()) {
            return std::nullopt;
        }
        return CanonicalSource{
            SpatialTilesetSourceKind::project_res,
            std::move(canonical.canonical_uri),
        };
    }

    if (!ascii_starts_with_ignore_case(source_uri, "https://") ||
        source_uri.size() <= std::string_view("https://").size()) {
        return std::nullopt;
    }
    for (const unsigned char character : source_uri) {
        if (character < 0x20U || character == 0x7fU || character == '\\' ||
            character == '#') {
            return std::nullopt;
        }
    }
    return CanonicalSource{
        SpatialTilesetSourceKind::remote_https,
        std::string(source_uri),
    };
}

[[nodiscard]] SpatialTilesetInstanceResult map_lifecycle_result(
    SpatialTilesetLifecycleResult result) noexcept {
    switch (result) {
    case SpatialTilesetLifecycleResult::accepted:
        return SpatialTilesetInstanceResult::accepted;
    case SpatialTilesetLifecycleResult::already_in_state:
        return SpatialTilesetInstanceResult::already_in_state;
    case SpatialTilesetLifecycleResult::drain_pending:
        return SpatialTilesetInstanceResult::pending;
    case SpatialTilesetLifecycleResult::invalid_state:
    case SpatialTilesetLifecycleResult::stale_generation:
        return SpatialTilesetInstanceResult::invalid_state;
    }
    return SpatialTilesetInstanceResult::invalid_state;
}

[[nodiscard]] bool drain_work_ledger(SpatialTilesetWorkLedger& ledger) {
    for (int barrier = 0; barrier < 4; ++barrier) {
        const SpatialTilesetWorkResult result = ledger.advance_shutdown_barrier();
        if (result == SpatialTilesetWorkResult::drain_pending ||
            result == SpatialTilesetWorkResult::invalid_state) {
            return false;
        }
        if (result == SpatialTilesetWorkResult::drained) {
            return true;
        }
    }
    return ledger.snapshot().safe_to_release;
}

[[nodiscard]] std::uint64_t count_failed_tiles(
    const Cesium3DTilesSelection::Tile& tile) noexcept {
    std::uint64_t count =
        tile.getState() ==
                Cesium3DTilesSelection::TileLoadState::Failed ||
            tile.getState() ==
                Cesium3DTilesSelection::TileLoadState::FailedTemporarily
        ? 1
        : 0;
    for (const Cesium3DTilesSelection::Tile& child :
         tile.getChildren()) {
        const std::uint64_t child_failures =
            count_failed_tiles(child);
        count = child_failures >
                std::numeric_limits<std::uint64_t>::max() - count
            ? std::numeric_limits<std::uint64_t>::max()
            : count + child_failures;
    }
    return count;
}

[[nodiscard]] std::uint64_t count_failed_tiles_in_current_traversal(
    const Cesium3DTilesSelection::TilesetViewGroup& view_group) {
    std::uint64_t count = 0;
    const auto states =
        view_group.getTraversalState().slowlyGetCurrentStates();
    for (const auto& [tile, state] : states) {
        if (tile == nullptr ||
            state.getResult() ==
                Cesium3DTilesSelection::TileSelectionState::Result::None ||
            state.getResult() ==
                Cesium3DTilesSelection::TileSelectionState::Result::Culled) {
            continue;
        }
        if (tile->getState() ==
                Cesium3DTilesSelection::TileLoadState::Failed ||
            tile->getState() ==
                Cesium3DTilesSelection::TileLoadState::FailedTemporarily) {
            count = count ==
                    std::numeric_limits<std::uint64_t>::max()
                ? count
                : count + 1;
        }
    }
    return count;
}

struct CesiumTreeSnapshot final {
    std::uint64_t tile_count = 0;
    std::uint64_t leaf_count = 0;
    std::uint64_t maximum_depth = 0;
};

[[nodiscard]] CesiumTreeSnapshot snapshot_cesium_tree(
    const Cesium3DTilesSelection::Tile& tile,
    std::uint64_t depth = 0) noexcept {
    CesiumTreeSnapshot result{
        1,
        tile.getChildren().empty() ? 1ULL : 0ULL,
        depth,
    };
    for (const Cesium3DTilesSelection::Tile& child :
         tile.getChildren()) {
        const CesiumTreeSnapshot child_snapshot =
            snapshot_cesium_tree(child, depth + 1);
        result.tile_count =
            child_snapshot.tile_count >
                    std::numeric_limits<std::uint64_t>::max() -
                        result.tile_count
                ? std::numeric_limits<std::uint64_t>::max()
                : result.tile_count + child_snapshot.tile_count;
        result.leaf_count =
            child_snapshot.leaf_count >
                    std::numeric_limits<std::uint64_t>::max() -
                        result.leaf_count
                ? std::numeric_limits<std::uint64_t>::max()
                : result.leaf_count + child_snapshot.leaf_count;
        result.maximum_depth = std::max(
            result.maximum_depth,
            child_snapshot.maximum_depth);
    }
    return result;
}

} // namespace

class SpatialTilesetInstance::Impl final {
public:
    struct FailureState final {
        std::atomic<std::uint64_t> count{0};
    };

    enum class FeatureRefreshResult {
        accepted,
        content_failure,
        infrastructure_failure,
    };

    Impl(
        SpatialOwnershipRegistry& ownership_registry,
        SpatialTilesetOwnerId tileset_owner_id,
        SpatialOwnerId world_owner_id,
        SpatialAdapterOwnerId composite_owner_id,
        const CesiumAsync::AsyncSystem& async_system,
        std::shared_ptr<CesiumAsync::IAssetAccessor> asset_accessor,
        std::shared_ptr<CesiumUtility::CreditSystem> credit_system,
        std::shared_ptr<SpatialCesiumCreditBridge> credit_bridge,
        SpatialBudgetConfig budget_config,
        SpatialBudgetCoordinator* budget_coordinator,
        std::shared_ptr<ISpatialFeaturePrepareAdapter> feature_adapter,
        SpatialFeatureSceneBinding scene_binding)
        : ownership_registry_(ownership_registry),
          tileset_owner_id_(tileset_owner_id),
          world_owner_id_(world_owner_id),
          composite_owner_id_(composite_owner_id),
          async_system_(async_system),
          asset_accessor_(std::move(asset_accessor)),
          credit_system_(std::move(credit_system)),
          credit_bridge_(std::move(credit_bridge)),
          budget_config_(budget_config),
          budget_coordinator_(budget_coordinator),
          feature_adapter_(std::move(feature_adapter)),
          scene_binding_(std::move(scene_binding)),
          lifecycle_(tileset_owner_id),
          work_ledger_(tileset_owner_id),
          failure_state_(std::make_shared<FailureState>()) {}

    ~Impl() {
        if (tileset_ || destruction_future_) {
            if (lifecycle_.snapshot().state != SpatialTilesetState::stopping) {
                (void)begin_unload();
            }
            wait_for_destruction();
            drain_feature_adapter_after_destruction();
            (void)finish_unload_after_destruction();
        }
        if (ownership_registered_) {
            (void)ownership_registry_.remove(tileset_owner_id_);
        }
    }

    [[nodiscard]] bool configuration_valid() const noexcept {
        return tileset_owner_id_ != 0 && world_owner_id_ != 0 &&
               composite_owner_id_ != 0 && asset_accessor_ && credit_system_ &&
               credit_bridge_ && credit_bridge_->valid() &&
               scene_binding_.tile_occlusion.valid() &&
               (!feature_adapter_ ||
                (budget_coordinator_ != nullptr &&
                 feature_adapter_->adapter_owner_id() != 0));
    }

    [[nodiscard]] SpatialTilesetInstanceResult request_load(
        std::string_view source_uri) {
        if (!configuration_valid()) {
            return SpatialTilesetInstanceResult::invalid_configuration;
        }
        if (tileset_ || destruction_future_ || ownership_registered_ ||
            lifecycle_.snapshot().state == SpatialTilesetState::stopping) {
            return SpatialTilesetInstanceResult::invalid_state;
        }

        std::optional<CanonicalSource> source = canonicalize_source(source_uri);
        if (!source) {
            return SpatialTilesetInstanceResult::invalid_source;
        }
        quality_governor_.reset();

        Cesium3DTilesSelection::TilesetOptions options;
        if (!apply_spatial_budget_to_cesium_options(budget_config_, options)) {
            return SpatialTilesetInstanceResult::invalid_configuration;
        }
        // Multi-view temporal LOD remains disabled until the explicit view
        // contract owns its policy. Core does not silently opt into it.
        options.enableLodTransitionPeriod = false;

        const SpatialOwnershipResult ownership =
            ownership_registry_.register_tileset(tileset_owner_id_, world_owner_id_);
        if (ownership != SpatialOwnershipResult::registered) {
            return SpatialTilesetInstanceResult::ownership_denied;
        }
        ownership_registered_ = true;

        const SpatialLoadRequest load = lifecycle_.request_load();
        if (load.result != SpatialTilesetLifecycleResult::accepted) {
            const bool ownership_released = release_ownership();
            (void)ownership_released;
            return SpatialTilesetInstanceResult::invalid_state;
        }
        active_generation_ = load.generation;
        if (work_ledger_.configure_generation(active_generation_) !=
            SpatialTilesetWorkResult::configured) {
            (void)lifecycle_.fail(active_generation_);
            const bool ownership_released = release_ownership();
            (void)ownership_released;
            return SpatialTilesetInstanceResult::drain_failure;
        }

        if (feature_adapter_) {
            readiness_ =
                std::make_unique<SpatialReadinessOverlay>(tileset_owner_id_);
            selection_ = std::make_unique<CesiumSelectedSetAdapter>(
                tileset_owner_id_,
                feature_adapter_->adapter_owner_id());
            const SpatialFeaturePrepareContext context{
                tileset_owner_id_,
                world_owner_id_,
                composite_owner_id_,
                feature_adapter_->adapter_owner_id(),
                active_generation_,
                &work_ledger_,
                readiness_.get(),
                selection_.get(),
                budget_coordinator_,
                scene_binding_,
            };
            const bool context_valid = context.valid();
            const bool context_bound =
                context_valid && feature_adapter_->bind_context(context);
            if (!context_bound) {
                if (context_valid) {
                    feature_adapter_->begin_shutdown(active_generation_);
                    (void)feature_adapter_->release_context();
                }
                readiness_.reset();
                selection_.reset();
                (void)work_ledger_.begin_shutdown(active_generation_);
                (void)drain_work_ledger(work_ledger_);
                (void)lifecycle_.fail(active_generation_);
                const bool ownership_released = release_ownership();
                (void)ownership_released;
                return SpatialTilesetInstanceResult::invalid_configuration;
            }
        }

        tileset_asset_accessor_ = asset_accessor_;
        if (feature_adapter_ &&
            !feature_adapter_->configure_tileset_source(
                source->uri,
                tileset_asset_accessor_,
                options.rendererOptions)) {
            feature_adapter_->begin_shutdown(active_generation_);
            (void)feature_adapter_->release_context();
            tileset_asset_accessor_.reset();
            readiness_.reset();
            selection_.reset();
            (void)work_ledger_.begin_shutdown(active_generation_);
            (void)drain_work_ledger(work_ledger_);
            (void)lifecycle_.fail(active_generation_);
            const bool ownership_released = release_ownership();
            (void)ownership_released;
            return SpatialTilesetInstanceResult::invalid_configuration;
        }
        if (feature_adapter_ &&
            !feature_adapter_->configure_tileset_options(options)) {
            feature_adapter_->begin_shutdown(active_generation_);
            (void)feature_adapter_->release_context();
            tileset_asset_accessor_.reset();
            readiness_.reset();
            selection_.reset();
            (void)work_ledger_.begin_shutdown(active_generation_);
            (void)drain_work_ledger(work_ledger_);
            (void)lifecycle_.fail(active_generation_);
            const bool ownership_released = release_ownership();
            (void)ownership_released;
            return SpatialTilesetInstanceResult::invalid_configuration;
        }
        options.enableOcclusionCulling =
            scene_binding_.tile_occlusion.enable_occlusion_culling;
        options.delayRefinementForOcclusion =
            scene_binding_.tile_occlusion
                .delay_refinement_for_occlusion;

        composite_ =
            std::make_shared<SpatialCompositePrepareRendererResources>(
                tileset_owner_id_,
                composite_owner_id_,
                feature_adapter_);
        std::weak_ptr<FailureState> weak_failure = failure_state_;
        options.loadErrorCallback = [weak_failure](const auto&) {
            if (const std::shared_ptr<FailureState> failure = weak_failure.lock()) {
                failure->count.fetch_add(1, std::memory_order_relaxed);
            }
        };

        Cesium3DTilesSelection::TilesetExternals externals{
            .pAssetAccessor = tileset_asset_accessor_,
            .pPrepareRendererResources = composite_,
            .asyncSystem = async_system_,
            .pCreditSystem = credit_system_,
            .pTileOcclusionProxyPool =
                scene_binding_.tile_occlusion.proxy_pool,
        };

        try {
            tileset_ = std::make_unique<Cesium3DTilesSelection::Tileset>(
                externals,
                source->uri,
                options);
        } catch (...) {
            composite_.reset();
            tileset_asset_accessor_.reset();
            if (feature_adapter_) {
                feature_adapter_->begin_shutdown(active_generation_);
                (void)feature_adapter_->release_context();
            }
            readiness_.reset();
            selection_.reset();
            (void)work_ledger_.begin_shutdown(active_generation_);
            (void)drain_work_ledger(work_ledger_);
            (void)lifecycle_.fail(active_generation_);
            const bool ownership_released = release_ownership();
            (void)ownership_released;
            source_kind_ = SpatialTilesetSourceKind::none;
            return SpatialTilesetInstanceResult::cesium_failure;
        }

        ++tilesets_created_;
        const SpatialCesiumCreditBridgeResult credit_result =
            credit_bridge_->register_tileset_source(
                tileset_owner_id_,
                tileset_->getCreditSource());
        if (credit_result != SpatialCesiumCreditBridgeResult::registered) {
            (void)lifecycle_.fail(active_generation_);
            return SpatialTilesetInstanceResult::cesium_failure;
        }
        credit_source_registered_ = true;

        source_kind_ = source->kind;
        root_event_observed_ = false;
        root_available_ = false;
        budget_options_applied_ = true;
        return SpatialTilesetInstanceResult::accepted;
    }

    [[nodiscard]] SpatialTilesetInstanceResult pump_main_thread() {
        async_system_.dispatchMainThreadTasks();
        const FeatureRefreshResult feature_refresh =
            refresh_feature_scene_binding();
        if (feature_refresh ==
            FeatureRefreshResult::infrastructure_failure) {
            (void)lifecycle_.fail(active_generation_);
            return SpatialTilesetInstanceResult::cesium_failure;
        }
        if (feature_refresh ==
            FeatureRefreshResult::content_failure) {
            return SpatialTilesetInstanceResult::accepted;
        }

        if (destruction_future_) {
            if (!destruction_future_->isReady()) {
                return SpatialTilesetInstanceResult::pending;
            }
            try {
                destruction_future_->wait();
            } catch (...) {
                destruction_wait_failed_ = true;
            }
            return finish_unload_after_destruction();
        }

        if (!tileset_) {
            return lifecycle_.snapshot().state == SpatialTilesetState::unloaded
                ? SpatialTilesetInstanceResult::already_in_state
                : SpatialTilesetInstanceResult::invalid_state;
        }
        if (root_event_observed_) {
            return root_available_ ? SpatialTilesetInstanceResult::root_ready
                                   : SpatialTilesetInstanceResult::cesium_failure;
        }
        if (!tileset_->getRootTileAvailableEvent().isReady()) {
            return SpatialTilesetInstanceResult::pending;
        }

        root_event_observed_ = true;
        try {
            tileset_->getRootTileAvailableEvent().wait();
        } catch (...) {
            root_available_ = false;
            (void)lifecycle_.fail(active_generation_);
            return SpatialTilesetInstanceResult::cesium_failure;
        }
        root_available_ = tileset_->getRootTile() != nullptr;
        if (!root_available_) {
            (void)lifecycle_.fail(active_generation_);
            return SpatialTilesetInstanceResult::cesium_failure;
        }
        if (lifecycle_.mark_root_ready(active_generation_) !=
            SpatialTilesetLifecycleResult::accepted) {
            return SpatialTilesetInstanceResult::invalid_state;
        }
        return SpatialTilesetInstanceResult::root_ready;
    }

    [[nodiscard]] SpatialTilesetInstanceResult pause_streaming() {
        return map_lifecycle_result(lifecycle_.pause_streaming());
    }

    [[nodiscard]] SpatialTilesetInstanceResult resume_streaming() {
        return map_lifecycle_result(lifecycle_.resume_streaming());
    }

    [[nodiscard]] SpatialCesiumAdapterResult update_view_realtime(
        const Cesium3DTilesSelection::ViewState& view) {
        return update_views_realtime({view});
    }

    [[nodiscard]] SpatialCesiumAdapterResult update_views_realtime(
        const std::vector<Cesium3DTilesSelection::ViewState>& views) {
        if (!tileset_ || !selection_ || !readiness_ ||
            lifecycle_.snapshot().state != SpatialTilesetState::streaming ||
            views.empty()) {
            return SpatialCesiumAdapterResult::invalid_view_update;
        }
        try {
            apply_gaussian_quality(views);
            record_view_diagnostics(views);
            // The public runtime must never call updateViewGroupOffline:
            // Cesium documents that entry point as blocking until every
            // suitable tile finishes loading. Drive the same authoritative
            // view group and load queue incrementally once per Godot frame.
            const Cesium3DTilesSelection::ViewUpdateResult& update =
                tileset_->updateViewGroup(
                    tileset_->getDefaultViewGroup(),
                    views,
                    0.0f);
            tileset_->loadTiles();
            const SpatialCesiumAdapterResult result =
                consume_view_update(update);
            last_view_update_result_ = result;
            return result;
        } catch (...) {
            ++view_update_exceptions_;
            last_view_update_result_ =
                SpatialCesiumAdapterResult::invalid_view_update;
            (void)lifecycle_.fail(active_generation_);
            return SpatialCesiumAdapterResult::invalid_view_update;
        }
    }

    [[nodiscard]] SpatialCesiumAdapterResult update_view_offline(
        const Cesium3DTilesSelection::ViewState& view) {
        return update_views_offline({view});
    }

    [[nodiscard]] SpatialCesiumAdapterResult update_views_offline(
        const std::vector<Cesium3DTilesSelection::ViewState>& views) {
        if (!tileset_ || !selection_ || !readiness_ ||
            lifecycle_.snapshot().state != SpatialTilesetState::streaming ||
            views.empty()) {
            return SpatialCesiumAdapterResult::invalid_view_update;
        }
        try {
            apply_gaussian_quality(views);
            record_view_diagnostics(views);
            const Cesium3DTilesSelection::ViewUpdateResult& update =
                tileset_->updateViewGroupOffline(
                    tileset_->getDefaultViewGroup(),
                    views);
            const SpatialCesiumAdapterResult result =
                consume_view_update(update);
            last_view_update_result_ = result;
            return result;
        } catch (...) {
            ++view_update_exceptions_;
            last_view_update_result_ =
                SpatialCesiumAdapterResult::invalid_view_update;
            (void)lifecycle_.fail(active_generation_);
            return SpatialCesiumAdapterResult::invalid_view_update;
        }
    }

    [[nodiscard]] SpatialReadinessResult
    commit_readiness_at_frame_boundary() {
        if (!selection_ || !readiness_) {
            return SpatialReadinessResult::invalid_selection;
        }
        const SpatialCesiumAdapterSnapshot selection =
            selection_->snapshot();
        if (selection.last_selection_generation == 0) {
            return SpatialReadinessResult::invalid_selection;
        }
        const SpatialReadinessResult result =
            readiness_->commit_at_frame_boundary(
            active_generation_,
            selection.last_selection_generation);
        if (result == SpatialReadinessResult::accepted ||
            result == SpatialReadinessResult::committed ||
            result == SpatialReadinessResult::already_applied ||
            result == SpatialReadinessResult::incomplete) {
            const FeatureRefreshResult feature_refresh =
                refresh_feature_scene_binding();
            if (feature_refresh ==
                FeatureRefreshResult::infrastructure_failure) {
                (void)lifecycle_.fail(active_generation_);
                return SpatialReadinessResult::invalid_order;
            }
            if (feature_refresh ==
                FeatureRefreshResult::content_failure) {
                return result;
            }
            const SpatialReadinessSnapshot readiness =
                readiness_->snapshot();
            if (readiness.displayable_content != 0) {
                (void)lifecycle_.mark_first_content_ready(
                    active_generation_);
            }
        }
        return result;
    }

    [[nodiscard]] SpatialTilesetInstanceResult begin_unload() {
        if (!tileset_ && !destruction_future_) {
            return lifecycle_.snapshot().state == SpatialTilesetState::unloaded
                ? SpatialTilesetInstanceResult::already_in_state
                : SpatialTilesetInstanceResult::invalid_state;
        }
        if (destruction_future_) {
            return SpatialTilesetInstanceResult::pending;
        }

        const SpatialTilesetLifecycleResult lifecycle_result = lifecycle_.begin_unload();
        if (lifecycle_result != SpatialTilesetLifecycleResult::accepted &&
            lifecycle_result != SpatialTilesetLifecycleResult::already_in_state) {
            return map_lifecycle_result(lifecycle_result);
        }
        const SpatialTilesetWorkResult work_result =
            work_ledger_.begin_shutdown(active_generation_);
        if (work_result != SpatialTilesetWorkResult::shutdown_started &&
            work_result != SpatialTilesetWorkResult::already_stopping &&
            work_result != SpatialTilesetWorkResult::drained) {
            return SpatialTilesetInstanceResult::drain_failure;
        }
        if (readiness_ &&
            readiness_->snapshot().tileset_generation != 0) {
            (void)readiness_->invalidate_tileset_generation(
                active_generation_);
        }
        if (feature_adapter_) {
            feature_adapter_->begin_shutdown(active_generation_);
        }

        if (credit_source_registered_) {
            if (credit_bridge_->unregister_tileset_source(tileset_owner_id_) !=
                SpatialCesiumCreditBridgeResult::removed) {
                return SpatialTilesetInstanceResult::drain_failure;
            }
            credit_source_registered_ = false;
        }

        destruction_future_.emplace(
            tileset_->getAsyncDestructionCompleteEvent());
        tileset_.reset();
        ++tilesets_destroyed_;
        return SpatialTilesetInstanceResult::unload_started;
    }

    [[nodiscard]] SpatialTilesetInstanceSnapshot snapshot() const {
        SpatialCompositePrepareSnapshot composite_snapshot;
        if (composite_) {
            composite_snapshot = composite_->snapshot();
        }
        const SpatialReadinessSnapshot readiness_snapshot =
            readiness_ ? readiness_->snapshot()
                       : SpatialReadinessSnapshot{};
        const SpatialCesiumAdapterSnapshot selection_snapshot =
            selection_ ? selection_->snapshot()
                       : SpatialCesiumAdapterSnapshot{};
        const SpatialFeaturePrepareSnapshot feature_snapshot =
            feature_adapter_ ? feature_adapter_->snapshot()
                             : SpatialFeaturePrepareSnapshot{};
        const Cesium3DTilesSelection::Tile* root =
            tileset_ ? tileset_->getRootTile() : nullptr;
        const CesiumTreeSnapshot tree_snapshot =
            root ? snapshot_cesium_tree(*root)
                 : CesiumTreeSnapshot{};
        const std::uint64_t root_child_count =
            root
                ? static_cast<std::uint64_t>(
                      root->getChildren().size())
                : 0;
        const std::uint64_t loaded_tile_count =
            tileset_
                ? static_cast<std::uint64_t>(
                      std::max<std::int32_t>(
                          0,
                          tileset_->getNumberOfTilesLoaded()))
                : 0;
        const std::uint64_t total_data_bytes =
            tileset_
                ? static_cast<std::uint64_t>(
                      std::max<std::int64_t>(
                          0,
                          tileset_->getTotalDataBytes()))
                : 0;
        const std::uint64_t root_failures =
            failure_state_->count.load(std::memory_order_relaxed);
        const std::uint64_t load_failures =
            failed_tile_content_ >
                std::numeric_limits<std::uint64_t>::max() -
                    root_failures
            ? std::numeric_limits<std::uint64_t>::max()
            : root_failures + failed_tile_content_;
        const GaussianQualityGovernorSnapshot quality =
            quality_governor_.snapshot();
        return {
            tileset_owner_id_,
            world_owner_id_,
            composite_owner_id_,
            source_kind_,
            lifecycle_.snapshot(),
            work_ledger_.snapshot(),
            ownership_registered_,
            tileset_ != nullptr,
            composite_ != nullptr,
            root_event_observed_,
            root_available_,
            destruction_future_.has_value(),
            budget_options_applied_,
            credit_source_registered_,
            tilesets_created_,
            tilesets_destroyed_,
            composite_snapshot.load_thread_calls,
            composite_snapshot.main_thread_calls,
            composite_snapshot.free_calls,
            composite_snapshot.missing_feature_failures,
            load_failures,
            last_view_frame_,
            last_view_update_result_,
            last_view_selected_content_,
            last_view_fading_content_,
            view_update_exceptions_,
            tree_snapshot.tile_count,
            tree_snapshot.leaf_count,
            tree_snapshot.maximum_depth,
            root_child_count,
            loaded_tile_count,
            total_data_bytes,
            last_view_position_.x,
            last_view_position_.y,
            last_view_position_.z,
            last_view_direction_.x,
            last_view_direction_.y,
            last_view_direction_.z,
            last_viewport_.x,
            last_viewport_.y,
            last_selected_minimum_sse_,
            last_selected_maximum_sse_,
            last_view_tiles_visited_,
            readiness_snapshot,
            selection_snapshot,
            feature_snapshot,
            quality.enabled,
            quality.state == GaussianQualityState::interactive,
            quality.camera_generation,
            quality.effective_maximum_screen_space_error,
            quality.effective_render_scale,
            quality.settle_elapsed_seconds,
            quality.enhancement_enabled,
            scene_binding_.tile_occlusion.proxy_pool != nullptr,
            scene_binding_.tile_occlusion.enable_occlusion_culling,
            scene_binding_.tile_occlusion
                .delay_refinement_for_occlusion,
        };
    }

    [[nodiscard]] std::vector<SpatialTilesetEvent> consume_events() {
        return lifecycle_.consume_events();
    }

private:
    void apply_gaussian_quality(
        const std::vector<Cesium3DTilesSelection::ViewState>& views) {
        const SpatialGaussianRuntimeProfile& profile =
            scene_binding_.gaussian_profile;
        const bool v3_profile = profile.enabled &&
            profile.profile_identity ==
                "gdspatial.gaussian.streaming_profile.v3" &&
            profile.publication_policy ==
                SpatialGaussianRuntimeProfile::
                    publication_policy_page_ready_frontier;
        if (!v3_profile) {
            quality_governor_.reset();
            return;
        }
        const GaussianQualityGovernorSnapshot quality =
            quality_governor_.update(
                views,
                {
                    profile.interactive_maximum_screen_space_error,
                    profile.maximum_screen_space_error,
                    profile.interactive_render_scale,
                    profile.internal_render_scale,
                    profile.quality_settle_delay_seconds,
                    profile.enable_interactive_enhancement,
                });
        tileset_->getOptions().maximumScreenSpaceError =
            quality.effective_maximum_screen_space_error;
    }

    [[nodiscard]] FeatureRefreshResult
    refresh_feature_scene_binding() {
        if (!feature_adapter_ ||
            feature_adapter_->refresh_scene_binding()) {
            return FeatureRefreshResult::accepted;
        }
        return feature_adapter_->snapshot()
                       .selected_set_content_failure_latched
            ? FeatureRefreshResult::content_failure
            : FeatureRefreshResult::infrastructure_failure;
    }

    [[nodiscard]] SpatialCesiumAdapterResult consume_view_update(
        const Cesium3DTilesSelection::ViewUpdateResult& update) {
        last_view_frame_ = static_cast<std::uint64_t>(
            std::max<std::int64_t>(0, update.frameNumber));
        last_view_tiles_visited_ = update.tilesVisited;
        if (update.tileScreenSpaceErrorThisFrame.empty()) {
            last_selected_minimum_sse_ = 0.0;
            last_selected_maximum_sse_ = 0.0;
        } else {
            const auto [minimum, maximum] =
                std::minmax_element(
                    update.tileScreenSpaceErrorThisFrame.begin(),
                    update.tileScreenSpaceErrorThisFrame.end());
            last_selected_minimum_sse_ = *minimum;
            last_selected_maximum_sse_ = *maximum;
        }
        const Cesium3DTilesSelection::Tile* root =
            tileset_->getRootTile();
        failed_tile_content_ =
            root == nullptr ? 0 : count_failed_tiles(*root);
        const std::uint64_t failed_selected_content =
            count_failed_tiles_in_current_traversal(
                tileset_->getDefaultViewGroup());
        const bool selected_feature_content_ready =
            failed_selected_content == 0 &&
            (!feature_adapter_ ||
             feature_adapter_->synchronize_selected_set(update));
        const SpatialGaussianRuntimeProfile& gaussian_profile =
            scene_binding_.gaussian_profile;
        const bool hole_tolerant_gaussian_profile =
            gaussian_profile.enabled &&
            ((gaussian_profile.profile_identity ==
                  "gdspatial.gaussian.streaming_profile.v2" &&
              gaussian_profile.publication_policy ==
                  SpatialGaussianRuntimeProfile::
                      publication_policy_parent_covered_groups) ||
             (gaussian_profile.profile_identity ==
                  "gdspatial.gaussian.streaming_profile.v3" &&
              gaussian_profile.publication_policy ==
                  SpatialGaussianRuntimeProfile::
                      publication_policy_page_ready_frontier)) &&
            !gaussian_profile.forbid_holes;
        const SpatialCesiumAdapterResult selection_result =
            selection_->consume_view_update(
                update,
                active_generation_,
                *readiness_,
                tileset_->computeLoadProgress() >= 100.0f,
                !hole_tolerant_gaussian_profile);
        if ((!selected_feature_content_ready ||
             failed_selected_content != 0) &&
            feature_adapter_ &&
            gaussian_profile.profile_identity !=
                "gdspatial.gaussian.streaming_profile.v3") {
            // Cesium can legitimately render successful children together
            // with a failed child's ancestor. A feature activation can also
            // fail after Cesium has completed its renderer-neutral payload.
            // DG-5B's locked Gaussian profile is stricter: a replacement
            // generation is atomic.
            // Notify the feature owner before it refreshes node selection so
            // the surviving subset cannot replace the committed ancestor.
            feature_adapter_->fail_current_selected_set(
                selection_->snapshot().last_selection_generation);
        }
        if (selection_result ==
            SpatialCesiumAdapterResult::accepted) {
            // Public counters use the normative content sets, not Cesium's
            // broader render-tile list (which may include a contentless root
            // or an unbound fading tile).
            last_view_selected_content_ =
                static_cast<std::uint64_t>(
                    readiness_->snapshot().selected_content);
            last_view_fading_content_ =
                static_cast<std::uint64_t>(
                    selection_->snapshot().fading_content);
        }
        if (selection_result ==
                SpatialCesiumAdapterResult::accepted &&
            feature_adapter_) {
            const FeatureRefreshResult feature_refresh =
                refresh_feature_scene_binding();
            if (feature_refresh ==
                    FeatureRefreshResult::content_failure ||
                (!selected_feature_content_ready ||
                 failed_selected_content != 0) &&
                    feature_refresh !=
                        FeatureRefreshResult::accepted) {
                // A feature content member has already failed this atomic
                // replacement. The adapter's false refresh reports that
                // content-level outcome to the public first-content/fallback
                // policy; it is not a Cesium root or Core infrastructure
                // failure. Keep the tileset lifecycle alive so the caller can
                // latch FIRST_CONTENT_FAILED or retain its usable ancestor.
                return selection_result;
            }
            if (feature_refresh ==
                FeatureRefreshResult::infrastructure_failure) {
                (void)lifecycle_.fail(active_generation_);
                return SpatialCesiumAdapterResult::invalid_view_update;
            }
        }
        return selection_result;
    }

    void record_view_diagnostics(
        const std::vector<Cesium3DTilesSelection::ViewState>&
            views) noexcept {
        if (views.empty()) {
            last_view_position_ = {};
            last_view_direction_ = {};
            last_viewport_ = {};
            return;
        }
        last_view_position_ = views.front().getPosition();
        last_view_direction_ = views.front().getDirection();
        last_viewport_ = views.front().getViewportSize();
    }

    void wait_for_destruction() noexcept {
        if (!destruction_future_) {
            return;
        }
        try {
            destruction_future_->waitInMainThread();
        } catch (...) {
            destruction_wait_failed_ = true;
        }
    }

    void drain_feature_adapter_after_destruction() noexcept {
        if (!feature_adapter_) {
            return;
        }
        try {
            constexpr std::uint32_t max_sync_passes = 8;
            for (std::uint32_t pass = 0; pass < max_sync_passes; ++pass) {
                async_system_.dispatchMainThreadTasks();
                (void)feature_adapter_->refresh_scene_binding();
                if (feature_adapter_->snapshot().safe_to_release) {
                    return;
                }
                godot::RenderingServer* rendering_server =
                    godot::RenderingServer::get_singleton();
                if (rendering_server == nullptr) {
                    continue;
                }
                rendering_server->force_draw(false, 0.0);
                rendering_server->force_sync();
            }
            async_system_.dispatchMainThreadTasks();
            (void)feature_adapter_->refresh_scene_binding();
        } catch (...) {
            // Destructors cannot surface an exception. The lifecycle snapshot
            // remains unsafe and prevents an ownership-release claim.
        }
    }

    [[nodiscard]] SpatialTilesetInstanceResult finish_unload_after_destruction() {
        if (!destruction_future_) {
            return SpatialTilesetInstanceResult::invalid_state;
        }
        if (!destruction_future_->isReady() && !destruction_wait_failed_) {
            return SpatialTilesetInstanceResult::pending;
        }
        if (feature_adapter_ &&
            !feature_adapter_->snapshot().safe_to_release) {
            return SpatialTilesetInstanceResult::pending;
        }
        if (!drain_work_ledger(work_ledger_)) {
            return SpatialTilesetInstanceResult::drain_failure;
        }

        destruction_future_.reset();
        composite_.reset();
        if (selection_ &&
            selection_->snapshot().tileset_generation != 0) {
            (void)selection_->retire_all(active_generation_);
        }
        if (readiness_ &&
            readiness_->snapshot().tileset_generation != 0) {
            if (readiness_->retire_all(active_generation_) !=
                SpatialReadinessResult::accepted) {
                return SpatialTilesetInstanceResult::drain_failure;
            }
        }
        if (feature_adapter_ &&
            !feature_adapter_->release_context()) {
            return SpatialTilesetInstanceResult::drain_failure;
        }
        selection_.reset();
        readiness_.reset();
        root_event_observed_ = false;
        root_available_ = false;
        source_kind_ = SpatialTilesetSourceKind::none;
        budget_options_applied_ = false;
        tileset_asset_accessor_.reset();
        if (!release_ownership()) {
            return SpatialTilesetInstanceResult::drain_failure;
        }
        if (lifecycle_.finish_unload(true) !=
            SpatialTilesetLifecycleResult::accepted) {
            return SpatialTilesetInstanceResult::drain_failure;
        }
        destruction_wait_failed_ = false;
        quality_governor_.reset();
        return SpatialTilesetInstanceResult::unloaded;
    }

    [[nodiscard]] bool release_ownership() {
        if (!ownership_registered_) {
            return true;
        }
        const SpatialOwnershipResult result =
            ownership_registry_.remove(tileset_owner_id_);
        if (result != SpatialOwnershipResult::removed) {
            return false;
        }
        ownership_registered_ = false;
        return true;
    }

    SpatialOwnershipRegistry& ownership_registry_;
    SpatialTilesetOwnerId tileset_owner_id_ = 0;
    SpatialOwnerId world_owner_id_ = 0;
    SpatialAdapterOwnerId composite_owner_id_ = 0;
    CesiumAsync::AsyncSystem async_system_;
    std::shared_ptr<CesiumAsync::IAssetAccessor> asset_accessor_;
    std::shared_ptr<CesiumAsync::IAssetAccessor>
        tileset_asset_accessor_;
    std::shared_ptr<CesiumUtility::CreditSystem> credit_system_;
    std::shared_ptr<SpatialCesiumCreditBridge> credit_bridge_;
    SpatialBudgetConfig budget_config_;
    SpatialBudgetCoordinator* budget_coordinator_ = nullptr;
    std::shared_ptr<ISpatialFeaturePrepareAdapter> feature_adapter_;
    SpatialFeatureSceneBinding scene_binding_;
    SpatialTilesetLifecycle lifecycle_;
    SpatialTilesetWorkLedger work_ledger_;
    std::unique_ptr<SpatialReadinessOverlay> readiness_;
    std::unique_ptr<CesiumSelectedSetAdapter> selection_;
    std::shared_ptr<FailureState> failure_state_;
    std::shared_ptr<SpatialCompositePrepareRendererResources> composite_;
    std::unique_ptr<Cesium3DTilesSelection::Tileset> tileset_;
    std::optional<CesiumAsync::SharedFuture<void>> destruction_future_;
    SpatialTilesetSourceKind source_kind_ = SpatialTilesetSourceKind::none;
    SpatialGeneration active_generation_ = 0;
    bool ownership_registered_ = false;
    bool root_event_observed_ = false;
    bool root_available_ = false;
    bool budget_options_applied_ = false;
    bool credit_source_registered_ = false;
    bool destruction_wait_failed_ = false;
    std::uint64_t tilesets_created_ = 0;
    std::uint64_t tilesets_destroyed_ = 0;
    std::uint64_t last_view_frame_ = 0;
    SpatialCesiumAdapterResult last_view_update_result_ =
        SpatialCesiumAdapterResult::invalid_view_update;
    std::uint64_t last_view_selected_content_ = 0;
    std::uint64_t last_view_fading_content_ = 0;
    std::uint64_t view_update_exceptions_ = 0;
    glm::dvec3 last_view_position_{};
    glm::dvec3 last_view_direction_{};
    glm::dvec2 last_viewport_{};
    double last_selected_minimum_sse_ = 0.0;
    double last_selected_maximum_sse_ = 0.0;
    std::uint64_t last_view_tiles_visited_ = 0;
    std::uint64_t failed_tile_content_ = 0;
    GaussianQualityGovernor quality_governor_;
};

SpatialTilesetInstance::SpatialTilesetInstance(
    SpatialOwnershipRegistry& ownership_registry,
    SpatialTilesetOwnerId tileset_owner_id,
    SpatialOwnerId world_owner_id,
    SpatialAdapterOwnerId composite_owner_id,
    const CesiumAsync::AsyncSystem& async_system,
    std::shared_ptr<CesiumAsync::IAssetAccessor> asset_accessor,
    std::shared_ptr<CesiumUtility::CreditSystem> credit_system,
    std::shared_ptr<SpatialCesiumCreditBridge> credit_bridge,
    SpatialBudgetConfig budget_config,
    SpatialBudgetCoordinator* budget_coordinator,
    std::shared_ptr<ISpatialFeaturePrepareAdapter> feature_adapter,
    SpatialFeatureSceneBinding scene_binding)
    : impl_(std::make_unique<Impl>(
          ownership_registry,
          tileset_owner_id,
          world_owner_id,
          composite_owner_id,
          async_system,
          std::move(asset_accessor),
          std::move(credit_system),
          std::move(credit_bridge),
          budget_config,
          budget_coordinator,
          std::move(feature_adapter),
          std::move(scene_binding))) {}

SpatialTilesetInstance::~SpatialTilesetInstance() = default;

SpatialTilesetInstanceResult SpatialTilesetInstance::request_load(
    std::string_view source_uri) {
    return impl_->request_load(source_uri);
}

SpatialTilesetInstanceResult SpatialTilesetInstance::pump_main_thread() {
    return impl_->pump_main_thread();
}

SpatialTilesetInstanceResult SpatialTilesetInstance::pause_streaming() {
    return impl_->pause_streaming();
}

SpatialTilesetInstanceResult SpatialTilesetInstance::resume_streaming() {
    return impl_->resume_streaming();
}

SpatialCesiumAdapterResult SpatialTilesetInstance::update_view_realtime(
    const Cesium3DTilesSelection::ViewState& view) {
    return impl_->update_view_realtime(view);
}

SpatialCesiumAdapterResult SpatialTilesetInstance::update_views_realtime(
    const std::vector<Cesium3DTilesSelection::ViewState>& views) {
    return impl_->update_views_realtime(views);
}

SpatialCesiumAdapterResult SpatialTilesetInstance::update_view_offline(
    const Cesium3DTilesSelection::ViewState& view) {
    return impl_->update_view_offline(view);
}

SpatialCesiumAdapterResult SpatialTilesetInstance::update_views_offline(
    const std::vector<Cesium3DTilesSelection::ViewState>& views) {
    return impl_->update_views_offline(views);
}

SpatialReadinessResult
SpatialTilesetInstance::commit_readiness_at_frame_boundary() {
    return impl_->commit_readiness_at_frame_boundary();
}

SpatialTilesetInstanceResult SpatialTilesetInstance::begin_unload() {
    return impl_->begin_unload();
}

SpatialTilesetInstanceSnapshot SpatialTilesetInstance::snapshot() const {
    return impl_->snapshot();
}

std::vector<SpatialTilesetEvent> SpatialTilesetInstance::consume_events() {
    return impl_->consume_events();
}

const SpatialTilesetInstanceIdentity&
spatial_tileset_instance_identity() noexcept {
    static constexpr SpatialTilesetInstanceIdentity identity{
        GDSPATIAL_TILESET_INSTANCE_ID,
        false,
        true,
        true,
        true,
        false,
        false,
        false,
        true,
    };
    return identity;
}

std::string_view spatial_tileset_instance_result_name(
    SpatialTilesetInstanceResult result) noexcept {
    switch (result) {
    case SpatialTilesetInstanceResult::accepted:
        return "ACCEPTED";
    case SpatialTilesetInstanceResult::root_ready:
        return "ROOT_READY";
    case SpatialTilesetInstanceResult::unload_started:
        return "UNLOAD_STARTED";
    case SpatialTilesetInstanceResult::unloaded:
        return "UNLOADED";
    case SpatialTilesetInstanceResult::pending:
        return "PENDING";
    case SpatialTilesetInstanceResult::already_in_state:
        return "ALREADY_IN_STATE";
    case SpatialTilesetInstanceResult::invalid_configuration:
        return "INVALID_CONFIGURATION";
    case SpatialTilesetInstanceResult::invalid_source:
        return "INVALID_SOURCE";
    case SpatialTilesetInstanceResult::invalid_state:
        return "INVALID_STATE";
    case SpatialTilesetInstanceResult::ownership_denied:
        return "OWNERSHIP_DENIED";
    case SpatialTilesetInstanceResult::cesium_failure:
        return "CESIUM_FAILURE";
    case SpatialTilesetInstanceResult::drain_failure:
        return "DRAIN_FAILURE";
    }
    return "INVALID_TILESET_INSTANCE_RESULT";
}

} // namespace gdspatial
