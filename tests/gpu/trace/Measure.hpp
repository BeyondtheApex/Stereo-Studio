#pragma once
#include "renderer/Plan.hpp"
#include "gpu/Device.hpp"
#include <chrono>
#include <iostream>
#include <vector>

namespace studio::render::test {
using Clock=std::chrono::steady_clock;
inline double elapsed(Clock::time_point start){
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}
// Two independent frame slots. The CPU run has no timestamps or pixel copies.
// Query runs record hardware time separately, without changing the input sequence.
template<class Subject>
void measure(Device& d,Plan plan,uint32_t frames,double load,bool ticks){
    ensure(frames>2&&frames<=100000,"Expected 3 to 100000 frames");
    auto start=Clock::now();
    PipelineCache cache(d);
    Subject scene(d,cache,std::move(plan));
    if(ticks)scene.render.enableTiming();
    auto create=elapsed(start);
    struct Sample {Receipt receipt;double cpu{},gpu{},wait{},frame{};};
    std::vector<Sample> samples(frames);
    auto retire=[&](Sample& s){
        auto t=Clock::now();
        STUDIO_VK(d.wait(s.receipt.point,10'000'000'000ull));
        s.wait=elapsed(t);
        ensure(scene.render.ready(s.receipt),"Pending timed submission");
        if(ticks)s.gpu=scene.render.gpuMilliseconds(s.receipt).value();
    };
    start=Clock::now();
    for(uint32_t i=0;i<frames;++i){
        auto begin=Clock::now();
        if(i>=2)retire(samples[i-2]);
        auto t=Clock::now();
        samples[i].receipt=scene.record(i,false);
        samples[i].cpu=elapsed(t);
        samples[i].frame=elapsed(begin);
    }
    retire(samples[frames-2]);retire(samples.back());
    auto total=elapsed(start);
    const auto c=scene.render.costs();
    ensure(c.submissions==frames&&!c.resources.readbackBytes,"Timing copied a result");
    std::cout<<"load_ms="<<load<<" create_ms="<<create<<" total_ms="<<total
             <<" submissions="<<c.submissions<<" builds="<<c.hierarchyBuilds<<" updates="<<c.hierarchyUpdates
             <<" upload="<<c.resources.uploadBytes<<" copied="<<c.resources.copiedBytes<<" peak="<<c.resources.peakBytes
             <<" draws="<<c.draws<<" dispatches="<<c.dispatches<<" traces="<<c.traces<<" writes="<<c.descriptorWrites
             <<" table="<<c.shaderTableBytes<<" stack="<<c.maxTraceStackBytes
             <<" storage="<<c.hierarchyBytes<<" scratch="<<c.hierarchyScratchBytes
             <<" barriers="<<c.graph.bufferBarriers+c.graph.imageBarriers<<'\n';
    for(const auto& s:samples)std::cout<<"sample "<<s.cpu<<' '<<s.gpu<<' '<<s.wait<<' '<<s.frame<<'\n';
}
}
