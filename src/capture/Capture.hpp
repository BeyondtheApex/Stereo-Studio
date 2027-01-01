#pragma once

#include "../contracts/generated/Cfa.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace studio {

enum class CaptureMode : std::uint8_t { Realtime, Exact };
enum class CaptureResult : std::uint8_t { Accepted, Dropped, Invalid, Closed };
enum class ReadbackGate : std::uint8_t { Realtime, Exact, Saturated, Closed, Oversized };
using CaptureCfa=wire::Cfa;
enum class CaptureEye : std::uint8_t { Left, Right, Mono };

struct CaptureWarmup {
    std::uint32_t width{},height{},layers{2};
    bool depth{};
    std::uint32_t slots{2};                     // Zero disables. Clamped to queue and cache limits.
};

struct CaptureConfig {
    std::filesystem::path directory{"captures"}; // A new take-* subdirectory is always created.
    CaptureMode mode{CaptureMode::Realtime};
    std::uint32_t queueDepth{3};                 // Includes the job being written.
    std::uint64_t maxQueuedBytes{256ull << 20}; // Hard limit on snapshot payload.
    std::uint64_t bytesPerSecond{};             // Optional disk pacing. Zero for unrestricted.
    bool parallelOutputs{true};                // Large frames, up to three extra workers. Pacing forces serial.
    CaptureWarmup warmup{};                    // Optional initial size. Reserve before starting the display clock.
    std::filesystem::path deliveryTrace;         // Optional writer diagnostics, separate from the take.
};

// Linear sRGB/D65 -> simulated R/G/B photosite sensitivities, before per-channel gains.
// Exposure metadata describes the capture. Only exposureEV controls the pixel multiplier.
struct CaptureSensor {
    std::array<float,9> response{1,0,0,0,1,0,0,0,1};
    float fullWellElectrons{};                 // Zero disables the electron model.
    bool shotNoise{};                          // Requires positive fullWellElectrons.
    std::uint32_t iso{};
    double exposureSeconds{};
    float fNumber{};
    float focalLengthMm{};
    bool operator==(const CaptureSensor&) const = default;
};

// Different clocks may have different origins. Never synthesize an unmeasured timestamp.
struct CaptureTiming {
    std::optional<double> inputSeconds;
    std::optional<double> animationSeconds;
    std::optional<double> simulationSeconds;
    std::optional<std::uint64_t> physicsTick;
    std::optional<double> displaySeconds;
    std::optional<std::int64_t> predictedDisplayNs;
    std::optional<double> sampleSeconds;         // Falls back to CaptureFrame::timeSeconds.
};

// Live parameters are snapshotted per submission. Linear EXR never inherits these looks.
struct CaptureOutputs {
    bool exr{true};
    bool dng{true};
    bool preview{true};                        // 8-bit sRGB PNG, independent of the display.
    float exposureEV{0.0f};                    // Stops relative to scene-linear RGB.
    CaptureCfa cfa{CaptureCfa::RGGB};
    std::uint16_t bits{12};                    // 8..16 effective bits in a 16-bit DNG container.
    std::uint16_t blackLevel{64};
    std::uint16_t whiteLevel{};                // 0 derives (1<<bits)-1.
    std::array<float,3> gain{1.f,1.f,1.f};     // Synthetic sensor response, R G B.
    float readNoise{};                         // RMS in code values. Zero is deterministic ideal.
    std::uint32_t seed{};
    CaptureSensor sensor{};
};

// Tightly packed, standard Vulkan forward perspective depth in [0,1].
// The second layer may originate from another camera (e.g. an XR view).
// Missing second projection reuses the first layer's finite metre range.
struct CaptureClip {
    float nearPlane{},farPlane{};
    bool operator==(const CaptureClip&)const=default;
};
struct CaptureVulkanDepth {
    std::span<const float> samples;
    float nearPlane{},farPlane{};
    std::optional<CaptureClip> second;
};

// Times here are absolute. Each tap describes a distinct rendered world snapshot
// contributing to both eyes of the same linear RGB exposure.
struct CaptureTap {
    std::uint64_t frame{},version{},tick{};
    double seconds{},animationSeconds{},weight{};
};

struct CaptureShutter {
    std::uint64_t exposureIndex{};              // Stable across temporal sampling densities.
    double openSeconds{},closeSeconds{};        // Authored offsets from the anchor, in seconds.
    std::vector<CaptureTap> taps;               // 1..128 merged positive weights, sum 1.
};

