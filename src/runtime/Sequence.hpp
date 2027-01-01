#pragma once
#include "devices/Controller.hpp"
#include "Program.hpp"
#include "devices/Intent.hpp"
#include "TimeDomain.hpp"
#include "physics/BodySupport.hpp"
#include <glm/gtc/quaternion.hpp>
#include <array>
#include <bitset>
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>
#include <span>

namespace studio {
using Marker=wire::Mark;
struct CueLoad {
    double at{},length{};
    SupportLoad value;
};
struct Response {
    enum Reaction {Contact,Grip,HandDrive,BodyDrives} reaction=Contact;
    bool enabled=false;
    SupportInput defaults;
    float coupling=1,holdMass{};
    double seated=0,until=0;
    std::vector<CueLoad> loads;
    std::vector<std::string> actuators;
    std::vector<uint8_t> selected;
    bool driven(uint32_t id)const{return coupling>0&&id<selected.size()&&selected[id];}
};
using EventType=wire::EventType;
inline constexpr auto& eventNames=wire::EventTypeNames;
struct Pulse {
    EventType on{};
    uint32_t marker{};
    ControllerSide side=ControllerSide::Right;
    float amplitude{},seconds{},hz{};
};
// Parsed once. No JSON on a sample, and no implicit dependence on frame count.
struct Shutter {
    double open{},close{};
    struct Tap{double offset{},weight{};};
    std::vector<Tap> taps;
};
// Actor clocks carry only local sampling data. The transport owns input,
// event and shutter state separately and continues forward during reversal.
struct AnimationClock {
    using Key=wire::TimeKey;
    std::vector<Key> map;
    double duration{};
    static AnimationClock compile(const std::optional<std::vector<Key>>&,double seconds,std::optional<double> parent={});
    double animation(double when)const noexcept;
    // Closed range reached during a transport interval, including interior
    // reversals and holds. A reversed query visits the same animation span.
    std::pair<double,double> range(double begin,double end)const noexcept;
};
struct Sequence : AnimationClock {
    devices::IntentPlan controls;
    std::vector<Pulse> pulses;
    std::vector<Marker> markers;
    Response support;
    Shutter shutter;
    double photoHz{};
    static Sequence read(const Program&);
};
class Behaviors;
struct Event {
    EventType type{};
    uint64_t tick{},epoch{};
    double at{};
    uint32_t value{};
    Owner owner{};
    bool leftHand{},cancelled{};
    wire::BehaviorResult result{};
    uint32_t applied{};
    uint64_t serial{},firstInputTick{};
};
// Diagnostics and haptics are bounded. Native commands have already run on
// the owning writer before an event enters this buffer, even on overflow.
struct EventBatch {
    std::array<Event,512> items{};
    size_t count=0;
    uint64_t missed=0;
    void transfer(EventBatch& destination) noexcept {
        const auto n=std::min(count,destination.items.size()-destination.count);
        std::copy_n(items.data(),n,destination.items.data()+destination.count);
        destination.count+=n;
        destination.missed+=std::exchange(missed,0)+count-n;
        count=0;
    }
};
// A cancelled solve may have crossed authored boundaries without
// publishing its contacts. Keep the last committed cursor separately.
struct TimelineCursor {
    size_t nextMarker=0,nextTransition=0;
    uint64_t serial{};
    Owner last=Owner::Auto,lastLeft=Owner::Auto;
};
struct Signals : EventBatch, TimelineCursor {
    uint32_t held=noBody;
    bool wasValid=true,wasMoving=false;
    Behaviors* behaviors{};
    // First eligible fixed input sample. Zero when the world has no fixed consumers.
    uint64_t firstInputTick{};
    void push(Event e);
    void reset(TimelineCursor origin={}){
        static_cast<TimelineCursor&>(*this)=origin;
        count=firstInputTick=0;
        wasValid=true;wasMoving=false;held=noBody;
    }
    void observe(const PhysicsState&,uint64_t epoch,uint64_t tick,double when,Owner source,bool stepped,bool cancelled=false);
    void cross(const Sequence&,InputWindow,double time,uint64_t epoch,double rate,
               bool& cut,bool& capture,double start=0);
    void ownership(Owner,uint64_t epoch,uint64_t tick,double when,bool leftHand=false);
};
// Dense local output indices in the order returned by the admitted plan.
using OutputSet=std::bitset<256>;
struct OfflineSample {
    uint64_t index{};
    double at{};
    bool present=true,capture=false;
    OutputSet outputs{};
};
// Rational indices avoid drift. An exposure that falls between displays is a
// distinct render of the same forward simulation, never a rewind or a new step
// for each eye. The exact interval includes the first and last display sample.
struct SampleGrid {
    double displayHz{},shutterHz{},start{};
    uint64_t display=0,shot=0;
    std::span<const Marker> markers;
    size_t cursor=0;
    struct Deadline {double hz{};uint64_t ordinal{};};
    std::vector<Deadline> additional;
    OutputSet named; // These consumers have explicit triggers, independent of marker shots.
    OfflineSample next(){
        constexpr double eps=1.e-9;
        constexpr double inf=std::numeric_limits<double>::infinity();
        while(cursor<markers.size()&&(!markers[cursor].capture||markers[cursor].at+eps<start))++cursor;
        const double t=start+double(display)/displayHz;
        const double s=shutterHz>0?start+double(shot)/shutterHz:inf;
        const double m=cursor<markers.size()?markers[cursor].at:inf;
        double at=std::min({t,s,m});
        auto time=[&](const Deadline& d){return d.hz>0?start+double(d.ordinal)/d.hz:inf;};
        for(auto& d:additional)at=std::min(at,time(d));
        const bool present=t<=at+eps;
        OutputSet outputs;
        const bool marker=m<=at+eps;
        if(s<=at+eps){++shot;outputs.set(0);}
        if(marker&&!named.test(0))outputs.set(0);
        for(size_t i=0;i<additional.size();++i){
            auto& d=additional[i];
            if(time(d)<=at+eps){++d.ordinal;outputs.set(i+1);}
            if(marker&&!named.test(i+1))outputs.set(i+1);
        }
        while(cursor<markers.size()&&markers[cursor].at<=at+eps)++cursor;
        auto i=display;if(present)++display;
        return {i,present?t:at,present,outputs.any(),outputs};
    }
};
} // namespace studio
