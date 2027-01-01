#pragma once
#include "gpu/Device.hpp"
#include "gpu/graph/Resources.hpp"
#include <stdexcept>
namespace studio::gpu::test {
template<class F>void rejects(F f,const char* reason){
    try{f();}catch(const std::invalid_argument&){return;}
    throw std::runtime_error(reason);
}
inline Queue queue(Device& d){return d.graphQueue();}
struct Frame {
    Device& device;
    Graph graph;
    // Diagnostic fence keeps the independent legacy observer for comparison.
    VkFence fence{};
    VkCommandPool pool{};
    TimelinePoint point{};
    VkCommandBuffer cmd{};
    bool pending{};
    uint32_t submissions{};
    explicit Frame(Device& d):Frame(d,queue(d)){}
    Frame(Device& d,Queue owner):device(d),graph(owner),pool(d.temporary){
        ensure(d.owns(owner),"Test frame needs a device queue");
        if(owner.handle!=d.queue){
            VkCommandPoolCreateInfo create{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            create.queueFamilyIndex=owner.family;
            STUDIO_VK(vkCreateCommandPool(d.dev,&create,nullptr,&pool));
        }
        VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        STUDIO_VK(vkCreateFence(d.dev,&info,nullptr,&fence));
    }
    Frame(const Frame&)=delete;
    ~Frame(){
        if(pending)vkWaitForFences(device.dev,1,&fence,VK_TRUE,UINT64_MAX);
        if(cmd)vkFreeCommandBuffers(device.dev,pool,1,&cmd);
        if(pool!=device.temporary)vkDestroyCommandPool(device.dev,pool,nullptr);
        vkDestroyFence(device.dev,fence,nullptr);
    }
    void record(){
        ensure(!pending,"Test frame is still in flight");
        if(cmd)vkFreeCommandBuffers(device.dev,pool,1,&cmd);
        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool=pool;alloc.commandBufferCount=1;
        STUDIO_VK(vkAllocateCommandBuffers(device.dev,&alloc,&cmd));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        STUDIO_VK(vkBeginCommandBuffer(cmd,&begin));
        graph.record(cmd);
        STUDIO_VK(vkEndCommandBuffer(cmd));
    }
    void submit(auto& pool,VkSemaphore gate={},TimelinePoint done={}){
        record();submitRecorded(pool,gate,done);
    }
    void submitRecorded(auto& pool,VkSemaphore gate={},TimelinePoint done={},
                        std::span<const VkSemaphoreSubmitInfo> binaryWaits={},
                        std::span<const VkSemaphoreSubmitInfo> binarySignals={}){
        STUDIO_VK(vkResetFences(device.dev,1,&fence));
        QueueBatch batch{"test",cmd,&graph};
        batch.binaryWaits=binaryWaits;batch.binarySignals=binarySignals;
        if(gate){
            batch.wait.semaphore=gate;batch.wait.value=1;
            batch.wait.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        }
        if(done.timeline){
            ensure(done.value!=0,"Expected a nonzero publication signal");
            batch.signal.semaphore=done.timeline;batch.signal.value=done.value;
            batch.signal.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        }
        STUDIO_VK(device.submit(batch,point,fence));
        ++submissions;
        pending=true;
        pool.submitted(point);
    }
    void finish(auto& pool,uint32_t slot){
        STUDIO_VK(vkWaitForFences(device.dev,1,&fence,VK_TRUE,10'000'000'000ull));
        STUDIO_VK(device.wait(point,10'000'000'000ull));
        ensure(pool.retire(slot),"Completion point retired without host visibility");
        pending=false;
    }
};
} // namespace studio::gpu::test
