#pragma once

#include <cstdint>
#include <mutex>
#include <string>

namespace gdgs::bridge_spike {

struct RenderReadyTicketSnapshot {
  uint64_t generation = 0;
  bool active = false;
  bool decoded = false;
  bool mainPrepared = false;
  bool uploadSubmitted = false;
  bool gpuCompletionObserved = false;
  bool renderReady = false;
  bool replacementCommitted = false;
  bool failed = false;
  bool cancelled = false;
  bool unloaded = false;
  bool sceneExited = false;
  bool processShutdown = false;
  bool retired = false;
  bool ancestorDisplayable = true;
  bool childDisplayable = false;
  bool completionProofBytesValid = false;
  uint64_t ignoredCompletions = 0;
  uint64_t uploadSubmitCallback = 0;
  uint64_t completionCallback = 0;
  uint64_t commitCallback = 0;
  std::string terminalReason;
};

class RenderReadyTicket final {
public:
  void reset(uint64_t generation, bool ancestorAvailable = true);
  bool markDecoded(uint64_t generation);
  bool markMainPrepared(uint64_t generation);
  bool markUploadSubmitted(uint64_t generation, uint64_t callbackIndex);
  bool markGpuCompletion(
      uint64_t generation,
      uint64_t callbackIndex,
      bool proofBytesValid);
  bool commitReplacementAtFrameBoundary(
      uint64_t generation,
      uint64_t callbackIndex);
  bool fail(uint64_t generation, std::string reason);
  bool terminate(uint64_t generation, std::string operation);
  bool retire(uint64_t generation);
  RenderReadyTicketSnapshot snapshot() const;

private:
  bool isCurrentLocked(uint64_t generation) const noexcept;
  bool isTerminalLocked() const noexcept;

  mutable std::mutex _mutex;
  RenderReadyTicketSnapshot _state;
};

} // namespace gdgs::bridge_spike
