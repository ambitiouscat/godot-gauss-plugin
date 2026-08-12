#pragma once

#include <Cesium3DTilesContent/GltfConverters.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace gdgs::bridge_spike {

inline constexpr const char* PLY_BRIDGE_PROFILE =
    "gdgs-graphdeco-ply-khr-candidate-spike-v1";
inline constexpr uint64_t MAX_PLY_POINTS = 4'000'000;

struct PlyConversionMetrics {
  bool success = false;
  uint64_t inputBytes = 0;
  uint64_t inputSpanAcquisitions = 0;
  uint64_t headerBytesRead = 0;
  uint64_t payloadBytesRead = 0;
  uint64_t scalarReads = 0;
  uint64_t scalarCopyBytes = 0;
  uint64_t wholePayloadCopies = 0;
  uint64_t outputPayloadBytes = 0;
  uint64_t outputWriteOperations = 0;
  uint64_t outputWriteBytes = 0;
  uint64_t outputAllocations = 0;
  uint64_t converterLocalModelMoves = 0;
  uint64_t modelMetadataBytesEstimate = 0;
  uint64_t modelBytes = 0;
  uint64_t peakOwnedCpuBytesEstimate = 0;
  uint64_t peakReferencedCpuBytesEstimate = 0;
  uint64_t conversionMicroseconds = 0;
  uint64_t pointCount = 0;
  uint64_t propertyCount = 0;
  uint32_t shDegree = 0;
};

struct PlyPreflightResult {
  bool success = false;
  uint64_t inputBytes = 0;
  uint64_t headerBytes = 0;
  uint64_t payloadBytes = 0;
  uint64_t pointCount = 0;
  uint64_t propertyCount = 0;
  uint32_t shDegree = 0;
  std::string diagnostic;
};

enum class RegistrationStatus {
  Registered,
  AlreadyRegistered,
  Conflict,
};

struct RegistrationResult {
  RegistrationStatus status;
  std::string message;
};

RegistrationResult registerGraphdecoPlyConverters();

PlyPreflightResult
preflightGraphdecoPly(const std::span<const std::byte>& content);

CesiumAsync::Future<Cesium3DTilesContent::GltfConverterResult>
convertGraphdecoPly(
    const std::span<const std::byte>& content,
    const CesiumGltfReader::GltfReaderOptions& options,
    const Cesium3DTilesContent::AssetFetcher& assetFetcher);

const PlyConversionMetrics& getLastPlyConversionMetrics() noexcept;
const char* registrationStatusName(RegistrationStatus status) noexcept;

} // namespace gdgs::bridge_spike
