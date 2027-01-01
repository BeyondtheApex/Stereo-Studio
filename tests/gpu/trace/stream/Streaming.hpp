#pragma once
#include "gpu/Device.hpp"
#include "gpu/graph/Commands.hpp"
#include "renderer/Table.hpp"
#include "renderer/TextureStream.hpp"
#include "../../compute/Timer.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <vector>

namespace stream {
using namespace studio;
using namespace studio::gpu;
using namespace studio::render;
constexpr uint32_t slots=3,pages=16,eyes=2,columns=32,rows=18;
constexpr uint32_t probes=columns*rows*eyes;
using Words=std::vector<uint32_t>;

// The producer owns timestamps only. The public command ring enforces
// slot admission, cancellation and retirement on the selected queue.
struct Batch {
    std::array<std::unique_ptr<gpu::test::Timer>,slots> timers;
    gpu::Commands commands;
    Graph& graph;
    uint64_t submissions{};
    Batch(Device& d,Queue owner,bool timing):commands(d,owner,slots),graph(commands.graph()){
        if(timing)for(auto& timer:timers)timer=std::make_unique<gpu::test::Timer>(d);
    }
    void begin(uint32_t slot){
        ensure(commands.begin(slot),"Producer commands are still in use");
        if(auto& timer=timers[slot])timer->stamp(graph,false);
    }
    TimelinePoint submit(uint32_t slot){
        if(auto& timer=timers[slot])timer->stamp(graph,true);
        auto point=commands.commit("stream-stage");
        ++submissions;
        return point;
    }
    double retire(uint32_t slot){
        ensure(commands.retire(slot),"Reader completed before producer commands");
        return timers[slot]?timers[slot]->readUs()*.001:0.;
    }
};

uint32_t paint(uint32_t page,uint32_t version){
    return 0xff800000u|((page+1u)*11u)|(((version*17u+31u)&255u)<<8);
}
uint32_t latest(uint32_t page,uint32_t frame){
    return frame<page?0u:frame-(frame-page)%pages+1u;
}

struct Page {
    TextureStream stream;
    Input input{};
    Words pixels;
    Page(Device& d,const Plan& consumer,uint32_t index):
        stream(d,consumer,"page."+std::to_string(index),slots),pixels(stream.bytes()/4){}
    void record(Graph& graph,uint64_t version,uint32_t value){
        std::fill(pixels.begin(),pixels.end(),value);
        ensure(stream.record(graph,version,std::as_bytes(std::span(pixels))),"No available material page");
    }
};

struct Palette {
    Batch copy;
    std::array<std::unique_ptr<Page>,pages> table;
    uint64_t images{};
    Palette(Device& d,const Plan& plan,bool timing):copy(d,d.graphQueue(),timing){
        for(uint32_t i=0;i<pages;++i)table[i]=std::make_unique<Page>(d,plan,i);
    }
    // All pages are initialized in one submission. Subsequent requests
    // change exactly one, also when the reference resends the full table.
    void upload(uint32_t frame,bool sparse){
        const uint32_t slot=frame%slots;
        std::array<Page*,pages> updates{};
        size_t count=0;
        TimelinePoint point;
        copy.begin(slot);
        try{
            for(uint32_t i=0;i<pages;++i){
                if(sparse&&frame&&i!=frame%pages)continue;
                auto& page=*table[i];
                page.record(copy.graph,uint64_t(frame)+1,paint(i,latest(i,frame)));
                updates[count++]=&page;
            }
            point=copy.submit(slot);
        }catch(...){
            while(count)updates[--count]->stream.cancel(copy.graph);
            copy.commands.cancel();
            throw;
        }
        for(auto* page:std::span(updates).first(count))page->input=page->stream.publish(point);
        images+=count;
    }
    double retire(uint32_t slot){return copy.retire(slot);}
};
}
