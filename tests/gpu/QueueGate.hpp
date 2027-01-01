#pragma once
#include "gpu/Device.hpp"
#include <chrono>
#include <exception>
#include <future>
#include <thread>

namespace studio::gpu::test {
// A host timeline signal delays a real queue reader. A test can give the
// semaphore to its own submit operation, or use hold() before an opaque
// renderer submission. The second form has a watchdog to fail an accidental
// queue drain instead of deadlocking the test process.
class QueueGate {
    Device& device;
    VkFence tail{};
    std::promise<void> open;
    std::jthread watchdog;
    bool timedOut{},holding{};
    VkResult signalled{};
    VkResult raise()const{
        VkSemaphoreSignalInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
        info.semaphore=handle;info.value=1;
        return vkSignalSemaphore(device.dev,&info);
    }
    void unblock(){
        if(!watchdog.joinable())return;
        open.set_value();
        watchdog.join();
    }
public:
    VkSemaphore handle{};
    explicit QueueGate(Device& d):device(d){
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo create{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,&type};
        STUDIO_VK(vkCreateSemaphore(d.dev,&create,nullptr,&handle));
    }
    QueueGate(const QueueGate&)=delete;
    void signal()const{
        ensure(!holding,"Use release for an opaque submission");
        STUDIO_VK(raise());
    }
    void hold(){
        ensure(!holding,"Queue gate is single use");
        holding=true;
        watchdog=std::jthread([this]{
            timedOut=open.get_future().wait_for(std::chrono::seconds(3))==std::future_status::timeout;
            signalled=raise();
        });
        uint64_t value=1;
        VkTimelineSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        wait.waitSemaphoreValueCount=1;wait.pWaitSemaphoreValues=&value;
        VkPipelineStageFlags stages=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,&wait};
        submit.waitSemaphoreCount=1;submit.pWaitSemaphores=&handle;submit.pWaitDstStageMask=&stages;
        std::lock_guard lock(device.queueMutex);
        STUDIO_VK(vkQueueSubmit(device.queue,1,&submit,VK_NULL_HANDLE));
    }
    void afterSubmit(){
        ensure(watchdog.joinable()&&!tail,"Expected one active queue gate");
        VkFenceCreateInfo create{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        STUDIO_VK(vkCreateFence(device.dev,&create,nullptr,&tail));
        VkSubmitInfo empty{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        std::lock_guard lock(device.queueMutex);
        STUDIO_VK(vkQueueSubmit(device.queue,1,&empty,tail));
    }
    void release(){
        ensure(watchdog.joinable()&&tail,"Expected an opaque submission");
        bool pending=vkGetFenceStatus(device.dev,tail)==VK_NOT_READY;
        unblock();
        STUDIO_VK(signalled);
        ensure(!timedOut&&pending,"Operation waited for a queue it must leave in flight");
    }
    ~QueueGate(){
        unblock();
        if(holding||std::uncaught_exceptions()){
            std::lock_guard lock(device.queueMutex);
            vkQueueWaitIdle(device.queue);
            vkDestroyFence(device.dev,tail,nullptr);
        }
        vkDestroySemaphore(device.dev,handle,nullptr);
    }
};
}
