// Probe the declarations of actual logical devices. No simulated capabilities
// and no SDK-specific symbols are required in this consuming executable.
#include "Device.hpp"
#include "bridge/PhysicsDevice.hpp"
#include <cstdio>
#include <string_view>

namespace {
using namespace studio;
using studio_test::check;
using studio_test::vk;

template<class F>
void reject(F&& action,std::string_view reason){
    try{action();}
    catch(const std::exception& e){
        if(std::string_view(e.what()).contains(reason)){
            std::printf("capability_rejected %s\n",e.what());
            return;
        }
        throw;
    }
    throw std::runtime_error("Invalid device declaration accepted");
}
void exercise(const PhysicsDevice& d){
    PhysicsConfig config;
    config.enableProfiling=true;
    Physics solver(d,config);
    auto sample=solver.step({.target=config.handStart});
    check(sample.tick==1&&sample.gpu.buffer&&sample.gpu.deviceSolved,"No Direct submission");
    const auto copy=solver.publish(1);
    check(copy.tick==sample.tick&&copy.gpu.buffer&&copy.gpu.buffer!=sample.gpu.buffer&&
          solver.lastPublish().path==PhysicsPublishPath::Copy,"No slot replication");
    const auto stats=solver.metrics();
    check(stats.steps==1&&stats.sdkSubmissions&&!stats.errors&&!stats.warnings,"Direct capability diagnostics");
    std::printf("capability_result steps=%llu sdk=%llu errors=%llu warnings=%llu\n",
                stats.steps,stats.sdkSubmissions,stats.errors,stats.warnings);
}
void borrowed(const char* name,uint32_t api,bool timeline,bool sync,bool secondary){
    studio_test::TestDevice host;
    host.init(true,api,timeline,sync,false,secondary);
    auto d=host.borrowed;
    d.traceSubmissions=true;
    VkPhysicalDeviceSynchronization2Features syn{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
    VkPhysicalDeviceTimelineSemaphoreFeatures time{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    if(api>=VK_API_VERSION_1_3)time.pNext=&syn;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,&time};
    vkGetPhysicalDeviceFeatures2(d.physicalDevice,&features);
    unsigned support=unsigned(bool(time.timelineSemaphore))|(unsigned(bool(syn.synchronization2))<<1);
    std::printf("capability_case name=%s available=%u requested=%u peer=%u\n",name,support,
                unsigned(timeline)|(unsigned(sync)<<1),unsigned(bool(d.consumer)));
    if(d.consumer){
        auto bad=d;bad.timelineSemaphore=false;
        reject([&]{Physics solver(bad);},"enabled timeline");
    }
    if(api==VK_API_VERSION_1_2){
        auto bad=d;bad.synchronization2=true;
        reject([&]{Physics solver(bad);},"at least 1.3");
        bad=d;bad.apiVersion=VK_API_VERSION_1_1;
        reject([&]{Physics solver(bad);},"1.2+");
    }
    exercise(d);
}
void engine(bool custom){
    std::printf("capability_case name=%s available=3 requested=3 peer=0\n",custom?"callback":"engine");
    Device device;
    DeviceBootstrap boot;
    if(custom)boot.createDevice=[](auto physical,auto& info,auto& logical){
        vk(vkCreateDevice(physical,&info,nullptr,&logical),"host device");
    };
    device.init(boot,true,0,14);
    check(device.supportedCore.complete()&&device.enabledCore.complete(),"Missing negotiated core features");
    const auto d=bridge::physicsDevice(device);
    check(d.timelineSemaphore&&d.synchronization2&&d.traceSubmissions,"Lost enabled synchronization features");
    exercise(d);

    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool=device.temporary;ai.commandBufferCount=1;ai.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    VkCommandBuffer cmd{};
    vk(vkAllocateCommandBuffers(device.dev,&ai,&cmd),"probe allocation");
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vk(vkBeginCommandBuffer(cmd,&begin),"probe begin");
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    vkCmdPipelineBarrier2(cmd,&dep);
    vk(vkEndCommandBuffer(cmd),"probe end");
    gpu::TimelinePoint point;
    vk(device.submit({.source="capability",.command=cmd},point),"probe submit");
    check(point&&point.value&&device.issued(point),"No completion point");
    vk(device.finish(point),"probe wait");
    vkFreeCommandBuffers(device.dev,device.temporary,1,&cmd);
    device.destroy();
    check(!device.validationErrors&&!device.validationWarnings,"Renderer validation diagnostics");
}
void missing(){
    Device device;
    DeviceBootstrap boot;
    boot.createDevice=[](auto physical,auto& info,auto& logical){
        auto* first=static_cast<const VkBaseInStructure*>(info.pNext);
        check(first->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES,
              "Unexpected host feature list");
        // Create a real device without synchronization2. The host declaration
        // must be rejected before any operation needing this feature.
        info.pNext=first->pNext;
        vk(vkCreateDevice(physical,&info,nullptr,&logical),"test incomplete host declaration");
    };
    reject([&]{device.init(boot,true,0,14);},"required Vulkan feature declaration");
    check(!device.enabledCore.complete()&&!device.queue,"Used a rejected device");
    device.destroy();
    check(!device.validationErrors&&!device.validationWarnings,"Rejected device triggered validation diagnostics");
}
}

int main()try{
    missing();
    borrowed("v12-basic",VK_API_VERSION_1_2,false,false,false);
    borrowed("v12-timeline",VK_API_VERSION_1_2,true,false,false);
    borrowed("v14-basic",VK_API_VERSION_1_4,false,false,false);
    borrowed("v14-sync",VK_API_VERSION_1_4,false,true,false);
    borrowed("v14-both",VK_API_VERSION_1_4,true,true,true);
    engine(false);
    engine(true);
    check(!studio_test::validationErrors&&!studio_test::validationWarnings,"Borrowed device validation diagnostics");
    std::puts("PASS native device declarations");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"FAIL %s\n",e.what());
    return 1;
}
