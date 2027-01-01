#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace studio {

// A live consumer receives the newest due deadline at most once. Skipped
// deadlines are reported separately, never reconstructed from a newer view.
struct PeriodicSample {
    uint64_t cycle{},ordinal{},skipped{};
    double rate{},delay{};
    explicit operator bool()const noexcept{return cycle!=0;}
};

class PeriodicClock {
    double origin_{},rate_{};
    uint64_t cycle_{},next_{};
public:
    void stop()noexcept{rate_=0;}
    double rate()const noexcept{return rate_;}
    void start(double origin,double rate){
        if(!std::isfinite(origin)||!(rate>0&&std::isfinite(rate))||cycle_==UINT64_MAX)
            throw std::out_of_range("Invalid periodic clock");
        origin_=origin;rate_=rate;next_=0;++cycle_;
    }
    PeriodicSample take(double t){
        constexpr double eps=1.e-8;
        if(!rate_||t+eps<origin_+double(next_)/rate_)return {};
        const double elapsed=(t+eps-origin_)*rate_;
        if(!(elapsed>=0&&elapsed<double(UINT64_MAX))||next_==UINT64_MAX)
            throw std::out_of_range("Invalid periodic sample");
        const auto due=std::max(next_,uint64_t(elapsed));
        PeriodicSample result{cycle_,due,due-next_,rate_,std::max(0.,t-(origin_+double(due)/rate_))};
        next_=due+1;
        return result;
    }
};
} // namespace studio
