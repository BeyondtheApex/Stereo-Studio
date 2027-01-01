#include "OutputRoutes.hpp"
#include <algorithm>
#include <stdexcept>

namespace studio::gpu::outputs {
namespace {
using wire::ImageStage;
void check(bool ready,const char* message){
    if(!ready)throw std::invalid_argument(message);
}
VkImageAspectFlags aspect(const Target& t){
    return t.color==wire::TargetColor::Depth?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT;
}
VkOffset3D start(const VkRect2D& r){return {r.offset.x,r.offset.y,0};}
VkOffset3D end(const VkRect2D& r){
    return {r.offset.x+int32_t(r.extent.width),r.offset.y+int32_t(r.extent.height),1};
}
uint64_t bytes(VkExtent2D extent,const Target& t){
    const uint32_t bpp=t.format==VK_FORMAT_R16G16B16A16_SFLOAT?8:4;
    return uint64_t(extent.width)*extent.height*bpp;
}
void clear(VkCommandBuffer cmd,const Target& t,VkImage image){
    VkImageSubresourceRange range{aspect(t),0,1,0,t.layers};
    if(t.color==wire::TargetColor::Depth){
        const VkClearDepthStencilValue value{1.f,0};
        vkCmdClearDepthStencilImage(cmd,image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&value,1,&range);
    }else{
        const VkClearColorValue value{{0,0,0,1}};
        vkCmdClearColorImage(cmd,image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&value,1,&range);
    }
}
} // namespace
Id BatchImages::stage(ImageStage s)const{
    if(s==ImageStage::Display)return display;
    if(s==ImageStage::Linear)return linear;
    if(s==ImageStage::Depth)return depth;
    throw std::invalid_argument("Unknown image stage");
}
Id Routes::schedule(Graph& g,const Target& t,std::span<const BatchImages> batches,
                    Id dst,OutputMetrics& metrics,Record draw){
    check(!t.routes.empty(),"Uncompiled target");
    bindings.clear();sources.clear();
    const bool present=t.transfer==Transfer::Draw;
    check(present==bool(draw),"Output attachment callback mismatch");
    for(auto& r:t.routes){
        check(r.source.batch<batches.size(),"Missing output producer");
        const Id id=batches[r.source.batch].stage(r.stage);
        const auto& im=g.resource(id).image;
        check(im.handle&&im.format==format(r.stage)&&im.aspect==aspect(t)&&
              im.samples==1&&im.layers>r.source.lane,"Source image metadata differs from its declared type");
        check(same(im.extent,r.sourceExtent)&&uint64_t(r.read.offset.x)+r.read.extent.width<=im.extent.width&&
              uint64_t(r.read.offset.y)+r.read.extent.height<=im.extent.height,"Source image changed after compilation");
        if(t.transfer==Transfer::Alias){
            check(!dst&&same(t.extent,im.extent)&&im.layers==t.layers,"Invalid alias dimensions");
            ++metrics.aliases;
            return id;
        }
        if(!present)sources.push_back(im.handle);
        if(std::ranges::none_of(bindings,[&](const Binding& b){return b.resource.index==id.index;}))
            bindings.push_back({id,present?Use::Sample:Use::CopySrc});
    }
    const auto& out=g.resource(dst).image;
    check(out.handle&&out.format==t.format&&same(t.extent,out.extent)&&
          out.layers==t.layers&&out.aspect==aspect(t)&&out.samples==1,"Destination image differs from negotiated target");
    destination=out.handle;
    bindings.push_back({dst,present?Use::Color:Use::CopyDst});
    if(present){
        g.task(t.name.c_str(),Kind::Graphics,bindings,std::move(draw));
        metrics.drawPasses+=t.drawMask?1:t.layers;
        metrics.draws+=t.drawMask?1:t.routes.size();
        return dst;
    }
    if(t.clear){
        g.task("Clear uncovered destination",Kind::Copy,{{dst,Use::CopyDst}},
            [this,&t](VkCommandBuffer cmd){clear(cmd,t,destination);});
        ++metrics.clears;
        metrics.clearBytes+=bytes(t.extent,t)*t.layers;
    }
    g.task(t.name.c_str(),Kind::Copy,bindings,[this,&t](VkCommandBuffer cmd){record(cmd,t);});
    for(auto& r:t.routes){
        if(t.transfer==Transfer::Blit){
            ++metrics.blits;
            metrics.blitInputBytes+=bytes(r.read.extent,t);
            metrics.blitOutputBytes+=bytes(r.write.extent,t);
        }else{
            ++metrics.copies;metrics.copyBytes+=bytes(r.read.extent,t);
        }
    }
    return dst;
}
void Routes::record(VkCommandBuffer cmd,const Target& t)const{
    for(size_t i=0;i<t.routes.size();++i){
        const auto& r=t.routes[i];
        VkImageSubresourceLayers from{aspect(t),0,r.source.lane,1};
        VkImageSubresourceLayers to{aspect(t),0,r.layer,1};
        constexpr auto src=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        constexpr auto dst=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        if(t.transfer==Transfer::Blit){
            const VkImageBlit blit{from,{start(r.read),end(r.read)},to,{start(r.write),end(r.write)}};
            vkCmdBlitImage(cmd,sources[i],src,destination,dst,1,&blit,
                           t.color==wire::TargetColor::Depth?VK_FILTER_NEAREST:VK_FILTER_LINEAR);
        }else{
            const VkImageCopy cp{from,start(r.read),to,start(r.write),{r.read.extent.width,r.read.extent.height,1}};
            vkCmdCopyImage(cmd,sources[i],src,destination,dst,1,&cp);
        }
    }
}
} // namespace studio::gpu::outputs