struct CaptureFrame {
    std::uint64_t id{};                        // User frame ID. May repeat during replay.
    std::uint64_t version{};                   // World snapshot shared by all layers.
    double timeSeconds{};                      // Sample time, not write time.
    std::uint32_t width{}, height{};
    std::uint32_t layers{2};                   // 2 = left/right; 1 uses 'eye'.
    CaptureEye eye{CaptureEye::Left};
    std::span<const std::uint16_t> rgba;        // Binary16 bits, top-down, scene-linear sRGB D65.
    std::size_t rowStrideBytes{};              // 0 = tightly packed
    std::size_t layerStrideBytes{};            // 0 = height * rowStrideBytes
    CaptureOutputs outputs{};
    std::span<const float> depthMeters;        // Optional EXR Z, positive axial metres, tight layers.
    CaptureTiming timing{};
    CaptureVulkanDepth vulkanDepth{};           // Alternative to depthMeters. Linearized on the writer.
    std::optional<CaptureShutter> shutter{};    // id, version, time and timing always identify the anchor.
};

// Exclusive ownership of one tightly packed, writable, host-readable slot.
// The caller retires its GPU fence and invalidates mapped ranges first.
// The encoder may sanitize non-finite HALF values and convert native Vulkan
// depth in place. Destruction returns the slot, including on rejection.
struct CaptureReadback {
    std::span<std::uint16_t> rgba;
    std::span<float> depth; // Optional raw Vulkan depth, shaped like the eye layers.
    virtual ~CaptureReadback()=default;
};

struct CaptureProgress {
    std::uint64_t written{},dropped{},failed{},pending{};
};
struct CaptureStats {
    std::uint64_t submitted{}, accepted{}, written{}, dropped{}, invalid{}, failed{}, cancelled{};
    std::uint64_t pending{}, peakPending{}, pendingBytes{}, peakPendingBytes{}, bytesWritten{};
    std::uint64_t nonFiniteSamples{}, manifestErrors{};
    double lastWriteMs{}, lastLatencyMs{};
    std::string lastError;                     // Last invalid request, encode, filesystem or journal failure.
    std::uint64_t cachedBytes{}, peakSnapshotBytes{}, reusedSnapshots{}; // Pending + cached share the limit.
    std::uint64_t readbackHandoffs{}, readbackBytes{}, skippedReadbacks{};
    std::uint64_t encodePlans{}, encodeDispatches{}, encodeTasks{};
    std::uint32_t encodeWorkers{};
};

// Feed one instance per stream. submit() returns only after it owns all referenced data.
// Realtime never waits for the writer. Exact waits for capacity, so run it off the display thread.
class Capture final {
public:
    explicit Capture(CaptureConfig config = {});
    ~Capture();
    Capture(const Capture&) = delete;
    Capture& operator=(const Capture&) = delete;
    [[nodiscard]] CaptureResult submit(const CaptureFrame& frame);
    // The gate is advisory. submitReadback enforces the budget again. Provide
    // metadata only, including near/far when needed. No input pixel spans.
    // Include earlier reservations awaiting GPU completion. Offline exact
    // producers retain blocking delivery semantics independent of this hint.
    [[nodiscard]] ReadbackGate readbackGate(std::uint64_t bytes,std::uint64_t reservedBytes=0,
                                           std::size_t reservedFrames=0) const;
    [[nodiscard]] CaptureResult submitReadback(const CaptureFrame& metadata,
                                              std::unique_ptr<CaptureReadback> slot);
    // Report a missed upstream readback slot. Only identity, timing and dimensions are read.
    void skip(const CaptureFrame& frame);
    // A paused upstream consumer retains the first sample, last ID and count
    // of an uninterrupted gap, without a per-frame metadata allocation.
    void skipRange(const CaptureFrame& first,std::uint64_t count,std::uint64_t lastID);
    [[nodiscard]] CaptureStats stats() const;
    // Best effort for a live observer. Never wait or copy diagnostic strings.
    [[nodiscard]] std::optional<CaptureProgress> tryProgress() const noexcept;
    [[nodiscard]] const std::filesystem::path& directory() const noexcept;
    void finish();            // Stop accepting, drain and join. Safe to repeat.
    void cancel() noexcept;   // Asynchronous. Use finish() to wait for shutdown and inspect final stats.
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

} // namespace studio
