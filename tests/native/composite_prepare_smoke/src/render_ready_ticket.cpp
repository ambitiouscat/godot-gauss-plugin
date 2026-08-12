#include "render_ready_ticket.h"

#include <utility>

namespace gdgs::bridge_spike {

void RenderReadyTicket::reset(
    uint64_t generation,
    bool ancestorAvailable) {
  std::scoped_lock lock(_mutex);
  _state = {};
  _state.generation = generation;
  _state.active = true;
  _state.ancestorDisplayable = ancestorAvailable;
}

bool RenderReadyTicket::isCurrentLocked(uint64_t generation) const noexcept {
  return _state.active && _state.generation == generation;
}

bool RenderReadyTicket::isTerminalLocked() const noexcept {
  return _state.failed || _state.cancelled || _state.unloaded ||
         _state.sceneExited || _state.processShutdown || _state.retired;
}

bool RenderReadyTicket::markDecoded(uint64_t generation) {
  std::scoped_lock lock(_mutex);
  if (!isCurrentLocked(generation) || isTerminalLocked()) {
    return false;
  }
  _state.decoded = true;
  return true;
}

bool RenderReadyTicket::markMainPrepared(uint64_t generation) {
  std::scoped_lock lock(_mutex);
  if (!isCurrentLocked(generation) || isTerminalLocked() ||
      !_state.decoded) {
    return false;
  }
  _state.mainPrepared = true;
  return true;
}

bool RenderReadyTicket::markUploadSubmitted(
    uint64_t generation,
    uint64_t callbackIndex) {
  std::scoped_lock lock(_mutex);
  if (!isCurrentLocked(generation) || isTerminalLocked() ||
      !_state.mainPrepared) {
    return false;
  }
  _state.uploadSubmitted = true;
  _state.uploadSubmitCallback = callbackIndex;
  return true;
}

bool RenderReadyTicket::markGpuCompletion(
    uint64_t generation,
    uint64_t callbackIndex,
  bool proofBytesValid) {
  std::scoped_lock lock(_mutex);
  if (!isCurrentLocked(generation)) {
    ++_state.ignoredCompletions;
    return false;
  }
  _state.completionCallback = callbackIndex;
  if (isTerminalLocked() || !_state.uploadSubmitted) {
    ++_state.ignoredCompletions;
    return false;
  }
  _state.completionProofBytesValid = proofBytesValid;
  if (!proofBytesValid) {
    _state.failed = true;
    _state.terminalReason = "GDGS_RENDER_READY_PROOF_BYTES_MISMATCH";
    return false;
  }
  _state.gpuCompletionObserved = true;
  _state.renderReady = true;
  return true;
}

bool RenderReadyTicket::commitReplacementAtFrameBoundary(
    uint64_t generation,
    uint64_t callbackIndex) {
  std::scoped_lock lock(_mutex);
  if (!isCurrentLocked(generation) || isTerminalLocked() ||
      !_state.renderReady || _state.replacementCommitted) {
    return false;
  }
  _state.replacementCommitted = true;
  _state.commitCallback = callbackIndex;
  _state.ancestorDisplayable = false;
  _state.childDisplayable = true;
  return true;
}

bool RenderReadyTicket::fail(uint64_t generation, std::string reason) {
  std::scoped_lock lock(_mutex);
  if (!isCurrentLocked(generation) || isTerminalLocked()) {
    return false;
  }
  _state.failed = true;
  _state.renderReady = false;
  _state.replacementCommitted = false;
  _state.ancestorDisplayable = true;
  _state.childDisplayable = false;
  _state.terminalReason = std::move(reason);
  return true;
}

bool RenderReadyTicket::terminate(
    uint64_t generation,
    std::string operation) {
  std::scoped_lock lock(_mutex);
  if (!isCurrentLocked(generation) || isTerminalLocked()) {
    return false;
  }
  if (operation == "cancel") {
    _state.cancelled = true;
  } else if (operation == "unload") {
    _state.unloaded = true;
  } else if (operation == "scene_exit") {
    _state.sceneExited = true;
  } else if (operation == "process_shutdown") {
    _state.processShutdown = true;
  } else {
    return false;
  }
  _state.renderReady = false;
  _state.replacementCommitted = false;
  _state.ancestorDisplayable = true;
  _state.childDisplayable = false;
  _state.terminalReason = std::move(operation);
  return true;
}

bool RenderReadyTicket::retire(uint64_t generation) {
  std::scoped_lock lock(_mutex);
  if (!isCurrentLocked(generation) || _state.retired) {
    return false;
  }
  _state.retired = true;
  _state.renderReady = false;
  _state.replacementCommitted = false;
  _state.ancestorDisplayable = true;
  _state.childDisplayable = false;
  if (_state.terminalReason.empty()) {
    _state.terminalReason = "retired";
  }
  return true;
}

RenderReadyTicketSnapshot RenderReadyTicket::snapshot() const {
  std::scoped_lock lock(_mutex);
  return _state;
}

} // namespace gdgs::bridge_spike
