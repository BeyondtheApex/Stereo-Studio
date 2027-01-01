#pragma once

#include "Capture.hpp"
#include "EncodeWorkers.hpp"

#include <chrono>
#include <stop_token>

namespace studio::photo {

using Clock = std::chrono::steady_clock;

struct Progress {
    std::stop_token stop;
    std::uint64_t rate;
    Clock::time_point begin;
    std::uint64_t bytes{};
};

struct Cancelled { };

struct FrameInfo {
    std::uint64_t nonFinite{};
    std::uint64_t invalidDepth{};
};

// Identical object in the take journal, frame sidecar and each EXR view.
std::string shutterJson(const CaptureShutter& shutter);

inline unsigned whiteLevel(const CaptureOutputs& o) {
    return o.whiteLevel ? o.whiteLevel : ((1u << o.bits) - 1u);
}

inline const char* cfaName(CaptureCfa type) {
    const auto i=static_cast<std::size_t>(type);
    return i<std::size(wire::CfaNames)?wire::CfaNames[i].data():"";
}

inline const char* eyeName(const CaptureFrame& f, std::uint32_t layer) {
    if(f.layers==2) return layer==0 ? "left" : "right";
    switch(f.eye) {
    case CaptureEye::Left: return "left";
    case CaptureEye::Right: return "right";
    case CaptureEye::Mono: return "mono";
    }
    return "";
}

// Frames here are tightly packed. A successful return means every file has been closed.
void encode(const std::filesystem::path& stage, const CaptureFrame& frame, Progress& p, EncodeWorkers* workers);

} // namespace studio::photo
