#pragma once
#include "ExternalMemory.hpp"

namespace studio::gpu::interop {
// Precompute one pair of whole-object barriers per imported slot.
// Both the host and a direct adapter use the same ownership granularity.
struct Transfer {
    std::vector<VkImageMemoryBarrier2> images;
    std::vector<VkBufferMemoryBarrier2> buffers;
    void record(VkCommandBuffer cmd)const{
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount=uint32_t(images.size());
        dep.pImageMemoryBarriers=images.data();
        dep.bufferMemoryBarrierCount=uint32_t(buffers.size());
        dep.pBufferMemoryBarriers=buffers.data();
        vkCmdPipelineBarrier2(cmd,&dep);
    }
};
struct Ownership {
    Transfer release,acquire;
    void add(uint32_t queue,const Resources::Mounted& object,VkImageLayout layout){
        auto family=[&](auto& b,bool outgoing){
            b.srcQueueFamilyIndex=outgoing?queue:VK_QUEUE_FAMILY_EXTERNAL;
            b.dstQueueFamilyIndex=outgoing?VK_QUEUE_FAMILY_EXTERNAL:queue;
            // The opaque queue consumes the whole allocation in COMMON.
            // Sync2 transfer scopes omit the nonparticipating endpoint.
            if(outgoing){
                b.srcStageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                b.srcAccessMask=VK_ACCESS_2_MEMORY_READ_BIT|VK_ACCESS_2_MEMORY_WRITE_BIT;
            }else{
                b.dstStageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
                b.dstAccessMask=VK_ACCESS_2_MEMORY_READ_BIT|VK_ACCESS_2_MEMORY_WRITE_BIT;
            }
        };
        for(bool outgoing:{true,false}){
            auto& list=outgoing?release:acquire;
            if(object.format){
                VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
                family(b,outgoing);
                b.image=object.image;
                b.oldLayout=outgoing?layout:VK_IMAGE_LAYOUT_GENERAL;
                b.newLayout=outgoing?VK_IMAGE_LAYOUT_GENERAL:layout;
                b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,object.layers};
                list.images.push_back(b);
            }else{
                VkBufferMemoryBarrier2 b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
                family(b,outgoing);
                b.buffer=object.buffer;b.size=object.size;
                list.buffers.push_back(b);
            }
        }
    }
};
}
