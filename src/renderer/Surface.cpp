#include "Surface.hpp"
#include <algorithm>

namespace studio::render::detail {
using namespace wire;
using namespace gpu;
void SurfacePlan::compile(Device& device,const Plan::Data& data,Surface requested){
    target=requested;
    const auto& ir=data.ir;
    const auto& out=ir.outputs.at(target.output);
    resource=out.view.index;
    auto& r=ir.resources.at(resource);
    layers=r.layers;
    auto native=data.storage[resource].format;
    ensure(!out.readback&&!r.external&&!r.initial&&!r.depth&&!r.cube.value_or(false)&&r.mips==1&&r.samples==1&&
        out.view.first==0&&out.view.count==layers&&native&&native!=VK_FORMAT_D32_SFLOAT&&native!=VK_FORMAT_R32_UINT,
        "Surface requires a complete single-sample device color output");
    ensure(target.extent.width&&target.extent.height,"Empty surface");
    for(auto& other:ir.outputs)
        ensure(&other==&out||other.view.index!=resource,"Surface cannot alias another output");
    // Only a linear root can be converted by a hardware sRGB attachment.
    // A display-encoded root cannot go through a second encoding.
    const bool unorm=target.format==VK_FORMAT_R8G8B8A8_UNORM||target.format==VK_FORMAT_B8G8R8A8_UNORM;
    const bool srgb=target.format==VK_FORMAT_R8G8B8A8_SRGB||target.format==VK_FORMAT_B8G8R8A8_SRGB;
    ensure((unorm&&r.semantic==RenderSemantic::Display&&native==VK_FORMAT_R8G8B8A8_UNORM)||
           (srgb&&r.semantic==RenderSemantic::Linear)||
           (!unorm&&!srgb&&target.format==native&&r.semantic==RenderSemantic::Linear),
           "Surface output requires explicit color conversion");
    const bool resize=target.extent.width!=r.width||target.extent.height!=r.height;
    bool bound=false,blend=false;
    // Pass constants and shader pointers still refer to the executor's
    // immutable plan. Original dimensions and cache entries remain intact.
    work=data.work;
    for(auto& p:work){
        for(auto& a:p.arguments)
            ensure(a.type==VK_DESCRIPTOR_TYPE_SAMPLER||a.acceleration!=UINT32_MAX||a.slice.index!=resource,
                   "A terminal output cannot be a shader input");
        auto& step=ir.steps[p.index].value;
        if(auto* copy=std::get_if<RenderCopy>(&step))
            ensure(copy->source.index!=resource&&copy->target.index!=resource,
                   "A terminal output cannot be copied during rendering");
        if(auto* draw=std::get_if<RenderDraw>(&step)){
            for(size_t i=0;i<draw->colors.size();++i){
                auto& c=draw->colors[i];
                if(c.resolve&&c.resolve->index==resource){
                    ensure(!resize&&native==target.format,"Resolve target needs the original size and format");
                    ensure(c.resolve->count==1||(c.resolve->first==0&&c.resolve->count==layers),
                           "Resolve target must select one layer or the complete array");
                    slices|=c.resolve->count==1&&layers>1;
                    bound=true;
                    continue;
                }
                if(c.view.index!=resource)continue;
                ensure(c.view.count==1||(c.view.first==0&&c.view.count==layers),
                    "Surface draw must select one layer or the complete array");
                if(resize)ensure(!draw->viewport&&draw->colors.size()==1&&!draw->depth,
                    "Resize needs a full-size independent color pass");
                slices|=c.view.count==1&&layers>1;
                blend|=c.blend!=RenderBlend::Opaque;
                p.colorFormats[i]=target.format;
                p.extent=target.extent;
                bound=true;
            }
        }
    }
    ensure(bound,"Surface needs a raster writer");
    if(slices)layouts.resize(layers);
    VkFormatProperties props{};
    vkGetPhysicalDeviceFormatProperties(device.gpu,target.format,&props);
    auto flags=props.optimalTilingFeatures;
    ensure((flags&VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)&&(!blend||(flags&VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)),
           "Surface lacks a required color feature");
}
Id SurfacePlan::bind(Graph& graph,const char* name,Image& image){
    // A split pass can leave one layer ready for release while a later
    // layer is still untouched. Every layer has the same final use.
    std::ranges::fill(layouts,image.layout);
    return graph.image(name,{image.handle,slices?layouts.data():&image.layout,
        image.format,image.extent,image.aspect,image.layers,1,1,image.usage,layouts},Owner::Output);
}
void SurfacePlan::validate(Device& device,const Destination& dst,std::span<const Input> inputs)const{
    ensure(dst.image,"Missing surface acquisition");
    auto& im=*dst.image;
    ensure(im.handle&&im.view&&im.device==device.dev&&im.format==target.format&&
        im.extent.width==target.extent.width&&im.extent.height==target.extent.height&&
        im.layers==layers&&im.samples==VK_SAMPLE_COUNT_1_BIT&&im.mips==1&&
        im.aspect==VK_IMAGE_ASPECT_COLOR_BIT&&(im.usage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT),
        "Surface image disagrees with the negotiated target");
    for(auto& input:inputs)ensure(input.sample.image!=im.handle,"Surface aliases an input");
    ensure(!dst.ready||(dst.ready!=dst.complete&&
        (dst.waitStages&(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT|VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT|
                         VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT))),
        "Invalid surface wait or signal");
    switch(dst.release){
        case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        case VK_IMAGE_LAYOUT_UNDEFINED:break;
        case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
            ensure(dst.ready&&dst.complete,"Presentation requires both binary signals");break;
        case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
            ensure(im.usage&VK_IMAGE_USAGE_SAMPLED_BIT,"Surface lacks sample usage");break;
        case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
            ensure(im.usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT,"Surface lacks readback usage");break;
        default:throw std::invalid_argument("Unsupported surface release layout");
    }
    if(slices)im.prepareSlices();
}
void SurfacePlan::release(Graph& graph,Id id,VkImageLayout layout){
    auto done=[](VkCommandBuffer){};
    switch(layout){
        case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:graph.task("Present",Kind::Copy,{{id,Use::Present}},done);break;
        case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:graph.task("Surface sample",Kind::Publish,{{id,Use::Sample}},done);break;
        case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:graph.task("Surface copy",Kind::Copy,{{id,Use::CopySrc}},done);break;
        default:break;
    }
}
void SurfacePlan::signals(QueueBatch& batch,const Destination& dst){
    if(dst.ready){
        batch.wait.semaphore=dst.ready;
        batch.wait.stageMask=dst.waitStages;
    }
    if(dst.complete){
        batch.signal.semaphore=dst.complete;
        batch.signal.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    }
}
}
