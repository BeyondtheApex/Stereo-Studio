#pragma once
#include "Device.hpp"
#include "ImageFormats.hpp"
#include <algorithm>
#include <bit>

namespace studio::gpu::allocation {
// Budget checks and VMA allocation must use the same creation parameters.
inline VkBufferCreateInfo bufferInfo(VkDeviceSize size,VkBufferUsageFlags usage){
    VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size=size;ci.usage=usage;
    return ci;
}
inline VkImageCreateInfo imageInfo(VkExtent2D size,VkFormat format,VkImageUsageFlags flags,
                                   uint32_t layers,uint32_t mips,VkSampleCountFlagBits samples,ImageShape shape={}){
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.flags=shape.cube?VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT:0;
    ci.imageType=shape.depth?VK_IMAGE_TYPE_3D:VK_IMAGE_TYPE_2D;
    ci.format=format;ci.extent={size.width,size.height,shape.slices(0)};
    ci.mipLevels=mips;ci.arrayLayers=layers;
    ci.samples=samples;ci.tiling=VK_IMAGE_TILING_OPTIMAL;ci.usage=flags;
    return ci;
}
// Every allocation here uses a single non-sparse binding. This is a
// per-allocation hardware limit, independent of VMA's current heap budget.
inline VkDeviceSize admitted(const Device& d,VkDeviceSize size){
    if(!size||size>d.maxMemoryAllocationSize)
        throw std::invalid_argument("GPU resource exceeds maxMemoryAllocationSize");
    return size;
}
inline VkDeviceSize bytes(const Device& device,const VkBufferCreateInfo& info){
    if(!info.size||!info.usage||info.size>device.maxBufferSize)
        throw std::invalid_argument("Invalid GPU buffer size or usage");
    constexpr auto addressUsage=VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT|
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR|
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR;
    if((info.usage&addressUsage)&&!device.raySupport)
        throw std::invalid_argument("Device address storage requires optional acceleration structures");
    VkDeviceBufferMemoryRequirements request{VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS};
    request.pCreateInfo=&info;
    VkMemoryRequirements2 result{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
    vkGetDeviceBufferMemoryRequirements(device.dev,&request,&result);
    return admitted(device,result.memoryRequirements.size);
}
inline VkDeviceSize bytes(const Device& device,const VkImageCreateInfo& info){
    auto [w,h,depth]=info.extent;
    ImageShape shape{info.imageType==VK_IMAGE_TYPE_3D?depth:0u,bool(info.flags&VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT)};
    if(!shape.valid({w,h},info.arrayLayers,info.mipLevels,info.samples)||!info.usage||
       (!shape.depth&&(depth!=1||info.imageType!=VK_IMAGE_TYPE_2D))||
       (shape.depth&&(info.usage&(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT|
                                VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT))))
        throw std::invalid_argument("Invalid GPU image shape");
    if(blockTexture(info.format)&&(!device.images.compressedBC||info.samples!=VK_SAMPLE_COUNT_1_BIT||
       (info.usage&~(VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT))))
        throw std::invalid_argument("BC image requires enabled compression and sample or transfer usage");
    auto support=imageSupport(device.gpu,info.format,info.usage,info.imageType,info.flags);
    const auto& limits=support.limits;
    if(info.tiling!=VK_IMAGE_TILING_OPTIMAL||w>limits.maxExtent.width||h>limits.maxExtent.height||depth>limits.maxExtent.depth||
       info.arrayLayers>limits.maxArrayLayers||info.mipLevels>limits.maxMipLevels||
       !(limits.sampleCounts&info.samples))
        throw std::invalid_argument("Unsupported GPU image shape");
    // Valid individual axes can still exceed the allocation limit when
    // combined. Query actual device bytes, including padding and all mips.
    VkDeviceImageMemoryRequirements request{VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS};
    request.pCreateInfo=&info;
    VkMemoryRequirements2 result{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
    vkGetDeviceImageMemoryRequirements(device.dev,&request,&result);
    return admitted(device,result.memoryRequirements.size);
}
// Keep the checked shape immutable. A pool can allocate any number of slots
// from it without repeating the driver's format and memory queries.
class ImageRequest {
    Device& device;
    const VkExtent2D size;
    const VkFormat format;
    const VkImageUsageFlags flags;
    const uint32_t layers,mips;
    const VkSampleCountFlagBits samples;
    const ImageShape shape;
    VkImageCreateInfo info()const{return imageInfo(size,format,flags,layers,mips,samples,shape);}
public:
    const VkDeviceSize required;
    VkImageCreateInfo description()const{return info();}
    ImageRequest(Device& d,VkExtent2D extent,VkFormat f,VkImageUsageFlags use,
                 uint32_t count,uint32_t levels,VkSampleCountFlagBits sampleCount,ImageShape dimensions={})
        :device(d),size(extent),format(f),flags(use),layers(count),mips(levels),samples(sampleCount),shape(dimensions),
         required(bytes(d,info())){}
    size_t subresources()const noexcept{return size_t(layers)*mips;}
    Image create(bool forceArray=false)const;
};
}
