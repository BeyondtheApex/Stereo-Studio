#pragma once
#include "gpu/Device.hpp"
#include "gpu/UploadBatch.hpp"
#include <algorithm>
#include <bit>

namespace studio::bridge::character_upload {
// A transfer becomes visible to any later vertex, index or storage reader.
// The scene recorder also uses this after replacing a subset of a cold page.
inline void publish(VkCommandBuffer cmd,VkBuffer buffer){
    VkBufferMemoryBarrier2 b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    b.srcStageMask=VK_PIPELINE_STAGE_2_COPY_BIT;b.srcAccessMask=VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.dstStageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;b.dstAccessMask=VK_ACCESS_2_MEMORY_READ_BIT;
    b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;b.buffer=buffer;b.size=VK_WHOLE_SIZE;
    VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};info.bufferMemoryBarrierCount=1;info.pBufferMemoryBarriers=&b;
    vkCmdPipelineBarrier2(cmd,&info);
}
inline void copyGeometry(VkCommandBuffer cmd,const Buffer& source,Buffer& dest){
    VkBufferCopy op{0,0,source.bytes};
    vkCmdCopyBuffer(cmd,source.handle,dest.handle,1,&op);
    publish(cmd,dest.handle);
}
inline void copyImage(VkCommandBuffer cmd,const Buffer& source,Image& im){
    constexpr auto target=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,read=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    constexpr auto sample=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    int w=int(im.extent.width),h=int(im.extent.height);
    const uint32_t levels=im.mips;
    im.to(cmd,target);
    VkBufferImageCopy cp{};cp.imageExtent={uint32_t(w),uint32_t(h),1};cp.imageSubresource={im.aspect,0,0,1};
    vkCmdCopyBufferToImage(cmd,source.handle,im.handle,target,1,&cp);
    for(uint32_t i=1;i<levels;++i){
        transition(cmd,im.handle,im.aspect,target,read,1,1,i-1);
        VkImageBlit op{};op.srcSubresource={im.aspect,i-1,0,1};op.dstSubresource={im.aspect,i,0,1};
        op.srcOffsets[1]={w,h,1};w=std::max(1,w/2);h=std::max(1,h/2);op.dstOffsets[1]={w,h,1};
        vkCmdBlitImage(cmd,im.handle,read,im.handle,target,1,&op,VK_FILTER_LINEAR);
        transition(cmd,im.handle,im.aspect,read,sample,1,1,i-1);
    }
    transition(cmd,im.handle,im.aspect,target,sample,1,1,levels-1);im.layout=sample;
}
using Geometry=gpu::UploadBatch<Buffer,copyGeometry>;
using Textures=gpu::UploadBatch<Image,copyImage>;
inline Image texture(Device& device,uint32_t w,uint32_t h,bool srgb){
    const uint32_t levels=std::bit_width(std::max(w,h));
    return device.image({w,h},srgb?VK_FORMAT_R8G8B8A8_SRGB:VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT,1,levels);
}
} // namespace studio::bridge::character_upload
