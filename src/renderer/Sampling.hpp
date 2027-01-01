#pragma once
#include "contracts/generated/RendererIR.hpp"
#include <vulkan/vulkan_core.h>
#include <cmath>
#include <compare>
#include <stdexcept>

namespace studio::render {
inline VkCompareOp compareOp(wire::RenderCompare op){
    using wire::RenderCompare;
    switch(op){
    case RenderCompare::Less:return VK_COMPARE_OP_LESS;
    case RenderCompare::LessEqual:return VK_COMPARE_OP_LESS_OR_EQUAL;
    case RenderCompare::Equal:return VK_COMPARE_OP_EQUAL;
    case RenderCompare::Greater:return VK_COMPARE_OP_GREATER;
    case RenderCompare::GreaterEqual:return VK_COMPARE_OP_GREATER_OR_EQUAL;
    case RenderCompare::Always:return VK_COMPARE_OP_ALWAYS;
    }
    throw std::invalid_argument("Invalid depth comparison");
}
// Interned in the plan, resolved against the device before entering its
// sampler cache. No descriptor or cache lookup is needed during recording.
struct Sampling {
    VkFilter min=VK_FILTER_NEAREST,mag=VK_FILTER_NEAREST;
    VkSamplerMipmapMode mip=VK_SAMPLER_MIPMAP_MODE_NEAREST;
    VkSamplerAddressMode u=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,v=u,w=u;
    float minLod{},maxLod{},bias{},anisotropy{1};
    std::optional<VkCompareOp> compare;
    auto operator<=>(const Sampling&)const=default;
    static Sampling of(const wire::RenderArgument& arg){
        using namespace wire;
        Sampling s{};
        if(!arg.sampling){
            const auto type=arg.sampler.value_or(RenderSampler::NearestClamp);
            if(type!=RenderSampler::NearestClamp){
                s.min=s.mag=VK_FILTER_LINEAR;
                s.mip=VK_SAMPLER_MIPMAP_MODE_LINEAR;
            }
            if(type==RenderSampler::TrilinearRepeat){
                s.u=s.v=s.w=VK_SAMPLER_ADDRESS_MODE_REPEAT;
                s.maxLod=16;
                s.anisotropy=0; // The named preset adapts to the enabled device.
            }
            if(type==RenderSampler::ShadowLE)s.compare=VK_COMPARE_OP_LESS_OR_EQUAL;
            return s;
        }
        const auto& v=*arg.sampling;
        auto address=[](std::optional<RenderAddress> mode){
            switch(mode.value_or(RenderAddress::Clamp)){
            case RenderAddress::Clamp:return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            case RenderAddress::Repeat:return VK_SAMPLER_ADDRESS_MODE_REPEAT;
            case RenderAddress::Mirror:return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
            case RenderAddress::Border:return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
            }
            throw std::invalid_argument("Invalid sampler address");
        };
        auto linear=[](std::optional<RenderFilter> f){
            if(f&&*f!=RenderFilter::Linear&&*f!=RenderFilter::Nearest)throw std::invalid_argument("Invalid filter");
            return f==RenderFilter::Linear;
        };
        s.min=linear(v.min)?VK_FILTER_LINEAR:VK_FILTER_NEAREST;
        s.mag=linear(v.mag)?VK_FILTER_LINEAR:VK_FILTER_NEAREST;
        s.mip=linear(v.mip)?VK_SAMPLER_MIPMAP_MODE_LINEAR:VK_SAMPLER_MIPMAP_MODE_NEAREST;
        s.u=address(v.u);s.v=address(v.v);s.w=address(v.w);
        s.minLod=v.minLod.value_or(0);s.maxLod=v.maxLod.value_or(VK_LOD_CLAMP_NONE);
        s.bias=v.bias.value_or(0);s.anisotropy=v.anisotropy.value_or(1);
        if(v.compare)s.compare=compareOp(*v.compare);
        if(!std::isfinite(s.minLod)||!std::isfinite(s.maxLod)||s.minLod<0||s.maxLod<s.minLod||
           !std::isfinite(s.bias)||!std::isfinite(s.anisotropy)||s.anisotropy<1)
            throw std::invalid_argument(arg.name+" invalid sampler range");
        return s;
    }
};
}
