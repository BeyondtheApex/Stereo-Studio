#pragma once
#include <vulkan/vulkan.h>
#include <cstdint>

namespace studio::gpu {

// Borrowed completion of one submitted batch. The producer owns the semaphore,
// its strictly increasing signal values and its lifetime on the same device.
// An empty point carries no readiness information. Only its owner can give
// that absence a meaning (for example a synchronous, host-completed upload).
struct TimelinePoint {
    VkSemaphore timeline{};
    uint64_t value{};
    explicit operator bool()const noexcept{return timeline&&value;}
    bool operator==(const TimelinePoint&)const = default;
    VkResult query(VkDevice device,uint64_t* observed=nullptr)const noexcept{
        if(!device||!*this)return VK_ERROR_INITIALIZATION_FAILED;
        uint64_t completed{};
        const auto r=vkGetSemaphoreCounterValue(device,timeline,&completed);
        if(observed)*observed=completed;
        return r==VK_SUCCESS&&completed<value?VK_NOT_READY:r;
    }
    VkResult wait(VkDevice device,uint64_t timeoutNs)const noexcept{
        if(!device||!*this)return VK_ERROR_INITIALIZATION_FAILED;
        VkSemaphoreWaitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        info.semaphoreCount=1;
        info.pSemaphores=&timeline;
        info.pValues=&value;
        return vkWaitSemaphores(device,&info,timeoutNs);
    }
};
} // namespace studio::gpu
