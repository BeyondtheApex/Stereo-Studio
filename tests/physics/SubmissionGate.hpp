#pragma once
#include "Device.hpp"

namespace studio_test {

// Delay a real submission without blocking the host queue guard. Destroy this
// before the waiting async task so exceptions cannot strand that task.
class SubmissionGate {
    const PhysicsDevice& d;
    VkFence fence;
    VkSemaphore gate{};
public:
    SubmissionGate(const PhysicsDevice& device,VkFence borrowed,VkCommandBuffer command={})
        :d(device),fence(borrowed) {
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,&type};
        vk(vkResetFences(d.device,1,&fence),"reset gate fence");
        vk(vkCreateSemaphore(d.device,&ci,nullptr,&gate),"create delay gate");
        const uint64_t value=1;
        const VkPipelineStageFlags stage=command?VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT:VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkTimelineSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        wait.waitSemaphoreValueCount=1;
        wait.pWaitSemaphoreValues=&value;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,&wait};
        submit.waitSemaphoreCount=1;
        submit.pWaitSemaphores=&gate;
        submit.pWaitDstStageMask=&stage;
        if(command){
            submit.commandBufferCount=1;
            submit.pCommandBuffers=&command;
        }
        VkResult result;
        {
            std::lock_guard lock(*d.queueMutex);
            result=vkQueueSubmit(d.queue,1,&submit,fence);
        }
        if(result!=VK_SUCCESS)vkDestroySemaphore(d.device,gate,nullptr);
        vk(result,"submit delayed work");
    }
    SubmissionGate(const SubmissionGate&)=delete;
    SubmissionGate& operator=(const SubmissionGate&)=delete;
    bool pending() const {return vkGetFenceStatus(d.device,fence)==VK_NOT_READY;}
    void open() {
        if(!gate)return;
        VkSemaphoreSignalInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
        signal.semaphore=gate;
        signal.value=1;
        vk(vkSignalSemaphore(d.device,&signal),"open gate");
        vk(vkWaitForFences(d.device,1,&fence,VK_TRUE,10'000'000'000ull),"retire gate");
        vkDestroySemaphore(d.device,gate,nullptr);
        gate={};
    }
    ~SubmissionGate(){open();}
};

} // namespace studio_test
