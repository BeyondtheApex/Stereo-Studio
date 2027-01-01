#include "MappedPool.hpp"
#include <algorithm>
#include <bit>
#include <new>

namespace studio::gpu {
void MappedPool::Ranges::clear(VmaAllocator allocator)noexcept{
    for(auto pool:blocks)if(pool)vmaDestroyPool(allocator,pool);
    *this={};
}
void MappedPool::reset()noexcept{
    if(ranges_){
        for(auto& ranges:*ranges_)ranges.clear(allocator_);
        ranges_.reset();
    }
    allocator_={};
}

VkResult MappedPool::allocate(const VkMemoryRequirements& req,VmaAllocation& allocation,
                              VmaAllocationInfo& info)noexcept{
    if(!req.size||!std::has_single_bit(req.alignment)||!std::has_single_bit(req.memoryTypeBits))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    const auto type=uint32_t(std::countr_zero(req.memoryTypeBits));
    const VkPhysicalDeviceMemoryProperties* memory{};
    vmaGetMemoryProperties(allocator_,&memory);
    if(type>=memory->memoryTypeCount)return VK_ERROR_FEATURE_NOT_PRESENT;
    const auto properties=memory->memoryTypes[type].propertyFlags;
    VmaAllocationCreateInfo request{};
    request.flags=VMA_ALLOCATION_CREATE_MAPPED_BIT;
    constexpr VkDeviceSize compactLimit=8u<<20;
    if(properties&VK_MEMORY_PROPERTY_HOST_CACHED_BIT){
        // First borrow spare capacity from other users of this VMA allocator.
        request.flags|=VMA_ALLOCATION_CREATE_NEVER_ALLOCATE_BIT;
        auto result=vmaAllocateMemory(allocator_,&req,&request,&allocation,&info);
        if(result!=VK_ERROR_OUT_OF_DEVICE_MEMORY)return result;
        request.flags=VMA_ALLOCATION_CREATE_MAPPED_BIT;
        std::lock_guard lock(mutex_);
        if(!ranges_&&req.size<=compactLimit)ranges_.reset(new(std::nothrow) Types{});
        if(!ranges_)return vmaAllocateMemory(allocator_,&req,&request,&allocation,&info);
        auto& ranges=(*ranges_)[type];
        for(size_t i=0;i<ranges.blocks.size();++i){
            auto& block=ranges.blocks[i];
            const bool creating=!block;
            if(creating){
                // Discover the size class only on pressure. The head reserves
                // room for small records. On overflow cover four records in
                // the larger observed class, including the initial block.
                // Allow two larger pages, one at a time. Retire both with
                // the last user so a transient burst does not pin a block.
                if(req.size>compactLimit&&i<2)break;
                if(!i)ranges.bytes[i]=req.size+reserveBytes;
                if(i==1){
                    const auto sizeClass=std::min(compactLimit,std::bit_ceil(std::max(req.size,ranges.bytes[0])));
                    ranges.bytes[i]=4*sizeClass-ranges.bytes[0];
                }
                if(i==2)ranges.bytes[i]=2*(ranges.bytes[0]+ranges.bytes[1]);
                if(req.size>ranges.bytes[i])break;
                VmaPoolCreateInfo create{};
                create.memoryTypeIndex=type;
                create.blockSize=ranges.bytes[i];
                create.maxBlockCount=i==2?2:1;
                create.flags=VMA_POOL_CREATE_IGNORE_BUFFER_IMAGE_GRANULARITY_BIT;
                result=vmaCreatePool(allocator_,&create,&block);
                if(result!=VK_SUCCESS)return result;
            }
            if(req.size>ranges.bytes[i])continue;
            request.pool=block;
            request.pUserData=this;
            result=vmaAllocateMemory(allocator_,&req,&request,&allocation,&info);
            if(result==VK_SUCCESS)++ranges.active;
            if(result!=VK_ERROR_OUT_OF_DEVICE_MEMORY)return result;
            // If backing even this fresh block failed, allow VMA to try a
            // smaller allocation instead of requesting another larger block.
            if(creating){
                vmaDestroyPool(allocator_,block);
                block={};
                break;
            }
        }
        request.pool={};
        request.pUserData={};
    }
    return vmaAllocateMemory(allocator_,&req,&request,&allocation,&info);
}

void MappedPool::release(VmaAllocation allocation)noexcept{
    if(!allocation)return;
    VmaAllocationInfo info{};
    vmaGetAllocationInfo(allocator_,allocation,&info);
    if(info.pUserData!=this){
        vmaFreeMemory(allocator_,allocation);
        return;
    }
    std::lock_guard lock(mutex_);
    vmaFreeMemory(allocator_,allocation);
    auto& ranges=(*ranges_)[info.memoryType];
    // Never pin a high-water mark after the last consumer retires.
    if(!--ranges.active&&ranges.blocks[1])ranges.clear(allocator_);
}
}
