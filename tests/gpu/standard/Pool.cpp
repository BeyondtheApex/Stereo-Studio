#include "gpu/Device.hpp"
#include "renderer/Plan.hpp"
#include "../QueueGate.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>

namespace {
using namespace studio;
using namespace studio::render;
using Path=std::filesystem::path;
using Clock=std::chrono::steady_clock;
constexpr uint32_t slots=3;
double ms(Clock::time_point a,Clock::time_point b){
    return std::chrono::duration<double,std::milli>(b-a).count();
}
void retire(Device& d,Executor& e,Receipt r){
    STUDIO_VK(d.wait(r.point,10'000'000'000ull));
    ensure(e.ready(r),"Incomplete pool submission");
}
void check(Device& d,Executor& e,const Plan& plan,const Path& out){
    const auto key=plan.output("first"),other=plan.output("second");
    std::array<Receipt,slots> receipts{};
    std::array<std::vector<std::byte>,2> expected;
    for(uint32_t pass=0;pass<2;++pass){
        gpu::test::QueueGate gate(d);
        gate.hold();
        for(uint32_t i=0;i<slots;++i)receipts[i]=e.execute(i).value();
        for(auto r:receipts){
            ensure(!e.ready(r)&&!e.read(r,key)&&!e.execute(r.slot),"Overwrote a live slot");
        }
        gate.afterSubmit();
        gate.release();
        for(auto r:receipts){
            retire(d,e,r);
            for(auto n:{"odd","even"}){
                auto data=e.read(r,plan.output(n)).value();
                std::array<uint32_t,4> words{};
                ensure(data.size()==sizeof(words),"Unexpected copy size");
                std::memcpy(words.data(),data.data(),data.size());
                for(uint32_t i=0;i<words.size();++i)
                    ensure(words[i]==2*i+(n[0]=='o'?1:2),"Reused incompatible contents");
            }
            for(uint32_t i=0;i<2;++i){
                auto data=e.read(r,i?other:key).value();
                const auto& dst=plan.description().resources[plan.description().outputs[i?other:key].view.index];
                ensure(data.size()==size_t(dst.width)*dst.height*16,"Incomplete stereo output");
                if(expected[i].empty())expected[i].assign(data.begin(),data.end());
                ensure(std::ranges::equal(expected[i],data),"Different pixels in a reused slot");
                ensure(std::memcmp(data.data(),data.data()+data.size()/2,data.size()/2)!=0,"Missing second eye");
            }
        }
    }
    ensure(expected[0]!=expected[1],"Two exposures alias");
    std::ofstream pixels(out/"pixels.bin",std::ios::binary);
    for(auto& b:expected)pixels.write(reinterpret_cast<const char*>(b.data()),b.size());
    ensure(pixels.good(),"Cannot save images");
}
void sample(Device& d,Executor& e,const Path& out,uint32_t warm,uint32_t count,bool ticks){
    if(ticks)e.enableTiming();
    struct Row {double frame{},record{},wait{},gpu{};};
    std::vector<Row> rows(warm+count);
    std::array<Receipt,slots> receipts{};
    auto finish=[&](uint32_t i){
        auto r=receipts[i%slots];
        retire(d,e,r);
        if(ticks)rows[i].gpu=e.gpuMilliseconds(r).value();
    };
    Costs before;
    auto previous=Clock::now();
    for(uint32_t i=0;i<rows.size();++i){
        if(i==warm)before=e.costs();
        auto begin=Clock::now();
        if(i>=slots)finish(i-slots);
        auto ready=Clock::now();
        receipts[i%slots]=e.execute(i%slots,{},{},HostCopies::Omit).value();
        auto end=Clock::now();
        auto& row=rows[i];
        row.frame=ms(previous,end);row.record=ms(ready,end);row.wait=ms(begin,ready);
        previous=end;
    }
    for(uint32_t i=uint32_t(rows.size())-slots;i<rows.size();++i)finish(i);
    auto c=e.costs();
    ensure(c.submissions==rows.size()&&c.resources.allocations==before.resources.allocations&&
        c.resources.uploadBytes==before.resources.uploadBytes&&!c.resources.readbackBytes&&
        c.descriptorWrites==before.descriptorWrites&&c.pipelineBuilds==before.pipelineBuilds,
        "Unexpected allocations, uploads, captures, descriptor or pipeline changes");
    std::ofstream f(out/"samples.csv");
    f<<"index,frame_ms,record_ms,wait_ms,gpu_ms\n";f.precision(10);
    for(uint32_t i=warm;i<rows.size();++i){
        auto& r=rows[i];
        f<<i<<','<<r.frame<<','<<r.record<<','<<r.wait<<','<<r.gpu<<'\n';
    }
    ensure(f.good(),"Missing pool samples");
}
void run(Device& d,const Path& input,const Path& out,std::string_view kind,uint32_t warm,uint32_t count){
    const auto plan=Plan::load(input);
    Executor e(d,plan,slots);
    if(kind=="verify")check(d,e,plan,out);
    else sample(d,e,out,warm,count,kind=="ticks");
    auto c=e.costs();
    gpu::Resources inspect(d,1);
    auto heap=inspect.allocatorStats();
    std::cout<<"pool passes="<<plan.workCount()<<" slots="<<slots<<" submissions="<<c.submissions
             <<" resources="<<c.graph.resources<<" tasks="<<c.graph.tasks<<" batches="<<c.graph.batches
             <<" bufferBarriers="<<c.graph.bufferBarriers<<" imageBarriers="<<c.graph.imageBarriers
             <<" allocations="<<c.resources.allocations<<" peakBytes="<<c.resources.peakBytes
             <<" uploadBytes="<<c.resources.uploadBytes<<" readbackBytes="<<c.resources.readbackBytes
             <<" blocks="<<heap.blocks<<" blockBytes="<<heap.blockBytes<<" allocatedBytes="<<heap.allocationBytes
             <<" pipelines="<<c.pipelineBuilds<<" descriptors="<<c.descriptorWrites<<" draws="<<c.draws
             <<" copies="<<c.copies<<'\n';
}
}
int main(int argc,char** argv)try{
    ensure(argc==6,"Expected document, mode, output, warmup and frame count");
    std::string_view kind=argv[2];
    ensure(kind=="verify"||kind=="api"||kind=="ticks"||kind=="time","Invalid pool study mode");
    auto warm=std::stoul(argv[4]),count=std::stoul(argv[5]);
    ensure(warm>=slots&&warm<=65535&&count&&count<=65535,"Invalid frame range");
    Device d;
    d.init({},kind=="verify",UINT32_MAX,14);
    run(d,argv[1],argv[3],kind,warm,count);
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Pool validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::cerr<<"Pool: "<<e.what()<<'\n';
    return 1;
}
