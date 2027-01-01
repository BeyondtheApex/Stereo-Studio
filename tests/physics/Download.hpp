#pragma once
#include "Device.hpp"
#include "bridge/SolverBarriers.hpp"

namespace studio_test {
struct P4 {float x,y,z,w;};
struct Download {
    const PhysicsDevice& d;
    VkCommandPool pool{};
    VkCommandBuffer cmd{};
    VkFence fence{};
    VkBuffer transfer{};
    VkDeviceMemory memory{};
    void* mapped{};
    static constexpr uint32_t bytes=1u<<16;
    const VkDeviceSize capacity;
    explicit Download(const PhysicsDevice& dev,VkDeviceSize size=bytes):d(dev),capacity(size) {}
    void init() {
        VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        ci.queueFamilyIndex=d.family;
        ci.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        vk(vkCreateCommandPool(d.device,&ci,nullptr,&pool),"create test pool");
        VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ca.commandPool=pool; ca.commandBufferCount=1; ca.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        vk(vkAllocateCommandBuffers(d.device,&ca,&cmd),"allocate test command");
        VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        vk(vkCreateFence(d.device,&fc,nullptr,&fence),"create test fence");
        VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bc.size=capacity;
        bc.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        vk(vkCreateBuffer(d.device,&bc,nullptr,&transfer),"create staging");
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(d.device,transfer,&req);
        VkPhysicalDeviceMemoryProperties mp{};
        vkGetPhysicalDeviceMemoryProperties(d.physicalDevice,&mp);
        constexpr auto flags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        uint32_t type=0;
        for (;type<mp.memoryTypeCount;type++)
            if ((req.memoryTypeBits&(1u<<type)) && (mp.memoryTypes[type].propertyFlags&flags)==flags) break;
        check(type<mp.memoryTypeCount,"no coherent memory");
        VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ma.allocationSize=req.size;
        ma.memoryTypeIndex=type;
        vk(vkAllocateMemory(d.device,&ma,nullptr,&memory),"allocate staging");
        vk(vkBindBufferMemory(d.device,transfer,memory,0),"bind staging");
        vk(vkMapMemory(d.device,memory,0,VK_WHOLE_SIZE,0,&mapped),"map staging");
    }

    void begin() {
        vk(vkResetCommandBuffer(cmd,0),"reset test");
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vk(vkBeginCommandBuffer(cmd,&begin),"begin test");
    }

    std::vector<P4> get(const DynamicsState& s) {
        const auto total=s.pad.range+s.fluid.range;
        check(total && total<capacity && total%sizeof(P4)==0,"invalid publication size");
        begin();
        studio::bridge::recordDynamicsBarrier(cmd,s);
        VkDeviceSize offset=0;
        for (auto range : {s.pad,s.fluid}) {
            if (!range.buffer) continue;
            VkBufferCopy r{range.offset,offset,range.range};
            vkCmdCopyBuffer(cmd,range.buffer,transfer,1,&r);
            offset+=range.range;
        }
        finish();
        std::vector<P4> values(total/sizeof(P4));
        std::memcpy(values.data(),mapped,static_cast<size_t>(total));
        return values;
    }

    std::vector<uint32_t> get(const PhysicsGpuPose& p) {
        check(p.buffer && p.bytes && p.bytes<=capacity && p.bytes%4==0,"invalid rigid view");
        begin();
        studio::bridge::recordPoseBarrier(cmd,p);
        VkBufferCopy r{0,0,p.bytes};
        vkCmdCopyBuffer(cmd,p.buffer,transfer,1,&r);
        finish();
        std::vector<uint32_t> data(p.bytes/4);
        std::memcpy(data.data(),mapped,static_cast<size_t>(p.bytes));
        return data;
    }

    void submit(gpu::TimelinePoint point={}) {
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,
                             0,1,&barrier,0,nullptr,0,nullptr);
        vk(vkEndCommandBuffer(cmd),"end test");
        VkSubmitInfo sub{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        const VkPipelineStageFlags stage=VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkTimelineSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        if(point){
            timeline.waitSemaphoreValueCount=1; timeline.pWaitSemaphoreValues=&point.value;
            sub.pNext=&timeline;
            sub.waitSemaphoreCount=1; sub.pWaitSemaphores=&point.timeline; sub.pWaitDstStageMask=&stage;
        }
        sub.commandBufferCount=1; sub.pCommandBuffers=&cmd;
        vk(vkResetFences(d.device,1,&fence),"reset test fence");
        {
            std::lock_guard lock(*d.queueMutex);
            vk(vkQueueSubmit(d.queue,1,&sub,fence),"submit test");
        }
    }
    void wait() {
        vk(vkWaitForFences(d.device,1,&fence,VK_TRUE,10'000'000'000ull),"wait readback");
    }
    void finish() {submit();wait();}

    ~Download() {
        if (mapped) vkUnmapMemory(d.device,memory);
        if (transfer) vkDestroyBuffer(d.device,transfer,nullptr);
        if (memory) vkFreeMemory(d.device,memory,nullptr);
        if (pool) vkDestroyCommandPool(d.device,pool,nullptr);
        if (fence) vkDestroyFence(d.device,fence,nullptr);
    }
};

} // namespace studio_test
