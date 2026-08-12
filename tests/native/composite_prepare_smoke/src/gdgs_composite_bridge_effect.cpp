#include "gdgs_composite_bridge_effect.h"

#include "register_types.h"

#include <Cesium3DTilesContent/GltfConverterResult.h>
#include <Cesium3DTilesContent/GltfConverters.h>
#include <Cesium3DTilesSelection/TileLoadResult.h>
#include <CesiumAsync/AsyncSystem.h>
#include <CesiumAsync/ITaskProcessor.h>
#include <CesiumGeometry/Axis.h>
#include <CesiumGltf/Accessor.h>
#include <CesiumGltf/Buffer.h>
#include <CesiumGltf/BufferView.h>
#include <CesiumGltf/Mesh.h>
#include <CesiumGltf/MeshPrimitive.h>
#include <CesiumGltf/Model.h>
#include <CesiumGltfReader/GltfReader.h>

#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/thread.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/packed_vector3_array.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace godot {
namespace {

uint64_t nowMicros() noexcept {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

class InlineTaskProcessor final : public CesiumAsync::ITaskProcessor {
public:
  void startTask(std::function<void()> task) override { task(); }
};

std::vector<std::byte> readBytes(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input) {
    return {};
  }
  const std::streamsize size = input.tellg();
  if (size <= 0 || size > 64 * 1024 * 1024) {
    return {};
  }
  input.seekg(0, std::ios::beg);
  std::vector<std::byte> bytes(static_cast<size_t>(size));
  input.read(reinterpret_cast<char*>(bytes.data()), size);
  return input ? std::move(bytes) : std::vector<std::byte>{};
}

uint64_t modelPayloadBytes(const CesiumGltf::Model& model) noexcept {
  uint64_t total = 0;
  for (const CesiumGltf::Buffer& buffer : model.buffers) {
    const uint64_t bytes = static_cast<uint64_t>(buffer.cesium.data.size());
    if (bytes > std::numeric_limits<uint64_t>::max() - total) {
      return std::numeric_limits<uint64_t>::max();
    }
    total += bytes;
  }
  return total;
}

std::string lowerExtension(const std::string& path) {
  std::string extension = std::filesystem::path(path).extension().string();
  std::ranges::transform(
      extension,
      extension.begin(),
      [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
  return extension;
}

CesiumGltfReader::GltfReaderOptions makeFocusedReaderOptions() {
  CesiumGltfReader::GltfReaderOptions options;
  options.decodeDataUrls = false;
  options.decodeEmbeddedImages = false;
  options.resolveExternalImages = false;
  options.decodeDraco = false;
  options.decodeMeshOptData = false;
  options.decodeSpz = false;
  options.dequantizeMeshData = false;
  options.applyTextureTransform = false;
  options.resolveExternalStructuralMetadata = false;
  return options;
}

bool extractPositions(
    const CesiumGltf::Model& model,
    std::vector<float>& positions,
    std::string& error) {
  if (model.meshes.size() != 1 || model.meshes[0].primitives.size() != 1) {
    error = "GDGS_BRIDGE_GLTF_PRIMITIVE_COUNT";
    return false;
  }
  const CesiumGltf::MeshPrimitive& primitive =
      model.meshes[0].primitives[0];
  const auto positionAttribute = primitive.attributes.find("POSITION");
  if (positionAttribute == primitive.attributes.end() ||
      positionAttribute->second < 0 ||
      static_cast<size_t>(positionAttribute->second) >= model.accessors.size()) {
    error = "GDGS_BRIDGE_GLTF_POSITION_MISSING";
    return false;
  }
  const CesiumGltf::Accessor& accessor =
      model.accessors[static_cast<size_t>(positionAttribute->second)];
  if (accessor.componentType !=
          CesiumGltf::Accessor::ComponentType::FLOAT ||
      accessor.type != CesiumGltf::Accessor::Type::VEC3 ||
      accessor.count <= 0 || accessor.count > 1'000'000 ||
      accessor.bufferView < 0 || accessor.byteOffset < 0 ||
      static_cast<size_t>(accessor.bufferView) >= model.bufferViews.size()) {
    error = "GDGS_BRIDGE_GLTF_POSITION_ACCESSOR";
    return false;
  }
  const CesiumGltf::BufferView& view =
      model.bufferViews[static_cast<size_t>(accessor.bufferView)];
  if (view.buffer < 0 || view.byteOffset < 0 || view.byteLength < 0 ||
      static_cast<size_t>(view.buffer) >= model.buffers.size()) {
    error = "GDGS_BRIDGE_GLTF_POSITION_VIEW";
    return false;
  }
  constexpr uint64_t elementBytes = sizeof(float) * 3;
  const uint64_t stride = view.byteStride
                              ? static_cast<uint64_t>(*view.byteStride)
                              : elementBytes;
  if ((view.byteStride && (*view.byteStride < 0 || stride < elementBytes)) ||
      stride > 4096) {
    error = "GDGS_BRIDGE_GLTF_POSITION_STRIDE";
    return false;
  }
  const uint64_t viewOffset = static_cast<uint64_t>(view.byteOffset);
  const uint64_t accessorOffset = static_cast<uint64_t>(accessor.byteOffset);
  const uint64_t count = static_cast<uint64_t>(accessor.count);
  if (count - 1 > (UINT64_MAX - elementBytes) / stride ||
      viewOffset > UINT64_MAX - accessorOffset) {
    error = "GDGS_BRIDGE_GLTF_POSITION_OVERFLOW";
    return false;
  }
  const uint64_t span = (count - 1) * stride + elementBytes;
  const uint64_t start = viewOffset + accessorOffset;
  const std::vector<std::byte>& buffer =
      model.buffers[static_cast<size_t>(view.buffer)].cesium.data;
  if (start > buffer.size() || span > buffer.size() - start ||
      accessorOffset > static_cast<uint64_t>(view.byteLength) ||
      span > static_cast<uint64_t>(view.byteLength) - accessorOffset) {
    error = "GDGS_BRIDGE_GLTF_POSITION_BOUNDS";
    return false;
  }
  positions.resize(static_cast<size_t>(count) * 3);
  for (uint64_t i = 0; i < count; ++i) {
    float xyz[3];
    std::memcpy(xyz, buffer.data() + start + i * stride, elementBytes);
    if (!std::isfinite(xyz[0]) || !std::isfinite(xyz[1]) ||
        !std::isfinite(xyz[2])) {
      error = "GDGS_BRIDGE_GLTF_POSITION_NONFINITE";
      return false;
    }
    positions[static_cast<size_t>(i) * 3] = xyz[0];
    positions[static_cast<size_t>(i) * 3 + 1] = xyz[1];
    positions[static_cast<size_t>(i) * 3 + 2] = xyz[2];
  }
  return true;
}

} // namespace

GdgsCompositeBridgeEffect::GdgsCompositeBridgeEffect()
    : _composite(std::make_unique<
                 gdgs::bridge_spike::CompositePrepareRendererResources>()) {
  set_effect_callback_type(EFFECT_CALLBACK_TYPE_POST_OPAQUE);
  set_enabled(true);
}

GdgsCompositeBridgeEffect::~GdgsCompositeBridgeEffect() {
  _shuttingDown.store(true, std::memory_order_release);
  _composite->beginShutdown();
  _ticket.terminate(_generation, "process_shutdown");
  if (_worker.joinable()) {
    _worker.join();
  }
  std::scoped_lock lock(_stateMutex);
  if (_workerResult.pLoadPayload != nullptr) {
    _composite->freeForTest(_workerResult.pLoadPayload, nullptr);
    _workerResult.pLoadPayload = nullptr;
  }
  if (_pRenderPayload != nullptr) {
    _composite->freeForTest(nullptr, _pRenderPayload);
    _pRenderPayload = nullptr;
  }
}

void GdgsCompositeBridgeEffect::_bind_methods() {
  ClassDB::bind_method(
      D_METHOD(
          "configure_test_scenario",
          "scenario",
          "completion_probe_delay_callbacks"),
      &GdgsCompositeBridgeEffect::configure_test_scenario);
  ClassDB::bind_method(
      D_METHOD("start_content", "source_path", "generation"),
      &GdgsCompositeBridgeEffect::start_content);
  ClassDB::bind_method(
      D_METHOD("start_glb", "source_path", "generation"),
      &GdgsCompositeBridgeEffect::start_glb);
  ClassDB::bind_method(
      D_METHOD("pump_main_thread"),
      &GdgsCompositeBridgeEffect::pump_main_thread);
  ClassDB::bind_method(
      D_METHOD("get_mesh"), &GdgsCompositeBridgeEffect::get_mesh);
  ClassDB::bind_method(
      D_METHOD("get_bridge_state"),
      &GdgsCompositeBridgeEffect::get_bridge_state);
  ClassDB::bind_method(
      D_METHOD("get_lifetime_policy_state"),
      &GdgsCompositeBridgeEffect::get_lifetime_policy_state);
  ClassDB::bind_method(
      D_METHOD("request_retire"), &GdgsCompositeBridgeEffect::request_retire);
  ClassDB::bind_method(
      D_METHOD("request_content_operation", "generation", "operation"),
      &GdgsCompositeBridgeEffect::request_content_operation);
  ClassDB::bind_method(
      D_METHOD("request_feature_disable"),
      &GdgsCompositeBridgeEffect::request_feature_disable);
  ClassDB::bind_method(
      D_METHOD("request_in_process_unload", "operation"),
      &GdgsCompositeBridgeEffect::request_in_process_unload);
}

bool GdgsCompositeBridgeEffect::configure_test_scenario(
    const String& scenario,
    int64_t completionProbeDelayCallbacks) {
  if (_started.load(std::memory_order_acquire) ||
      completionProbeDelayCallbacks < 0 ||
      completionProbeDelayCallbacks > 120 ||
      (scenario != "success" && scenario != "upload_failure")) {
    return false;
  }
  const CharString scenarioUtf8 = scenario.utf8();
  _testScenario.assign(
      scenarioUtf8.get_data(),
      static_cast<size_t>(scenarioUtf8.length()));
  _completionProbeDelayCallbacks.store(
      static_cast<uint64_t>(completionProbeDelayCallbacks),
      std::memory_order_release);
  return true;
}

bool GdgsCompositeBridgeEffect::start_content(
    const String& sourcePath,
    int64_t generation) {
  if (generation < 0 || sourcePath.is_empty() ||
      !gdgs_composite_bridge_feature_enabled() ||
      _shuttingDown.load(std::memory_order_acquire) ||
      _started.exchange(true, std::memory_order_acq_rel)) {
    return false;
  }
  _generation = static_cast<uint64_t>(generation);
  _ticket.reset(_generation, true);
  const CharString sourceUtf8 = sourcePath.utf8();
  std::string nativePath(sourceUtf8.get_data(), sourceUtf8.length());
  _worker = std::thread(
      &GdgsCompositeBridgeEffect::runWorker,
      this,
      std::move(nativePath),
      _generation);
  return true;
}

bool GdgsCompositeBridgeEffect::start_glb(
    const String& sourcePath,
    int64_t generation) {
  return start_content(sourcePath, generation);
}

void GdgsCompositeBridgeEffect::runWorker(
    std::string sourcePath,
    uint64_t generation) noexcept {
  _workerThreadConfirmed.store(
      !Thread::is_main_thread(), std::memory_order_release);
  WorkerResult result;
  try {
    const uint64_t readStarted = nowMicros();
    const std::vector<std::byte> bytes = readBytes(sourcePath);
    result.readMicros = nowMicros() - readStarted;
    result.sourceBytes = static_cast<uint64_t>(bytes.size());
    if (bytes.empty()) {
      result.error = "GDGS_BRIDGE_GLTF_READ";
    } else {
      auto processor = std::make_shared<InlineTaskProcessor>();
      CesiumAsync::AsyncSystem asyncSystem(processor);
      std::optional<CesiumGltf::Model> model;
      const uint64_t decodeStarted = nowMicros();
      if (lowerExtension(sourcePath) == ".ply") {
        Cesium3DTilesContent::AssetFetcher fetcher(
            asyncSystem,
            nullptr,
            "",
            glm::dmat4(1.0),
            {},
            CesiumGeometry::Axis::Y);
        Cesium3DTilesContent::GltfConverterResult conversion =
            Cesium3DTilesContent::GltfConverters::convert(
                sourcePath,
                bytes,
                makeFocusedReaderOptions(),
                fetcher)
                .wait();
        if (conversion.model && conversion.errors.errors.empty()) {
          model = std::move(conversion.model);
        } else {
          result.error = "GDGS_BRIDGE_PLY_CONVERT";
        }
      } else {
        CesiumGltfReader::GltfReader reader;
        CesiumGltfReader::GltfReaderResult readResult =
            reader.readGltf(bytes, makeFocusedReaderOptions());
        if (readResult.model && readResult.errors.empty()) {
          model = std::move(readResult.model);
        } else {
          result.error = "GDGS_BRIDGE_GLTF_DECODE";
        }
      }
      result.decodeMicros = nowMicros() - decodeStarted;
      if (model) {
        _ticket.markDecoded(generation);
        result.modelPayloadBytes = modelPayloadBytes(*model);
      }
      if (model &&
          extractPositions(*model, result.positions, result.error)) {
        result.positionBytes = static_cast<uint64_t>(
            result.positions.size() * sizeof(float));
        const uint64_t knownModelAndPositions =
            result.modelPayloadBytes >
                    std::numeric_limits<uint64_t>::max() -
                        result.positionBytes
                ? std::numeric_limits<uint64_t>::max()
                : result.modelPayloadBytes + result.positionBytes;
        result.trackedCpuPeakBytes =
            result.sourceBytes >
                    std::numeric_limits<uint64_t>::max() -
                        knownModelAndPositions
                ? std::numeric_limits<uint64_t>::max()
                : result.sourceBytes + knownModelAndPositions;
        Cesium3DTilesSelection::TileLoadResult tileResult;
        tileResult.contentKind = std::move(*model);
        tileResult.state =
            Cesium3DTilesSelection::TileLoadResultState::Success;
        const uint64_t prepareStarted = nowMicros();
        Cesium3DTilesSelection::TileLoadResultAndRenderResources prepared =
            _composite
                ->prepareInLoadThread(
                    asyncSystem,
                    std::move(tileResult),
                    glm::dmat4(1.0),
                    std::any(generation))
                .wait();
        result.loadPrepareMicros = nowMicros() - prepareStarted;
        result.pLoadPayload = prepared.pRenderResources;
        result.loadSnapshot = _composite->snapshot(result.pLoadPayload);
        result.contentKind =
            result.loadSnapshot.ownerToken == "gdgs.gaussian.factory.v1"
                ? "gaussian"
                : "mesh";
        result.ok =
            prepared.result.state ==
                Cesium3DTilesSelection::TileLoadResultState::Success &&
            result.pLoadPayload != nullptr && result.loadSnapshot.valid;
        if (!result.ok) {
          result.error = _composite->lastError();
        }
      }
    }
  } catch (...) {
    result.error = "GDGS_BRIDGE_WORKER_EXCEPTION";
  }
  if (!result.ok) {
    _ticket.fail(
        generation,
        result.error.empty() ? "GDGS_BRIDGE_WORKER_FAILED" : result.error);
  }
  {
    std::scoped_lock lock(_stateMutex);
    _workerResult = std::move(result);
  }
  _workerDone.store(true, std::memory_order_release);
}

bool GdgsCompositeBridgeEffect::pump_main_thread() {
  if (!_workerDone.load(std::memory_order_acquire) ||
      _mainProcessed.exchange(true, std::memory_order_acq_rel)) {
    return _mainPrepared.load(std::memory_order_acquire);
  }
  if (_worker.joinable()) {
    _worker.join();
  }
  _mainThreadConfirmed.store(
      Thread::is_main_thread(), std::memory_order_release);

  const uint64_t prepareStarted = nowMicros();
  std::scoped_lock lock(_stateMutex);
  if (!_workerResult.ok || _workerResult.pLoadPayload == nullptr) {
    _bridgeError = _workerResult.error;
    return false;
  }
  _pRenderPayload =
      _composite->prepareInMainThreadForTest(_workerResult.pLoadPayload);
  _workerResult.pLoadPayload = nullptr;
  _mainSnapshot = _composite->snapshot(_pRenderPayload);
  if (_pRenderPayload == nullptr || !_mainSnapshot.valid) {
    _bridgeError = _composite->lastError();
    return false;
  }

  _positions = std::move(_workerResult.positions);
  _contentKind = _workerResult.contentKind;
  PackedVector3Array vertices;
  vertices.resize(static_cast<int64_t>(_positions.size() / 3));
  Vector3* vertexData = vertices.ptrw();
  for (int64_t i = 0; i < vertices.size(); ++i) {
    vertexData[i] = Vector3(
        _positions[static_cast<size_t>(i) * 3],
        _positions[static_cast<size_t>(i) * 3 + 1],
        _positions[static_cast<size_t>(i) * 3 + 2]);
  }
  Array arrays;
  arrays.resize(Mesh::ARRAY_MAX);
  arrays[Mesh::ARRAY_VERTEX] = vertices;
  _mesh.instantiate();
  _mesh->add_surface_from_arrays(
      _contentKind == "gaussian" ? Mesh::PRIMITIVE_POINTS
                                 : Mesh::PRIMITIVE_TRIANGLES,
      arrays);
  _mainPrepareMicros = nowMicros() - prepareStarted;
  if (!_ticket.markMainPrepared(_generation)) {
    _bridgeError = "GDGS_RENDER_READY_MAIN_TICKET_REJECTED";
    return false;
  }
  _mainPrepared.store(true, std::memory_order_release);
  return true;
}

Ref<ArrayMesh> GdgsCompositeBridgeEffect::get_mesh() const { return _mesh; }

void GdgsCompositeBridgeEffect::_render_callback(
    int32_t,
    RenderData*) {
  const uint64_t callbackIndex =
      _callbackCount.fetch_add(1, std::memory_order_acq_rel) + 1;
  RenderingServer* server = RenderingServer::get_singleton();
  RenderingDevice* device =
      server == nullptr ? nullptr : server->get_rendering_device();
  _renderThreadConfirmed.store(
      server != nullptr && server->is_on_render_thread(),
      std::memory_order_release);

  if (_mainPrepared.load(std::memory_order_acquire) &&
      !_uploadSubmitted.load(std::memory_order_acquire) &&
      !_uploadFailed.load(std::memory_order_acquire)) {
    std::scoped_lock lock(_stateMutex);
    if (device == nullptr || _pRenderPayload == nullptr ||
        !_composite->prepareInRenderThreadForTest(_pRenderPayload)) {
      _bridgeError = device == nullptr ? "GDGS_BRIDGE_RD_UNAVAILABLE"
                                       : _composite->lastError();
      _ticket.fail(_generation, _bridgeError);
      _uploadFailed.store(true, std::memory_order_release);
    } else {
      const uint64_t uploadStarted = nowMicros();
      _renderSnapshot = _composite->snapshot(_pRenderPayload);
      if (_testScenario == "upload_failure") {
        _bridgeError = "GDGS_BRIDGE_TEST_UPLOAD_FAILURE";
        _ticket.fail(_generation, _bridgeError);
        _uploadFailed.store(true, std::memory_order_release);
      } else {
        const size_t uploadByteCount = _positions.size() * sizeof(float);
        if (uploadByteCount > std::numeric_limits<uint32_t>::max() ||
            uploadByteCount >
                static_cast<size_t>(std::numeric_limits<int64_t>::max())) {
          _bridgeError = "GDGS_BRIDGE_RD_BUFFER_SIZE";
          _ticket.fail(_generation, _bridgeError);
          _uploadFailed.store(true, std::memory_order_release);
        } else {
          PackedByteArray upload;
          upload.resize(static_cast<int64_t>(uploadByteCount));
          std::memcpy(upload.ptrw(), _positions.data(), uploadByteCount);
          _storageBuffer = device->storage_buffer_create(
              static_cast<uint32_t>(uploadByteCount), upload);
        }
        if (!_uploadFailed.load(std::memory_order_acquire) &&
            !_storageBuffer.is_valid()) {
          _bridgeError = "GDGS_BRIDGE_RD_BUFFER_CREATE";
          _ticket.fail(_generation, _bridgeError);
          _uploadFailed.store(true, std::memory_order_release);
        } else if (!_uploadFailed.load(std::memory_order_acquire)) {
          _uploadBytes = static_cast<uint64_t>(uploadByteCount);
          _trackedStagingPeakBytes = _uploadBytes;
          _uploadSubmittedAtMicros = nowMicros();
          _uploadSubmitMicros = _uploadSubmittedAtMicros - uploadStarted;
          if (!_ticket.markUploadSubmitted(_generation, callbackIndex)) {
            _bridgeError = "GDGS_RENDER_READY_UPLOAD_TICKET_REJECTED";
            _ticket.fail(_generation, _bridgeError);
            _uploadFailed.store(true, std::memory_order_release);
          } else {
            _uploadSubmitted.store(true, std::memory_order_release);
          }
        }
      }
    }
  }

  if (_uploadSubmitted.load(std::memory_order_acquire) &&
      !_completionProbeRequested.load(std::memory_order_acquire) &&
      !_uploadFailed.load(std::memory_order_acquire)) {
    const gdgs::bridge_spike::RenderReadyTicketSnapshot ticket =
        _ticket.snapshot();
    const uint64_t delay =
        _completionProbeDelayCallbacks.load(std::memory_order_acquire);
    if (!ticket.failed && !ticket.cancelled && !ticket.unloaded &&
        !ticket.sceneExited && !ticket.processShutdown && !ticket.retired &&
        callbackIndex >= ticket.uploadSubmitCallback &&
        callbackIndex - ticket.uploadSubmitCallback >= delay) {
      std::scoped_lock lock(_stateMutex);
      const Callable callback =
          callable_mp(
              this,
              &GdgsCompositeBridgeEffect::onUploadReadback)
              .bind(static_cast<int64_t>(_generation));
      const Error readbackError =
          device == nullptr
              ? ERR_UNAVAILABLE
              : device->buffer_get_data_async(
                    _storageBuffer,
                    callback,
                    0,
                    static_cast<uint32_t>(_uploadBytes));
      if (readbackError != OK) {
        _bridgeError = "GDGS_RENDER_READY_ASYNC_READBACK_REQUEST";
        _ticket.fail(_generation, _bridgeError);
        _uploadFailed.store(true, std::memory_order_release);
      } else {
        _completionProbeRequestCallback.store(
            callbackIndex, std::memory_order_release);
        _completionProbeRequested.store(true, std::memory_order_release);
      }
    }
  }

  const gdgs::bridge_spike::RenderReadyTicketSnapshot readyTicket =
      _ticket.snapshot();
  if (readyTicket.renderReady && !readyTicket.replacementCommitted) {
    _ticket.commitReplacementAtFrameBoundary(_generation, callbackIndex);
  }

  if (_retireRequested.load(std::memory_order_acquire) &&
      (_uploadSubmitted.load(std::memory_order_acquire) ||
       _uploadFailed.load(std::memory_order_acquire)) &&
      !_retired.load(std::memory_order_acquire)) {
    std::scoped_lock lock(_stateMutex);
    if (device != nullptr && _storageBuffer.is_valid()) {
      device->free_rid(_storageBuffer);
      _storageBuffer = RID();
    }
    if (_pRenderPayload != nullptr) {
      _composite->freeForTest(nullptr, _pRenderPayload);
      _pRenderPayload = nullptr;
    }
    _ticket.retire(_generation);
    if (_operationRequestedAtMicros != 0) {
      _operationLatencyMicros = nowMicros() - _operationRequestedAtMicros;
    }
    _retired.store(true, std::memory_order_release);
  }
}

void GdgsCompositeBridgeEffect::onUploadReadback(
    const PackedByteArray& data,
    int64_t generation) {
  _completionCallbackReceived.store(true, std::memory_order_release);
  RenderingServer* server = RenderingServer::get_singleton();
  _completionCallbackOnRenderThread.store(
      server != nullptr && server->is_on_render_thread(),
      std::memory_order_release);
  const uint64_t callbackIndex =
      _callbackCount.load(std::memory_order_acquire);
  std::scoped_lock lock(_stateMutex);
  const bool generationValid = generation >= 0;
  const bool sizeValid =
      generationValid && static_cast<uint64_t>(data.size()) == _uploadBytes;
  const bool bytesValid =
      sizeValid && _uploadBytes == _positions.size() * sizeof(float) &&
      (_uploadBytes == 0 ||
       std::memcmp(
           data.ptr(),
           _positions.data(),
           static_cast<size_t>(_uploadBytes)) == 0);
  _readbackBytesValid.store(bytesValid, std::memory_order_release);
  if (_uploadSubmittedAtMicros != 0) {
    _completionLatencyMicros = nowMicros() - _uploadSubmittedAtMicros;
  }
  const bool accepted =
      _ticket.markGpuCompletion(
          generationValid ? static_cast<uint64_t>(generation)
                          : std::numeric_limits<uint64_t>::max(),
          callbackIndex,
          bytesValid);
  if (!accepted && !bytesValid) {
    _bridgeError = "GDGS_RENDER_READY_PROOF_BYTES_MISMATCH";
    _uploadFailed.store(true, std::memory_order_release);
  }
}

Dictionary GdgsCompositeBridgeEffect::get_bridge_state() const {
  std::scoped_lock lock(_stateMutex);
  const gdgs::bridge_spike::CompositePrepareCounters counters =
      _composite->counters();
  const gdgs::bridge_spike::RenderReadyTicketSnapshot ticket =
      _ticket.snapshot();
  Dictionary state;
  state["started"] = _started.load(std::memory_order_acquire);
  state["worker_done"] = _workerDone.load(std::memory_order_acquire);
  state["main_processed"] = _mainProcessed.load(std::memory_order_acquire);
  state["main_prepared"] = _mainPrepared.load(std::memory_order_acquire);
  state["worker_thread_confirmed"] =
      _workerThreadConfirmed.load(std::memory_order_acquire);
  state["main_thread_confirmed"] =
      _mainThreadConfirmed.load(std::memory_order_acquire);
  state["render_thread_confirmed"] =
      _renderThreadConfirmed.load(std::memory_order_acquire);
  state["upload_submitted"] =
      _uploadSubmitted.load(std::memory_order_acquire);
  state["upload_failed"] = _uploadFailed.load(std::memory_order_acquire);
  state["completion_primitive"] =
      "RenderingDevice.buffer_get_data_async/frame_fence";
  state["completion_probe_requested"] =
      _completionProbeRequested.load(std::memory_order_acquire);
  state["completion_probe_delay_callbacks"] = static_cast<int64_t>(
      _completionProbeDelayCallbacks.load(std::memory_order_acquire));
  state["completion_probe_request_callback"] = static_cast<int64_t>(
      _completionProbeRequestCallback.load(std::memory_order_acquire));
  state["completion_callback_received"] =
      _completionCallbackReceived.load(std::memory_order_acquire);
  state["completion_callback_on_render_thread"] =
      _completionCallbackOnRenderThread.load(std::memory_order_acquire);
  state["completion_proof_bytes_valid"] =
      _readbackBytesValid.load(std::memory_order_acquire);
  state["retire_requested"] =
      _retireRequested.load(std::memory_order_acquire);
  state["retired"] = _retired.load(std::memory_order_acquire);
  state["generation"] = static_cast<int64_t>(_generation);
  state["callback_count"] =
      static_cast<int64_t>(_callbackCount.load(std::memory_order_acquire));
  state["upload_bytes"] = static_cast<int64_t>(_uploadBytes);
  state["content_kind"] = String::utf8(_contentKind.c_str());
  state["test_scenario"] = String::utf8(_testScenario.c_str());
  state["load_owner"] = String::utf8(_workerResult.loadSnapshot.ownerToken.c_str());
  state["main_owner"] = String::utf8(_mainSnapshot.ownerToken.c_str());
  state["render_owner"] = String::utf8(_renderSnapshot.ownerToken.c_str());
  state["load_stage"] = String::utf8(_workerResult.loadSnapshot.stage.c_str());
  state["main_stage"] = String::utf8(_mainSnapshot.stage.c_str());
  state["render_stage"] = String::utf8(_renderSnapshot.stage.c_str());
  state["error"] = String::utf8(_bridgeError.c_str());
  state["load_calls"] = static_cast<int64_t>(counters.loadCalls);
  state["main_calls"] = static_cast<int64_t>(counters.mainCalls);
  state["render_calls"] = static_cast<int64_t>(counters.renderCalls);
  state["load_frees"] = static_cast<int64_t>(counters.loadFrees);
  state["main_frees"] = static_cast<int64_t>(counters.mainFrees);
  state["render_frees"] = static_cast<int64_t>(counters.renderFrees);
  state["live_payloads"] = static_cast<int64_t>(counters.livePayloads);
  state["ticket_active"] = ticket.active;
  state["ticket_decoded"] = ticket.decoded;
  state["ticket_main_prepared"] = ticket.mainPrepared;
  state["ticket_upload_submitted"] = ticket.uploadSubmitted;
  state["ticket_gpu_completion_observed"] =
      ticket.gpuCompletionObserved;
  state["ticket_render_ready"] = ticket.renderReady;
  state["ticket_replacement_committed"] = ticket.replacementCommitted;
  state["ticket_failed"] = ticket.failed;
  state["ticket_cancelled"] = ticket.cancelled;
  state["ticket_unloaded"] = ticket.unloaded;
  state["ticket_scene_exited"] = ticket.sceneExited;
  state["ticket_process_shutdown"] = ticket.processShutdown;
  state["ticket_retired"] = ticket.retired;
  state["ancestor_displayable"] = ticket.ancestorDisplayable;
  state["child_displayable"] = ticket.childDisplayable;
  state["ignored_completion_count"] =
      static_cast<int64_t>(ticket.ignoredCompletions);
  state["upload_submit_callback"] =
      static_cast<int64_t>(ticket.uploadSubmitCallback);
  state["completion_callback"] =
      static_cast<int64_t>(ticket.completionCallback);
  state["commit_callback"] = static_cast<int64_t>(ticket.commitCallback);
  state["terminal_reason"] = String::utf8(ticket.terminalReason.c_str());
  state["source_bytes"] =
      static_cast<int64_t>(_workerResult.sourceBytes);
  state["model_payload_bytes"] =
      static_cast<int64_t>(_workerResult.modelPayloadBytes);
  state["position_bytes"] =
      static_cast<int64_t>(_workerResult.positionBytes);
  state["renderer_payload_bytes"] =
      static_cast<int64_t>(_mainSnapshot.rendererPayloadBytes);
  state["tracked_cpu_peak_bytes"] =
      static_cast<int64_t>(_workerResult.trackedCpuPeakBytes);
  state["tracked_gpu_bytes"] = static_cast<int64_t>(_uploadBytes);
  state["tracked_staging_peak_bytes"] =
      static_cast<int64_t>(_trackedStagingPeakBytes);
  state["source_read_copies"] = 1;
  state["model_decode_copy_count"] = -1;
  state["position_extract_copies"] = 1;
  state["upload_cpu_copies"] = 1;
  state["completion_readback_copies"] =
      _completionCallbackReceived.load(std::memory_order_acquire) ? 1 : 0;
  state["read_us"] = static_cast<int64_t>(_workerResult.readMicros);
  state["decode_us"] = static_cast<int64_t>(_workerResult.decodeMicros);
  state["load_prepare_us"] =
      static_cast<int64_t>(_workerResult.loadPrepareMicros);
  state["main_prepare_us"] = static_cast<int64_t>(_mainPrepareMicros);
  state["upload_submit_us"] =
      static_cast<int64_t>(_uploadSubmitMicros);
  state["completion_latency_us"] =
      static_cast<int64_t>(_completionLatencyMicros);
  state["operation_latency_us"] =
      static_cast<int64_t>(_operationLatencyMicros);
  return state;
}

Dictionary GdgsCompositeBridgeEffect::get_lifetime_policy_state() const {
  Dictionary state = gdgs_composite_bridge_lifetime_state();
  const gdgs::bridge_spike::CompositePrepareCounters counters =
      _composite->counters();
  state["instance_live_payloads"] =
      static_cast<int64_t>(counters.livePayloads);
  state["instance_retired"] = _retired.load(std::memory_order_acquire);
  return state;
}

void GdgsCompositeBridgeEffect::request_retire() {
  _retireRequested.store(true, std::memory_order_release);
}

String GdgsCompositeBridgeEffect::request_content_operation(
    int64_t generation,
    const String& operation) {
  if (generation < 0) {
    return "GDGS_CONTENT_OPERATION_INVALID_GENERATION";
  }
  const CharString operationUtf8 = operation.utf8();
  std::string nativeOperation(
      operationUtf8.get_data(),
      static_cast<size_t>(operationUtf8.length()));
  if (!_ticket.terminate(
          static_cast<uint64_t>(generation), nativeOperation)) {
    return "GDGS_CONTENT_OPERATION_REJECTED";
  }
  if (nativeOperation == "process_shutdown") {
    _shuttingDown.store(true, std::memory_order_release);
    _composite->beginShutdown();
  }
  {
    std::scoped_lock lock(_stateMutex);
    _operationRequestedAtMicros = nowMicros();
  }
  _retireRequested.store(true, std::memory_order_release);
  return "GDGS_CONTENT_OPERATION_ACCEPTED";
}

String GdgsCompositeBridgeEffect::request_feature_disable() {
  const gdgs::bridge_spike::CompositePrepareCounters counters =
      _composite->counters();
  const bool started = _started.load(std::memory_order_acquire);
  const bool retired = _retired.load(std::memory_order_acquire);
  if (counters.livePayloads != 0 || (started && !retired)) {
    return "GDGS_FEATURE_DISABLE_DRAIN_REQUIRED";
  }
  gdgs_composite_bridge_set_feature_enabled(false);
  set_enabled(false);
  return "GDGS_FEATURE_DISABLED_NATIVE_RESTART_REQUIRED";
}

String GdgsCompositeBridgeEffect::request_in_process_unload(
    const String& operation) const {
  if (operation != "native_unload" && operation != "hot_reload") {
    return "GDGS_NATIVE_OPERATION_UNSUPPORTED";
  }
  return "GDGS_NATIVE_RESTART_REQUIRED";
}

} // namespace godot
