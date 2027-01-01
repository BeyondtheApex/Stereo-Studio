#pragma once
#include <PxVulkanDevice.h>
#include <array>
#include <cstdint>
#include <utility>

namespace studio::physics_detail {

struct SceneAllocation {
    VkDeviceMemory memory{};
    VkDeviceSize allocation{};
    uint32_t memoryType=UINT32_MAX;
};

// Private to a single Physics::Impl and its Vulkan device. The caller
// retires graphics readers before reset. PhysicsBuffers drains the remaining
// copies before the window opens. No handles cross into a second world.
class SceneReuse {
public:
    enum class Role : unsigned { Publication, Dynamics };
    explicit SceneReuse(VkDevice device):device_(device) {}
    SceneReuse(const SceneReuse&)=delete;
    SceneReuse& operator=(const SceneReuse&)=delete;
    ~SceneReuse(){close();}

    struct Window {
        SceneReuse& owner;
        ~Window(){owner.close();}
    };
    bool active() const { return context_!=nullptr; }
    bool open(physx::PxVulkanContext* ctx) {
#if defined(PX_VULKAN_SCENE_REUSE)
        if(!active() && ctx && physx::PxBeginVulkanSceneReuse(*ctx,128ull<<20,128))
            context_=ctx;
        return context_ && context_==ctx;
#else
        (void)ctx;
        return false;
#endif
    }
    void close() {
        releaseIdle();
#if defined(PX_VULKAN_SCENE_REUSE)
        if(context_) physx::PxEndVulkanSceneReuse(*context_);
#endif
        context_=nullptr;
    }

    VkResult makePool(Role role, const VkCommandPoolCreateInfo& info, VkCommandPool& pool) {
        auto& retired=pools_[static_cast<unsigned>(role)];
        if(retired) {
            pool=std::exchange(retired,VK_NULL_HANDLE);
            return VK_SUCCESS;
        }
        const auto result=vkCreateCommandPool(device_,&info,nullptr,&pool);
        if(result!=VK_SUCCESS)pool=VK_NULL_HANDLE;
        return result;
    }
    void releasePool(Role role,VkCommandPool pool) {
        auto& retired=pools_[static_cast<unsigned>(role)];
        if(active() && !retired && vkResetCommandPool(device_,pool,0)==VK_SUCCESS)
            retired=pool;
        else vkDestroyCommandPool(device_,pool,nullptr);
    }

    struct Requirements {
        VkMemoryRequirements memory{};
        bool dedicated{};
    };
    Requirements requirements(VkBuffer buffer) const {
        VkBufferMemoryRequirementsInfo2 info{VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2};
        info.buffer=buffer;
        VkMemoryDedicatedRequirements dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
        VkMemoryRequirements2 result{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
        result.pNext=&dedicated;
        vkGetBufferMemoryRequirements2(device_,&info,&result);
        return {result.memoryRequirements,dedicated.requiresDedicatedAllocation!=0};
    }

    // Storage and transfer buffers only, with no device addresses,
    // extensions or external allocations. Always bind a fresh VkBuffer.
    VkResult bind(VkBuffer buffer, const Requirements& req, uint32_t type, SceneAllocation& out) {
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.buffer=buffer;
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        info.memoryTypeIndex=type;
        info.allocationSize=req.memory.size;
        if(req.dedicated)info.pNext=&dedicated;
        VkDeviceMemory memory{};
        if(!req.dedicated) {
            for(size_t i=count_;i;--i) {
                const auto& block=blocks_[i-1];
                if(block.memoryType!=type || block.allocation!=info.allocationSize)continue;
                memory=block.memory;
                bytes_-=block.allocation;
                blocks_[i-1]=blocks_[--count_];
                break;
            }
        }
        if(!memory) {
            auto status=vkAllocateMemory(device_,&info,nullptr,&memory);
            if(active() && status!=VK_SUCCESS && (count_ || pools_[0] || pools_[1]) &&
               (status==VK_ERROR_OUT_OF_DEVICE_MEMORY || status==VK_ERROR_OUT_OF_HOST_MEMORY ||
                status==VK_ERROR_TOO_MANY_OBJECTS)) {
                releaseIdle();
                status=vkAllocateMemory(device_,&info,nullptr,&memory);
            }
            if(status!=VK_SUCCESS)return status;
        }
        const auto status=vkBindBufferMemory(device_,buffer,memory,0);
        if(status==VK_SUCCESS)out={memory,info.allocationSize,req.dedicated ? UINT32_MAX : type};
        else vkFreeMemory(device_,memory,nullptr);
        return status;
    }
    void release(const SceneAllocation& block) {
        if(active() && block.memoryType!=UINT32_MAX && count_<blocks_.size() &&
           block.allocation<=(16ull<<20)-bytes_) {
            blocks_[count_++]=block;
            bytes_+=block.allocation;
        } else vkFreeMemory(device_,block.memory,nullptr);
    }

private:
    void releaseIdle() {
        for(auto& pool:pools_)if(pool)
            vkDestroyCommandPool(device_,std::exchange(pool,VK_NULL_HANDLE),nullptr);
        while(count_)vkFreeMemory(device_,blocks_[--count_].memory,nullptr);
        bytes_=0;
    }
    VkDevice device_{};
    physx::PxVulkanContext* context_{};
    std::array<VkCommandPool,2> pools_{};
    std::array<SceneAllocation,48> blocks_{};
    size_t count_{};
    VkDeviceSize bytes_{};
};
} // namespace studio::physics_detail
