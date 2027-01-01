#include "ExposurePass.hpp"
#include "bridge/ScenePrograms.hpp"
#include "gpu/graph/Transfers.hpp"
#include <iostream>

namespace studio {
namespace {
constexpr auto transfer=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
constexpr auto target=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
struct Params {uint32_t width,height;float weight;uint32_t flags;};
} // namespace
void ExposureRead::submit(Capture& camera,const CaptureFrame& metadata){
    const auto size=extent;
    auto f=metadata;
    f.layers=layers;f.eye=layers==1?CaptureEye::Mono:CaptureEye::Left;
    f.width=size.width;f.height=size.height;
    const auto pixels=size_t(size.width)*size.height*f.layers;
    ensure(colorBytes==pixels*4*sizeof(uint16_t)&&(!depthBytes||depthBytes==pixels*sizeof(float)),
           "Exposure layers disagree with their readback");
    color.invalidate(0,colorBytes);
    f.rgba={static_cast<const uint16_t*>(color.mapped),pixels*4};
    if(depthBytes){
        depth.invalidate(0,depthBytes);
        f.vulkanDepth=projection;
        f.vulkanDepth.samples={static_cast<const float*>(depth.mapped),pixels};
    }
    auto result=camera.submit(f);
    if(result!=CaptureResult::Accepted)throw std::runtime_error("Exact exposure rejected. "+camera.stats().lastError);
}

void ExposurePass::init(render::PipelineCache& cache,const std::filesystem::path& path,VkExtent2D extent,bool depth,uint32_t layerCount){
    ensure(layerCount==1||layerCount==2,"Exposure requires one or two layers");
    size=extent;z=depth;layers=layerCount;
    VkPhysicalDeviceMemoryProperties mem{};
    vkGetPhysicalDeviceMemoryProperties(vk.gpu,&mem);
    for(uint32_t i=0;i<mem.memoryHeapCount;++i)
        if(mem.memoryHeaps[i].flags&VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            budget=std::max(budget,mem.memoryHeaps[i].size);
    bytesPerSlot=VkDeviceSize(size.width)*size.height*layers*(16+4*z);
    pipeline=bridge::ScenePrograms(cache,path).compute("integrateExposure");
    ensure(pipeline->constantBytes()==sizeof(Params),"Exposure parameters do not match program");
    linear=vk.arrayImage(size,VK_FORMAT_R16G16B16A16_SFLOAT,VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT,layers);
    grow();
}
void ExposurePass::grow(){
    // Fail before asking the allocator for more than the device-local heap.
    // Other allocations (cast, render targets) are also checked by VMA.
    ensure(bytesPerSlot*(scratch.size()+1)<=budget,"Overlapping shutters exceed device-local memory");
    auto& slot=scratch.emplace_back();
    slot.sum=vk.arrayImage(size,VK_FORMAT_R32G32B32A32_SFLOAT,VK_IMAGE_USAGE_STORAGE_BIT,layers);
    if(z)slot.depth=vk.arrayImage(size,VK_FORMAT_D32_SFLOAT,VK_IMAGE_USAGE_TRANSFER_SRC_BIT|
                             VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,layers);
}

uint64_t ExposurePass::schedule(std::span<const ExposureOp> actions,gpu::Graph& graph,render::Recorder& commands,
        gpu::Id radiance,Image& hdr,gpu::Id zImage,Image* depth,CaptureVulkanDepth projection,
        std::span<ExposureRead> reads){
    using namespace gpu;
    // All readback slots are reserved by the frame before any callback can
    // retain references. Only this stream's scratch can grow here.
    ensure(hdr.layers==layers&&hdr.extent.width==size.width&&hdr.extent.height==size.height&&
           (!depth||(z&&depth->layers==layers&&zImage)),"Exposure source layout changed");
    size_t count=0;
    for(auto& action:actions){
        while(action.slot>=scratch.size())grow();
        count+=bool(action.complete);
    }
    ensure(reads.size()>=count,"Missing exposure readback slots");
    Id linearId{};
    size_t completed=0;
    uint64_t bytes=0;
    for(auto& action:actions){
        auto& w=scratch[action.slot];
        Id anchor{};
        if(z&&(action.anchor||action.complete))anchor=gpu::bind(graph,"Anchor Z",w.depth,gpu::Owner::History);
        if(action.anchor&&z){
            ensure(depth&&zImage&&projection.nearPlane>0,"Exposure anchor needs the bound Z projection");
            graph.task("Preserve anchor Z",Kind::Copy,{{zImage,Use::CopySrc},{anchor,Use::CopyDst}},
                [depth,&w](VkCommandBuffer cmd){
                    VkImageCopy cp{};cp.srcSubresource=cp.dstSubresource={VK_IMAGE_ASPECT_DEPTH_BIT,0,0,depth->layers};
                    cp.extent={w.depth.extent.width,w.depth.extent.height,1};
                    vkCmdCopyImage(cmd,depth->handle,transfer,w.depth.handle,target,1,&cp);
                });
            w.projection=projection;
        }
        if(!action.weight&&!action.complete)continue;
        if(!linearId)linearId=gpu::bind(graph,"Integrated RGBA",linear,gpu::Owner::History);
        auto sum=gpu::bind(graph,"Exposure history",w.sum,gpu::Owner::History);
        graph.task("Integrate exposure",Kind::Compute,{{radiance,Use::Sample},
                {sum,action.first?Use::StorageWrite:Use::StorageUpdate},{linearId,Use::StorageWrite}},
            [this,&w,&commands,&action,&hdr](VkCommandBuffer){
                const Params p{size.width,size.height,action.weight,uint32_t(action.first)|(action.complete?2u:0)};
                const auto local=pipeline->localSize();
                namespace ports=bridge::ports;
                constexpr auto last=std::max({ports::sampleHDR,ports::accumulated,ports::resultHDR});
                std::array<render::Parameter,last+1> args{};
                args[ports::sampleHDR]=bridge::arrayImage(hdr);
                args[ports::accumulated]=bridge::arrayImage(w.sum);
                args[ports::resultHDR]=bridge::arrayImage(linear);
                commands.dispatch(pipeline,args,{{(size.width+local[0]-1)/local[0],
                    (size.height+local[1]-1)/local[1],(linear.layers+local[2]-1)/local[2]}},
                    std::as_bytes(std::span(&p,1)));
            });
        if(action.complete){
            auto& r=reads[completed++];
            r.extent=size;r.layers=layers;
            r.colorBytes=readPixels(graph,vk,linearId,r.color,"Integrated color readback");
            r.depthBytes=0;
            if(z){
                r.projection=w.projection;
                r.depthBytes=readPixels(graph,vk,anchor,r.depth,"Anchor depth readback");
            }
            bytes+=r.colorBytes+r.depthBytes;
        }
    }
    return bytes;
}
} // namespace studio
