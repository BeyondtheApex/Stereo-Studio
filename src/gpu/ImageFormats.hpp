#pragma once
#include <vulkan/vulkan.h>
#include <vulkan/utility/vk_format_utils.h>
#include <cstdint>
#include <stdexcept>

namespace studio::gpu {
inline bool blockTexture(VkFormat f)noexcept{
    return f>=VK_FORMAT_BC5_UNORM_BLOCK&&f<=VK_FORMAT_BC7_SRGB_BLOCK;
}
// Tightly packed single-plane transfers. A short mip or an odd outer edge
// consumes its last complete block. A partial interior block is never legal.
inline VkDeviceSize imageBytes(VkFormat f,VkExtent3D extent,uint32_t layers=1,uint32_t samples=1){
    auto block=vkuFormatTexelBlockExtent(f);
    VkDeviceSize size=vkuFormatTexelBlockSize(f);
    if(!size||!block.width||!block.height||block.depth!=1||vkuFormatIsMultiplane(f))
        throw std::invalid_argument("Unsupported texture block layout");
    auto blocks=[](uint32_t n,uint32_t b){return n/b+uint32_t(n%b!=0);};
    for(auto n:{blocks(extent.width,block.width),blocks(extent.height,block.height),extent.depth,layers,samples}){
        if(!n||size>(UINT64_MAX-1)/n)throw std::invalid_argument("Invalid image extent or byte overflow");
        size*=n;
    }
    return size;
}
inline bool blockRange(VkFormat f,VkOffset2D first,VkExtent2D size,VkExtent2D full){
    const auto block=vkuFormatTexelBlockExtent(f);
    auto axis=[](uint32_t offset,uint32_t span,uint32_t end,uint32_t unit){
        return unit&&offset<end&&span&&span<=end-offset&&offset%unit==0&&
               (span%unit==0||span==end-offset);
    };
    return axis(first.x,size.width,full.width,block.width)&&axis(first.y,size.height,full.height,block.height);
}
// Physical format support is independent of enabled device features. The
// shape query covers the *combination* of usages, not just individual bits.
struct ImageSupport {
    VkFormatFeatureFlags2 features{};
    VkImageFormatProperties limits{};
    bool sampled()const{return features&VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT;}
    bool comparison()const{return features&VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_DEPTH_COMPARISON_BIT;}
    bool linear()const{return features&VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT;}
    bool storage()const{return features&VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT;}
    bool color()const{return features&VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT;}
    bool blend()const{return features&VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BLEND_BIT;}
    bool depth()const{return features&VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT;}
    bool copyFrom()const{return features&VK_FORMAT_FEATURE_2_TRANSFER_SRC_BIT;}
    bool copyTo()const{return features&VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT;}
    bool supports(VkImageUsageFlags usage)const{
        return (!(usage&VK_IMAGE_USAGE_SAMPLED_BIT)||sampled())&&
               (!(usage&VK_IMAGE_USAGE_STORAGE_BIT)||storage())&&
               (!(usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)||color())&&
               (!(usage&VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)||depth())&&
               (!(usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT)||copyFrom())&&
               (!(usage&VK_IMAGE_USAGE_TRANSFER_DST_BIT)||copyTo());
    }
};
inline ImageSupport imageSupport(VkPhysicalDevice gpu,VkFormat format,VkImageUsageFlags usage,
                                 VkImageType type=VK_IMAGE_TYPE_2D,VkImageCreateFlags flags=0){
    VkFormatProperties3 fields{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3};
    VkFormatProperties2 properties{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2,&fields};
    vkGetPhysicalDeviceFormatProperties2(gpu,format,&properties);
    ImageSupport info{fields.optimalTilingFeatures};
    if(usage&&info.supports(usage)&&vkGetPhysicalDeviceImageFormatProperties(gpu,format,type,
       VK_IMAGE_TILING_OPTIMAL,usage,flags,&info.limits)!=VK_SUCCESS)info.limits={};
    return info;
}
}
