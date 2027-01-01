#include "gpu/Device.hpp"
#include "renderer/Plan.hpp"
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {
using namespace studio;
using namespace studio::render;
using Clock=std::chrono::steady_clock;
using std::filesystem::path;
struct Timing {double record,complete,gpu;};
double ms(Clock::duration dt){return std::chrono::duration<double,std::milli>(dt).count();}
void retire(Device& d,Executor& e,Receipt r){
    STUDIO_VK(d.wait(r.point,10'000'000'000ull));
    ensure(e.ready(r),"Measured submission did not retire");
}
struct Sources {
    std::array<std::unique_ptr<Executor>,2> producers;
    std::array<std::vector<Input>,2> inputs;
    Sources(Device& d,PipelineCache& cache,const path& folder,const Plan& consumer){
        if(!std::filesystem::exists(folder/"PaletteA.ir.json"))return;
        for(int i=0;i<2;++i){
            const auto plan=Plan::load(folder/(i?"PaletteB.ir.json":"PaletteA.ir.json"));
            auto& source=producers[i];
            source=std::make_unique<Executor>(cache,plan,1);
            auto r=source->execute(0).value();
            retire(d,*source,r);
            for(const auto& output:plan.description().outputs){
                if(auto port=consumer.findInput(output.name))
                    inputs[i].push_back(source->publish(r,plan.output(output.name),*port));
            }
            ensure(!inputs[i].empty()&&!source->costs().resources.readbackBytes,"Missing GPU palette");
        }
    }
};
void check(Device& d,PipelineCache& cache,const path& folder){
    auto a=Plan::load(folder/"reference.check.ir.json"),b=Plan::load(folder/"candidate.check.ir.json");
    Sources sources(d,cache,folder,a);
    Executor reference(cache,a,2),candidate(cache,b,2);
    std::vector<std::byte> original;
    for(uint32_t slot=0;slot<2;++slot){
        const auto& input=sources.inputs[slot];
        auto x=reference.execute(slot,input).value(),y=candidate.execute(slot,input).value();
        retire(d,candidate,y);retire(d,reference,x);
        auto left=reference.read(x,0).value(),right=candidate.read(y,0).value();
        ensure(!left.empty()&&left.size()==right.size()&&!std::memcmp(left.data(),right.data(),left.size()),
            "The measured workloads have different pixels");
        if(!slot)original.assign(left.begin(),left.end());
        else if(!input.empty())ensure(std::memcmp(original.data(),left.data(),left.size())!=0,
            "The two texture publications produced the same image");
        auto writes=candidate.costs().descriptorWrites;
        auto repeated=candidate.execute(slot,input).value();
        retire(d,candidate,repeated);
        ensure(candidate.costs().descriptorWrites==writes,"Unchanged texture table was rewritten");
        if(!input.empty()){
            // A different owner may retain the same numeric Vulkan handle.
            // Update precisely that descriptor, keeping the other views.
            auto renewed=input;
            renewed.front().lease=std::make_shared<Input>(input.front());
            auto rebound=candidate.execute(slot,renewed).value();
            retire(d,candidate,rebound);
            ensure(candidate.costs().descriptorWrites==writes+1,"Did not account for a changed texture lease");
        }
    }
}
void sample(Device& d,PipelineCache& cache,const path& folder){
    auto a=Plan::load(folder/"reference.ir.json"),b=Plan::load(folder/"candidate.ir.json");
    Sources sources(d,cache,folder,a);
    Executor reference(cache,a,2),candidate(cache,b,2);
    std::array exec{&reference,&candidate};
    constexpr int warm=8,pairs=65;
    std::array<std::array<Timing,2>,pairs> times{};
    std::array<Costs,2> frozen{};
    reference.enableTiming();candidate.enableTiming();
    for(int i=0;i<warm+pairs;++i){
        if(i==warm)frozen={reference.costs(),candidate.costs()};
        for(int turn=0;turn<2;++turn){
            auto index=(i+turn)%2;
            auto& e=*exec[index];
            auto begin=Clock::now();
            auto r=e.execute(i%2,sources.inputs[(i/2)%2]).value();
            auto submit=Clock::now();
            retire(d,e,r);
            auto end=Clock::now();
            auto gpu=e.gpuMilliseconds(r).value();
            if(i>=warm)times[i-warm][index]={ms(submit-begin),ms(end-begin),gpu};
        }
    }
    for(size_t i=0;i<2;++i){
        auto c=exec[i]->costs();
        const auto& before=frozen[i];
        ensure(c.submissions==warm+pairs&&c.pipelineBuilds==before.pipelineBuilds,"Unexpected recompilation");
        ensure(c.resources.allocations==before.resources.allocations&&!c.resources.readbackBytes&&
            c.resources.uploadBytes==before.resources.uploadBytes,"Resources changed during timed frames");
        ensure(c.descriptorWrites-before.descriptorWrites==pairs*sources.inputs[0].size(),
            "Descriptor writes did not match the changed images");
        std::printf("budget %zu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n",i,
            c.resources.allocations,c.resources.allocatedBytes,c.resources.peakBytes,c.resources.uploadBytes,
            c.pipelineBuilds,c.pipelineHits,(c.draws-before.draws)/pairs,(c.dispatches-before.dispatches)/pairs,
            (c.guardDispatches-before.guardDispatches)/pairs,before.descriptorWrites,
            (c.descriptorWrites-before.descriptorWrites)/pairs);
    }
    for(int i=0;i<pairs;++i){
        auto& [x,y]=times[i];
        std::printf("pair %d %.9f %.9f %.9f %.9f %.9f %.9f\n",i,
            x.record,x.complete,x.gpu,y.record,y.complete,y.gpu);
    }
}
void compare(Device& device,const path& folder,bool timed){
    PipelineCache cache(device);
    check(device,cache,folder);
    if(timed)sample(device,cache,folder);
    check(device,cache,folder);
    std::puts("Reference and candidate stereo images agree before and after");
}
}
int main(int argc,char** argv)try{
    ensure(argc==3,"Expected --check or --timing and a program directory");
    const bool timed=std::string_view(argv[1])=="--timing";
    ensure(timed||std::string_view(argv[1])=="--check","Unsupported measurement mode");
    Device device;
    DeviceBootstrap boot;
    boot.sampledImageIndexing=Plan::load(path(argv[2])/"candidate.ir.json").requiresSampledImageIndexing();
    device.init(boot,!timed,UINT32_MAX,14);
    compare(device,argv[2],timed);
    device.destroy();
    ensure(!device.validationErrors&&!device.validationWarnings,"Measurement validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Measurement. %s\n",e.what());return 1;
}
