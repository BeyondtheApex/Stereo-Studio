#pragma once
#include "gpu/Device.hpp"
#include <mutex>

namespace studio::gpu::test {
// Enqueue an unsignalled timeline wait immediately before the application
// submits a prepared render. This exercises the actual frame retirement path.
struct DelayedQueue {
    Device& vk;
    VkSemaphore gate{};
    VkFence fence{};
    bool submitted{};
    void hold(bool producer=false){
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        info.pNext=&type;
        STUDIO_VK(vkCreateSemaphore(vk.dev,&info,nullptr,&gate));
        VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        STUDIO_VK(vkCreateFence(vk.dev,&fc,nullptr,&fence));
        const uint64_t value=1;
        const VkPipelineStageFlags stage=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkTimelineSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        timeline.waitSemaphoreValueCount=1;
        timeline.pWaitSemaphoreValues=&value;
        VkSubmitInfo wait{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        wait.pNext=&timeline;
        wait.waitSemaphoreCount=1;
        wait.pWaitSemaphores=&gate;
        wait.pWaitDstStageMask=&stage;
        std::lock_guard lock(producer?vk.producerMutex():vk.queueMutex);
        STUDIO_VK(vkQueueSubmit(producer?vk.producerQueue():vk.queue,1,&wait,fence));
        submitted=true;
    }
    VkResult release() noexcept {
        if(!submitted)return VK_SUCCESS;
        VkSemaphoreSignalInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
        signal.semaphore=gate;
        signal.value=1;
        const auto result=vkSignalSemaphore(vk.dev,&signal);
        if(result!=VK_SUCCESS)return result;
        submitted=false;
        return vkWaitForFences(vk.dev,1,&fence,VK_TRUE,10'000'000'000ull);
    }
    ~DelayedQueue(){
        (void)release();
        if(fence)vkDestroyFence(vk.dev,fence,nullptr);
        if(gate)vkDestroySemaphore(vk.dev,gate,nullptr);
    }
};

struct Signal {
    Device& vk;
    VkSemaphore timeline{};
    explicit Signal(Device& device):vk(device){
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,&type};
        STUDIO_VK(vkCreateSemaphore(vk.dev,&info,nullptr,&timeline));
    }
    void release(){
        VkSemaphoreSignalInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
        signal.semaphore=timeline;
        signal.value=1;
        STUDIO_VK(vkSignalSemaphore(vk.dev,&signal));
    }
    ~Signal(){vkDestroySemaphore(vk.dev,timeline,nullptr);}
};

} // namespace studio::gpu::test
