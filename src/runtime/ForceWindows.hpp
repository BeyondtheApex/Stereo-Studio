#pragma once
#include "World.hpp"

namespace studio {
// Integrate only the overlap with this fixed tick. The caller owns the
// cursor and scratch storage for its own clock and resets both on replay.
inline void sampleForces(const std::vector<ForceWindow>& spans,double start,double at,double rate,
                         size_t& windows,std::vector<size_t>& active,std::vector<BodyLoad>& loads){
    while(windows<spans.size()&&spans[windows].start<at)active.push_back(windows++);
    std::erase_if(active,[&](size_t i){return spans[i].end<=start;});
    loads.clear();
    for(auto i:active){
        const auto& window=spans[i];
        double coverage=std::min(start+1./rate,double(window.end))-std::max(start,double(window.start));
        if(coverage<=0.)continue;
        float fraction=float(coverage*rate);
        auto load=window.command;
        load.force*=fraction;load.torque*=fraction;loads.push_back(load);
    }
}
} // namespace studio
