#pragma once
#include "gpu/Device.hpp"
#include "physics/Physics.hpp"

namespace studio::bridge {
// Pair allocation and binding through the same VMA allocator. Its per-block
// synchronization also covers concurrent graphics and simulation threads.
inline PhysicsDevice::Storage physicsStorage(gpu::MappedPool& pool) noexcept {
    if(!pool.allocator())return {};
    return {&pool,
        [](void* user,VkBuffer buffer,const VkMemoryRequirements& needed,bool host,
           void*& token,void*& mapping) noexcept {
            auto& buffers=*static_cast<gpu::MappedPool*>(user);
            const auto allocator=buffers.allocator();
            VmaAllocationCreateInfo request{};
            VmaAllocation allocation{};
            VmaAllocationInfo info{};
            // A fresh Vulkan query may give a smaller alignment than the
            // CPU packet consumer needs. Preserve the SDK's stronger bound.
            const auto result=host?buffers.allocate(needed,allocation,info):
                vmaAllocateMemory(allocator,&needed,&request,&allocation,&info);
            if(result!=VK_SUCCESS)return result;
            // The SDK consumes this token on both success and failure, after
            // first destroying the buffer. VMA owns the mapping as well.
            token=allocation;
            mapping=host?info.pMappedData:nullptr;
            if(host && !mapping)return VK_ERROR_MEMORY_MAP_FAILED;
            return vmaBindBufferMemory(allocator,allocation,buffer);
        },
        [](void* user,void* token) noexcept {
            static_cast<gpu::MappedPool*>(user)->release(static_cast<VmaAllocation>(token));
        }};
}

// Device::init requires and enables both features, including the XR route.
// A standalone caller describes its own device explicitly instead.
inline PhysicsDevice physicsDevice(const Device& d) noexcept {
    return {.instance=d.instance,.physicalDevice=d.gpu,.device=d.dev,.queue=d.producerQueue(),
            .family=d.family,.apiVersion=d.api,.queueMutex=&d.producerMutex(),
            .timelineSemaphore=d.enabledCore.timelineSemaphore,.synchronization2=d.enabledCore.synchronization2,
            .calibratedTimestamps=d.calibratedClock!=CalibratedClock::None,
            .failedSubmissions=&d.failedSubmissions,.consumer=d.queue,
            .traceSubmissions=d.tracingSubmissions(),.storage=physicsStorage(d.mappedPool)};
}
} // namespace studio::bridge
