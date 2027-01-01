#pragma once
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <bit>

namespace studio::gpu {
// A volume has one array layer. Its depth shrinks with the mip; a cube's
// faces remain layers. Zero depth is the ordinary 2D representation.
struct ImageShape {
    uint32_t depth{};
    bool cube{};
    bool operator==(const ImageShape&)const=default;
    uint32_t slices(uint32_t level)const noexcept{return std::max(1u,depth>>level);}
    VkImageViewType baseType(uint32_t layers)const noexcept{
        return depth?VK_IMAGE_VIEW_TYPE_3D:layers==1?VK_IMAGE_VIEW_TYPE_2D:VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    }
    bool valid(VkExtent2D size,uint32_t layers,uint32_t mips,uint32_t samples)const noexcept{
        return size.width&&size.height&&layers&&mips&&mips<=uint32_t(std::bit_width(std::max({size.width,size.height,depth})))&&
            std::has_single_bit(samples)&&samples<=VK_SAMPLE_COUNT_64_BIT&&
            (samples==1||(!depth&&!cube&&mips==1))&&(!depth||(!cube&&layers==1))&&
            (!cube||(size.width==size.height&&layers%6==0));
    }
    bool accepts(VkImageViewType type,uint32_t first,uint32_t count)const noexcept{
        if(depth)return type==VK_IMAGE_VIEW_TYPE_3D&&first==0&&count==1;
        switch(type){
        case VK_IMAGE_VIEW_TYPE_2D:return count==1;
        case VK_IMAGE_VIEW_TYPE_2D_ARRAY:return count!=0;
        case VK_IMAGE_VIEW_TYPE_CUBE:return cube&&first%6==0&&count==6;
        case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY:return cube&&first%6==0&&count&&count%6==0;
        default:return false;
        }
    }
};
}
