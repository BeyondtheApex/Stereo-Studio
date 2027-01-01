#pragma once
#include "core/Cadence.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace studio {

// A presentation ordinal continues across cuts and reloads. Reject
// exhaustion before risking a collision with a deferred reader.
struct PresentationId {
    static constexpr unsigned bits=40;
    static constexpr uint64_t frameMask=(uint64_t(1)<<bits)-1;
    static constexpr uint64_t lastEpoch=UINT64_MAX>>bits;
    static uint64_t pack(uint64_t epoch,uint64_t frame){
        if(!epoch||epoch>lastEpoch||frame>frameMask)
            throw std::out_of_range("Presentation version exhausted");
        return (epoch<<bits)|frame;
    }
    static uint64_t epoch(uint64_t version)noexcept{return version>>bits;}
};

// Indexed display ordinals in [start,end). Use the same one-nanosecond
// coincidence window as the shutter and the monotonic fixed clock.
inline uint32_t displayCount(double start,double end,double rate){
    const double span=end-start-1.e-9;
    const auto count=std::ceil(span*rate);
    if(!(start>=0&&span>0&&rate>0&&count>=1&&count<=UINT32_MAX))
        throw std::invalid_argument("Invalid half-open display interval");
    return uint32_t(count);
}

inline uint64_t timeTick(double t,double rate){
    const auto scaled=(t+1.e-9)*rate;
    if(!(t>=0&&rate>0&&scaled<double(UINT64_MAX)))
        throw std::out_of_range("Invalid fixed clock");
    return uint64_t(scaled);
}

// One mapping per admitted transport time. The prediction limits the
// independent writer, it never extends the reader's visible window.
struct StepWindow {
    double at,rate;
    uint64_t tick,through;
    static StepWindow sample(double at,double rate,int64_t periodNs=0){
        if(periodNs<0)throw std::invalid_argument("Negative prediction period");
        return {at,rate,timeTick(at,rate),periodNs?timeTick(at+double(periodNs)*1.e-9,rate):UINT64_MAX};
    }
    static StepWindow solved(uint64_t tick,double rate){
        if(!(rate>0&&std::isfinite(rate)))throw std::invalid_argument("Invalid simulation rate");
        return {double(tick)/rate,rate,tick,tick};
    }
    bool operator==(const StepWindow&)const=default;
    double phase(uint64_t upper)const{
        if(upper>tick)throw std::logic_error("Future sample outside presentation window");
        return std::clamp(at*rate-double(upper),0.,double(std::nextafter(1.f,0.f)));
    }
};

// Fixed playback advances by a sample count, preserving sub-frame overshoot
// at loop boundaries. Epochs use the same tolerance as timeTick().
struct DisplayClock {
    double origin{};
    uint64_t frames{};
    double advance(double fps){return origin+double(++frames)/fps;}
    bool wrap(double& t,double duration){
        if(!(duration>0&&std::isfinite(duration)))throw std::invalid_argument("Invalid loop duration");
        constexpr double eps=1.e-9;
        if(t+eps<duration)return false;
        t=std::fmod(t,duration);
        if(t<eps||t+eps>=duration)t=0;
        origin=t;frames=0;
        return true;
    }
};
} // namespace studio
