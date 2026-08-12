#pragma once

#include "composite_prepare_renderer_resources.h"
#include "render_ready_ticket.h"

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/compositor_effect.hpp>
#include <godot_cpp/classes/render_data.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/string.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace godot {

class GdgsCompositeBridgeEffect final : public CompositorEffect {
  GDCLASS(GdgsCompositeBridgeEffect, CompositorEffect)

public:
  GdgsCompositeBridgeEffect();
  ~GdgsCompositeBridgeEffect() override;

  bool configure_test_scenario(
      const String& scenario,
      int64_t completionProbeDelayCallbacks);
  bool start_content(const String& sourcePath, int64_t generation);
  bool start_glb(const String& sourcePath, int64_t generation);
  bool pump_main_thread();
  Ref<ArrayMesh> get_mesh() const;
  Dictionary get_bridge_state() const;
  Dictionary get_lifetime_policy_state() const;
  void request_retire();
  String request_content_operation(int64_t generation, const String& operation);
  String request_feature_disable();
  String request_in_process_unload(const String& operation) const;

  void _render_callback(
      int32_t effectCallbackType,
      RenderData* renderData) override;

protected:
  static void _bind_methods();

private:
  struct WorkerResult {
    bool ok = false;
    std::string error;
    void* pLoadPayload = nullptr;
    std::vector<float> positions;
    gdgs::bridge_spike::PreparedPayloadSnapshot loadSnapshot;
    std::string contentKind;
    uint64_t sourceBytes = 0;
    uint64_t modelPayloadBytes = 0;
    uint64_t positionBytes = 0;
    uint64_t trackedCpuPeakBytes = 0;
    uint64_t readMicros = 0;
    uint64_t decodeMicros = 0;
    uint64_t loadPrepareMicros = 0;
  };

  void runWorker(std::string sourcePath, uint64_t generation) noexcept;
  void onUploadReadback(
      const PackedByteArray& data,
      int64_t generation);

  std::unique_ptr<gdgs::bridge_spike::CompositePrepareRendererResources>
      _composite;
  gdgs::bridge_spike::RenderReadyTicket _ticket;
  mutable std::mutex _stateMutex;
  std::thread _worker;
  WorkerResult _workerResult;
  void* _pRenderPayload = nullptr;
  std::vector<float> _positions;
  Ref<ArrayMesh> _mesh;
  RID _storageBuffer;
  gdgs::bridge_spike::PreparedPayloadSnapshot _mainSnapshot;
  gdgs::bridge_spike::PreparedPayloadSnapshot _renderSnapshot;
  std::string _bridgeError;
  std::string _testScenario = "success";
  std::string _contentKind;
  uint64_t _generation = 0;
  uint64_t _uploadBytes = 0;
  uint64_t _trackedStagingPeakBytes = 0;
  uint64_t _mainPrepareMicros = 0;
  uint64_t _uploadSubmitMicros = 0;
  uint64_t _completionLatencyMicros = 0;
  uint64_t _operationLatencyMicros = 0;
  uint64_t _uploadSubmittedAtMicros = 0;
  uint64_t _operationRequestedAtMicros = 0;
  std::atomic<uint64_t> _callbackCount{0};
  std::atomic<uint64_t> _completionProbeDelayCallbacks{0};
  std::atomic<uint64_t> _completionProbeRequestCallback{0};
  std::atomic<bool> _completionProbeRequested{false};
  std::atomic<bool> _completionCallbackReceived{false};
  std::atomic<bool> _completionCallbackOnRenderThread{false};
  std::atomic<bool> _readbackBytesValid{false};
  std::atomic<bool> _started{false};
  std::atomic<bool> _workerDone{false};
  std::atomic<bool> _mainProcessed{false};
  std::atomic<bool> _mainPrepared{false};
  std::atomic<bool> _workerThreadConfirmed{false};
  std::atomic<bool> _renderThreadConfirmed{false};
  std::atomic<bool> _mainThreadConfirmed{false};
  std::atomic<bool> _uploadSubmitted{false};
  std::atomic<bool> _uploadFailed{false};
  std::atomic<bool> _retireRequested{false};
  std::atomic<bool> _retired{false};
  std::atomic<bool> _shuttingDown{false};
};

} // namespace godot
