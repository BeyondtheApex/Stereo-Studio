#include "../standard/TableSamples.hpp"
#include <cstdio>

namespace {
using namespace studio;
using namespace studio::render;
void verify(Device& d,const Plan& plan){
    auto& limits=d.indexingLimits;
    // Count the eight declared elements once per set and once per
    // consuming stage. Only the fragment stage adds a color target.
    limits.maxDescriptorSetUpdateAfterBindSampledImages=8;
    limits.maxPerStageDescriptorUpdateAfterBindSampledImages=8;
    limits.maxPerStageUpdateAfterBindResources=9;
    auto refuse=[&](uint32_t& value,const char* message){
        --value;
        tables::reject([&]{Executor invalid(d,plan,1);},message);
        ++value;
    };
    refuse(limits.maxDescriptorSetUpdateAfterBindSampledImages,"descriptor set limit");
    refuse(limits.maxPerStageDescriptorUpdateAfterBindSampledImages,"Per-stage descriptor limit");
    refuse(limits.maxPerStageUpdateAfterBindResources,"Per-stage descriptor limit");
    ensure(!d.updateAfterBindDescriptors,"Cross-stage limit failure retained a pool");
    Executor renderer(d,plan,1);
    auto work=renderer.execute(0).value();
    STUDIO_VK(d.wait(work.point,10'000'000'000ull));
    uint32_t expected=0xff00160b;
    for(uint32_t i=0;i<3;++i){
        auto bytes=renderer.read(work,i).value();
        ensure(bytes.size()==4&&!std::memcmp(bytes.data(),&expected,4),"Wrong vertex/fragment sample");
    }
    auto costs=renderer.costs();
    ensure(costs.descriptorsAllocated==8&&costs.descriptorWrites==7&&costs.lateDescriptorWrites==2,
        "A shared descriptor was counted or written twice");
    std::puts("shared=2 active=2 allocated=8 writes=7 late=2 outputs=3");
}
}
int main(int argc,char** argv)try{
    ensure(argc==2,"Expected shared image table plan");
    auto plan=Plan::load(argv[1]);
    Device d;
    DeviceBootstrap request;
    request.images=plan.imageFeatures();
    d.init(request,true,UINT32_MAX,14);
    if(d.images.permits(request.images))verify(d,plan);
    else std::puts("Optional shared-table features unavailable");
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Shared table diagnostics");
    return 0;
}catch(const std::exception& e){std::fprintf(stderr,"Shared tables: %s\n",e.what());return 1;}
