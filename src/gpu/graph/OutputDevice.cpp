#include "OutputDevice.hpp"
#include <algorithm>
#include <stdexcept>

namespace studio::gpu::outputs {
namespace {
constexpr VkImageUsageFlags sampled=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
constexpr VkImageUsageFlags colorAttachment=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
constexpr VkImageUsageFlags depth=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
constexpr VkImageUsageFlags transient=VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;

VkImageFormatProperties support(VkPhysicalDevice gpu,VkFormat fmt,VkImageUsageFlags usage){
    VkImageFormatProperties caps{};
    if(vkGetPhysicalDeviceImageFormatProperties(gpu,fmt,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,usage,0,&caps)!=VK_SUCCESS)
        throw std::invalid_argument("Unsupported Vulkan attachment usage for VkFormat "+std::to_string(fmt));
    return caps;
}
} // namespace
Capabilities capabilities(VkPhysicalDevice gpu,VkExtent2D extent,uint32_t shaderWidth,
                          uint32_t cameraViews,uint32_t xrViews,uint32_t samples,
                          std::span<const Endpoint> endpoints){
    VkPhysicalDeviceMultiviewProperties mv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&mv};
    vkGetPhysicalDeviceProperties2(gpu,&props);
    auto& l=props.properties.limits;
    VkExtent2D max{l.maxFramebufferWidth,l.maxFramebufferHeight};
    uint32_t layers=l.maxImageArrayLayers;
    auto intersect=[&](VkImageFormatProperties image){
        max.width=std::min(max.width,image.maxExtent.width);
        max.height=std::min(max.height,image.maxExtent.height);
        layers=std::min(layers,image.maxArrayLayers);
    };
    auto hdr=format(wire::ImageStage::Linear);
    auto z=format(wire::ImageStage::Depth);
    intersect(support(gpu,hdr,colorAttachment|sampled));
    intersect(support(gpu,z,depth|sampled));
    intersect(support(gpu,format(wire::ImageStage::Display),colorAttachment|sampled|VK_IMAGE_USAGE_TRANSFER_DST_BIT));
    VkSampleCountFlags coverage=l.framebufferColorSampleCounts&l.framebufferDepthSampleCounts;
    return {extent,max,layers,mv.maxMultiviewViewCount,shaderWidth,cameraViews,xrViews,coverage,samples,endpoints};
}
void validate(VkPhysicalDevice gpu,const Plan& plan){
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(gpu,&props);
    const auto& limits=props.limits;
    if(!plan.materialImages.empty()){
        VkFormatProperties hdr{};
        vkGetPhysicalDeviceFormatProperties(gpu,format(wire::ImageStage::Linear),&hdr);
        if(!(hdr.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
            throw std::invalid_argument("Material source requires filterable linear color");
    }
    for(auto& b:plan.batches){
        auto& p=plan.pipelines[b.pipeline];
        if(p.samples==VK_SAMPLE_COUNT_1_BIT)continue;
        for(auto stage:{wire::ImageStage::Linear,wire::ImageStage::Depth}){
            auto image=support(gpu,format(stage),transient|(stage==wire::ImageStage::Linear?colorAttachment:depth));
            if(image.maxExtent.width<p.extent.width||image.maxExtent.height<p.extent.height||
               image.maxArrayLayers<b.views.size()||!(image.sampleCounts&p.samples))
                throw std::invalid_argument(p.name+" unsupported transient coverage");
        }
    }
    auto validateTarget=[&](const Target& target){
        if(target.transfer==Transfer::Alias)return;
        auto image=support(gpu,target.format,target.usage);
        if(image.maxExtent.width<target.extent.width||image.maxExtent.height<target.extent.height||
           image.maxArrayLayers<target.layers||!(image.sampleCounts&VK_SAMPLE_COUNT_1_BIT))
            throw std::invalid_argument(target.name+" incompatible image capabilities");
        if(target.transfer==Transfer::Draw)for(auto& r:target.routes){
            const auto& v=r.viewport;
            if(v.x<limits.viewportBoundsRange[0]||v.y<limits.viewportBoundsRange[0]||
               v.x+v.width>limits.viewportBoundsRange[1]||v.y+v.height>limits.viewportBoundsRange[1]||
               v.width>limits.maxViewportDimensions[0]||v.height>limits.maxViewportDimensions[1])
                throw std::invalid_argument(target.name+" scaled viewport exceeds device limits");
        }
        if(target.transfer==Transfer::Blit){
            // A scale never silently converts formats. Both endpoints use
            // the declared format. Depth is sampled with nearest filtering.
            VkFormatProperties props{};
            vkGetPhysicalDeviceFormatProperties(gpu,target.format,&props);
            VkFormatFeatureFlags required=VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT;
            if(target.color!=wire::TargetColor::Depth)required|=VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
            if((props.optimalTilingFeatures&required)!=required)
                throw std::invalid_argument(target.name+" unsupported image scaling");
        }
    };
    for(const auto& target:plan.targets){
        validateTarget(target);
        if(target.depth)validateTarget(*target.depth);
    }
}
} // namespace studio::gpu::outputs
