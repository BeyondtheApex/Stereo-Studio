#pragma once

#include "Capture.hpp"

namespace studio {

// PNG image sequences are display-referred, independent of the scene-linear camera.
struct SequenceConfig {
    CaptureMode mode{CaptureMode::Exact};
    std::uint32_t queueDepth{4};                 // Includes work currently being encoded.
    std::uint32_t workers{2};                    // Created lazily.
    std::uint64_t maxQueuedBytes{128ull << 20}; // Hard limit on resident source copies.
};

struct SequenceStats {
    std::uint64_t submitted{},accepted{},written{},dropped{},failed{};
    std::uint64_t pending{},peakPending{},pendingBytes{},peakPendingBytes{},bytesWritten{};
    double workerMs{};
    std::string lastError;
};

class SequenceWriter final {
public:
    explicit SequenceWriter(SequenceConfig config = {});
    ~SequenceWriter();
    SequenceWriter(const SequenceWriter&) = delete;
    SequenceWriter& operator=(const SequenceWriter&) = delete;

    // Copy contiguous, top-down, display RGBA8. In stereo the second layer becomes <stem>-right.png.
    // Returns false only for a realtime drop. Invalid submissions throw. Existing files are protected.
    bool submit(const std::filesystem::path& file,std::uint32_t width,std::uint32_t height,
                std::span<const std::uint8_t> rgba,std::uint32_t layers=2);
    [[nodiscard]] SequenceStats stats() const;
    // Wait until all accepted jobs finish. Throws on a write failure. Further submissions are allowed.
    void flush();
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};
} // namespace studio
