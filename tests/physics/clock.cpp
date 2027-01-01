#include "Device.hpp"
#include "runtime/FrameCost.hpp"
#include <sstream>

namespace {
using namespace studio;
using namespace studio_test;

// A missing interval must stay empty in the CSV. Zero is a valid measured interval.
void columns(const FrameCost& frame,uint64_t stamp,bool expected,bool graphics=true) {
    std::ostringstream out;
    frame.write(out,{stamp,stamp,stamp},graphics);
    std::istringstream header{std::string(FrameCost::header)},data{out.str()};
    std::string key,value;
    size_t count{};
    while(std::getline(header,key,',')){
        check(bool(std::getline(data,value,',')),"short metric row");
        if(key!="px_to_graphics_ms"&&key!="px_to_shadow_ms"&&key!="px_to_surface_ms")continue;
        ++count;
        check(!value.empty()==expected,"invalid clock reported as a measured interval");
        if(expected)check(std::stod(value)>=0,"negative interval");
    }
    check(count==3&&!std::getline(data,value,','),"metric schema mismatch");
}

void synthetic() {
    PhysicsState state{};
    state.generation=5;
    state.tick=3;
    PhysicsPublishMetrics p{};
    p.path=PhysicsPublishPath::Solve;
    p.slot=1;
    p.tick=state.tick;
    p.generation=state.generation;
    p.readyValid=true;
    p.timestampPeriodNs=2;
    p.timestampValidBits=8;
    p.readyTicks=254;
    FrameCost frame;
    frame.record(p,1,state);
    columns(frame,2,false);
    check(frame.gap(2)<0,"unguarded cross-submit delta");
    p.calibratedTimestamps=true;
    frame.record(p,1,state);
    check(std::abs(frame.gap(2)-.000008)<1.e-12,"timestamp wrap");
    columns(frame,2,true);
    columns(frame,254,true);
    columns(frame,2,false,false);
    columns(frame,253,false);
    columns(frame,126,false); // half range, direction is ambiguous
    frame.record(p,0,state);
    columns(frame,2,false);
    frame.record(p,1,state);
    p.calibratedTimestamps=false;
    frame.record(p,1,state);
    columns(frame,2,false);
    p.calibratedTimestamps=true;
    p.timestampValidBits=0;
    check(p.delayToMs(2)<0,"zero timestamp bits");
    p.timestampValidBits=65;
    check(p.delayToMs(2)<0,"excess timestamp bits");
    p.timestampValidBits=64;
    p.readyTicks=UINT64_MAX;
    check(std::abs(p.delayToMs(0)-.000002)<1.e-12,"64-bit wrap");
    p.timestampPeriodNs=std::numeric_limits<float>::infinity();
    check(p.delayToMs(0)<0,"invalid timebase");
}

void actual(uint32_t api,bool request,bool dynamics) {
    TestDevice device;
    device.init(true,api,true,api>=VK_API_VERSION_1_3,request);
    const auto& d=device.borrowed;
    check(request||!d.calibratedTimestamps,"unexpected device extension");
    PhysicsConfig cfg;
    cfg.enableProfiling=true;
    cfg.enablePad=cfg.enableFluid=dynamics;
    Physics physics(d,cfg);
    const auto state=physics.step({.target=cfg.handStart,.frameSlot=1});
    const auto& p=physics.lastPublish();
    check(p.path==PhysicsPublishPath::Solve&&p.tick==state.tick,"missing solve");
    uint32_t count{};
    vkGetPhysicalDeviceQueueFamilyProperties(d.physicalDevice,&count,nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(d.physicalDevice,&count,families.data());
    const auto bits=families.at(d.family).timestampValidBits;
    check(p.readyValid==(bits>0),"lost local timestamps");
    check(p.calibratedTimestamps==d.calibratedTimestamps,"clock capability mismatch");
    std::vector<PhysicsInterval> intervals(p.sdkTimedSubmissions);
    check(physics.lastComputeIntervals(intervals),"Missing SDK intervals");
    check(!bits||!intervals.empty(),"No timestamped solve");
    if(bits){
        const auto mask=UINT64_MAX>>(64-bits);
        uint64_t sum{};
        for(auto range:intervals){
            check((range.beginTicks|range.endTicks)<=mask,"Timestamp mask");
            sum+=uint64_t(double((range.endTicks-range.beginTicks)&mask)*p.timestampPeriodNs+.5);
        }
        check(std::abs(p.sdkGpuMs-double(sum)*1e-6)<1e-10,"SDK intervals disagree with statistics");
        const auto publication=(p.readyTicks-p.beginTicks)&mask;
        const auto producer=(p.summaryStartTicks-p.beginTicks)&mask;
        check((p.beginTicks|p.summaryStartTicks|p.readyTicks)<=mask &&
              producer<=publication && publication<=mask/2,"Invalid scene read timestamp order");
        const auto tailMs=double(publication-producer)*p.timestampPeriodNs*1e-6;
        check(std::abs(tailMs-p.summaryGpuMs-p.snapshotGpuMs)<1e-9,"Wrong publication tail range");
        check((dynamics && p.snapshotBytes>0) || (!dynamics && !p.snapshotBytes && !p.snapshotGpuMs),
              "Snapshot diagnostics leaked across modes");
    }
    intervals.emplace_back(PhysicsInterval{17,42});
    check(!physics.lastComputeIntervals(intervals)&&intervals.back().endTicks==42,"Accepted incomplete range");
    FrameCost frame;
    frame.record(p,1,state);
    check(frame.total.summaryStartTicks==p.summaryStartTicks,"Lost producer boundary in frame metrics");
    columns(frame,p.readyTicks,d.calibratedTimestamps);
    std::printf("clock api=1.%u requested=%u enabled=%u local=%u bits=%u\n",
        VK_API_VERSION_MINOR(api),unsigned(request),unsigned(d.calibratedTimestamps),unsigned(p.readyValid),bits);
}
}

int main()try{
    synthetic();
    for(auto api:{VK_API_VERSION_1_2,VK_API_VERSION_1_4}){
        for(bool dynamics:{false,true}) {
            actual(api,false,dynamics);
            actual(api,true,dynamics);
        }
    }
    studio_test::check(!studio_test::validationErrors&&!studio_test::validationWarnings,"unexpected Vulkan diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"FAIL: %s\n",e.what());
    return 1;
}
