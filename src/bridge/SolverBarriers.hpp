#pragma once
#include "physics/Physics.hpp"

namespace studio::bridge {

// For direct same-queue command recording outside gpu::Graph. Graph clients
// instead import the producer metadata and let the graph place dependencies.
inline void recordPoseBarrier(VkCommandBuffer cmd,const PhysicsGpuPose& pose) {
    if (!pose.buffer || !pose.bytes) return;
    VkBufferMemoryBarrier b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    b.srcAccessMask=pose.deviceSolved ? VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_HOST_WRITE_BIT;
    b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT;
    b.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    b.buffer=pose.buffer;
    b.offset=0; b.size=pose.bytes;
    vkCmdPipelineBarrier(cmd,
        pose.deviceSolved ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_HOST_BIT,
        VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,0,nullptr,1,&b,0,nullptr);
}

inline void recordDynamicsBarrier(VkCommandBuffer cmd,const DynamicsState& state) {
    VkBufferMemoryBarrier barriers[2]{};
    uint32_t n=0;
    for (auto range:{state.pad,state.fluid}) {
        if (!range.buffer || !range.range) continue;
        auto& b=barriers[n++];
        b.sType=VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT|VK_ACCESS_TRANSFER_READ_BIT;
        b.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.buffer=range.buffer;
        b.offset=range.offset; b.size=range.range;
    }
    if (n) vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_TRANSFER_BIT,
            0,0,nullptr,n,barriers,0,nullptr);
}
} // namespace studio::bridge
