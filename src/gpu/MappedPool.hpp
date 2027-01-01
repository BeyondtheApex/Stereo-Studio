#pragma once
#include <array>
#include <memory>
#include <mutex>
#include <vma/vk_mem_alloc.h>

namespace studio::gpu {
// Host readbacks with a fixed memory type may be the only use of a cached
// heap. Prefer space in existing VMA blocks. Avoid committing a full default
// block just to hold a few mapped records.
class MappedPool {
    VmaAllocator allocator_{};
    struct Ranges {
        std::array<VmaPool,3> blocks{};
        std::array<VkDeviceSize,3> bytes{};
        uint32_t active{};
        void clear(VmaAllocator allocator)noexcept;
    };
    using Types=std::array<Ranges,VK_MAX_MEMORY_TYPES>;
    std::unique_ptr<Types> ranges_;
    std::mutex mutex_;
public:
    static constexpr VkDeviceSize reserveBytes=512u<<10;
    void init(VmaAllocator a)noexcept{allocator_=a;}
    VmaAllocator allocator()const noexcept{return allocator_;}
    void reset()noexcept;
    VkResult allocate(const VkMemoryRequirements& req,VmaAllocation& allocation,VmaAllocationInfo& info)noexcept;
    // Accept both ordinary VMA and mapped allocations from this allocator.
    void release(VmaAllocation allocation)noexcept;
};
} // namespace studio::gpu
