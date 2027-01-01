#pragma once
#include "Sequence.hpp"
#include <deque>
#include <memory>

namespace studio {
// Commands are independent of the shader language and of the host controls.
// An accumulation slot can outlive several display frames. The last command
// owns the timed metadata for the writer, with no borrowed scene or image.
struct ExposureOp {
    uint32_t slot{};
    float weight{};
    bool first{},anchor{};
    std::shared_ptr<const CaptureFrame> complete;
    uint32_t stream{};
};
// Indexed triggers refer to display ordinals. A named consumer does not
// inherit implicit final shots, markers, or other consumers' frame grids.
struct ShutterTrigger {
    bool named{};
    std::span<const uint32_t> frames;
};
struct ExposurePlan {
    enum class Mode { Display,Events,Integrate };
    Mode mode{};
    double rate{};
    uint64_t every{};
    bool take{};
    std::vector<double> rates;
    std::vector<ShutterTrigger> triggers;
};

struct ExposureClock {
    double displayHz{},start{},photoHz{};
    uint64_t frames{},every{};
    bool take{};
    double end{};
    ShutterTrigger trigger;
};

// Merge a regular clock and named shutter cues with display samples. The
// timeline is generated lazily, in space proportional to overlapping windows.
class ExposureGrid {
    struct Window {
        uint64_t index{};
        double at{},lo{},hi{};
        uint32_t slot{};
        size_t tap{};
        bool anchored{};
        CaptureFrame record;
    };
    ExposureClock clock;
    const Shutter& shutter;
    std::span<const Marker> markers;
    std::vector<double> cuts;
    uint64_t display=0,periodic=0,counter=0;
    size_t cue=0;
    double last{},stop{};
    std::deque<Window> active;
    std::vector<uint32_t> vacant;
    uint32_t slots=0;
    std::optional<Window> pending;
    struct Due {Window* window{};double weight{};bool first{},anchor{},finish{};};
    std::vector<Due> due;
    void schedule();
    double nextTime(const Window&)const;
public:
    ExposureGrid(ExposureClock,const Sequence&);
    bool more()const;
    OfflineSample next();
    std::vector<ExposureOp> sample(const CaptureFrame& metadata);
    uint64_t issued()const{return counter;}
    uint32_t peakSlots()const{return slots;}
};
// Merge the next sample of each shutter lazily. A shared timestamp has one
// simulation tick, even for different rates and overlapping exposure windows.
class ExposureTimeline {
    struct Track {
        ExposureGrid grid;
        std::optional<OfflineSample> next;
        Track(ExposureClock clock,const Sequence& seq):grid(clock,seq){}
    };
    std::vector<Track> tracks;
    OutputSet due;
public:
    ExposureTimeline(ExposureClock,const Sequence&,std::span<const double> rates,
                     std::span<const ShutterTrigger> triggers={});
    bool more()const;
    OfflineSample next();
    std::vector<ExposureOp> sample(const CaptureFrame&);
    uint64_t issued()const;
    uint32_t peakSlots()const;
};
} // namespace studio
