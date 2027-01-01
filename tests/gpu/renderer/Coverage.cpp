#include "renderer/Session.hpp"
#include "gpu/Device.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {
using namespace studio;
using namespace studio::render;
constexpr VkExtent2D size{64,32};
constexpr auto format=VK_FORMAT_R8G8B8A8_UNORM;
constexpr auto usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
constexpr auto copy=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
constexpr uint32_t area=size.width*size.height;
template<class F>void reject(F&& f){
    try{f();}catch(const std::exception&){return;}
    throw std::runtime_error("Expected rejection before submitting");
}
template<class T>T read(std::span<const std::byte> data,size_t i){
    T value;
    ensure((i+1)*sizeof(T)<=data.size(),"Truncated readback");
    std::memcpy(&value,data.data()+i*sizeof(T),sizeof(T));
    return value;
}
void attachments(Device& d,const Plan& graph,uint32_t policy){
    PipelineCache cache(d);
    auto color=graph.output("color");
    Executor raster(cache,graph,1,Surface{color,format,size});
    reject([&]{Executor wrong(cache,graph,1,Surface{color,format,{32,32}});});
    reject([&]{Executor wrong(cache,graph,1,Surface{color,VK_FORMAT_B8G8R8A8_UNORM,size});});
    auto result=d.image(size,format,usage,2);
    auto scratch=d.buffer(2*area*4,VK_BUFFER_USAGE_TRANSFER_DST_BIT,true,true);
    auto ticket=raster.drawTo(0,{&result,copy}).value();
    ensure(result.layout==copy,"Missing final transition");
    d.immediate([&](VkCommandBuffer cmd){
        VkBufferImageCopy region{};
        region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,2};
        region.imageExtent={size.width,size.height,1};
        vkCmdCopyImageToBuffer(cmd,result.handle,result.layout,scratch.handle,1,&region);
    },scratch,result);
    scratch.invalidate();
    auto depth=raster.read(ticket,graph.output("depth")).value();
    auto tags=raster.read(ticket,graph.output("tags")).value();
    using Pixel=std::array<uint8_t,4>;
    auto* samples=static_cast<const Pixel*>(scratch.mapped);
    VkPhysicalDeviceDepthStencilResolveProperties modes{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES};
    VkPhysicalDeviceProperties2 caps{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&modes};
    vkGetPhysicalDeviceProperties2(d.gpu,&caps);
    const bool minimum=!policy&&(modes.supportedDepthResolveModes&VK_RESOLVE_MODE_MIN_BIT);
    uint32_t partial=0,distinguishing=0;
    for(uint32_t i=0;i<2*area;++i){
        auto eye=i/area,x=i%size.width,y=i%area/size.width;
        float z=read<float>(depth,i);
        uint32_t id=read<uint32_t>(tags,i);
        auto px=samples[i];
        ensure(px[1-eye]==0&&px[2]==0&&px[3]==255,"Crossed eye layers");
        const float plane=eye?.5f:.25f;
        ensure(id==0||id==117+eye,"Resolved ID is neither sample");
        ensure(z==1||z==plane,"Depth was averaged");
        if(minimum)ensure((px[eye]!=0)==(z==plane),"Minimum depth missed a covered sample");
        else ensure((id!=0)==(z==plane),"Depth and ID sample zero disagree");
        distinguishing+=!id&&px[eye];
        if(x+2*y>=64)ensure(px[eye]==255&&z==plane&&id==117+eye,"Missing interior");
        else if(x+2*y<=60)ensure(!px[eye]&&z==1&&!id,"Covered exterior");
        if(px[eye]&&px[eye]<255){
            ++partial;
            ensure(px[eye]==64||px[eye]==128||px[eye]==127||px[eye]==191,"Unexpected 4x coverage");
        }
    }
    auto cost=raster.costs();
    ensure(distinguishing&&partial>=2*size.height&&cost.draws==1&&!cost.copies&&cost.submissions==1&&
           cost.resources.readbackBytes==2*area*8,"Resolve emitted extra work or lost edges");
    std::printf("resolve policy=%u partial=%u draws=1 copies=0 readback=%llu\n",policy,partial,cost.resources.readbackBytes);
}

void texture(Device& d,const Plan& graph){
    auto source=std::make_shared<Image>(d.image({4,4},VK_FORMAT_R8G8B8A8_SRGB,
        VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT,1,3));
    std::array<uint32_t,21> rgba{};
    std::fill_n(rgba.begin(),16,0xff0000ffu);
    std::fill_n(rgba.begin()+16,4,0xff00ff00u);
    rgba[20]=0xaaff4080u;
    auto staging=d.buffer(sizeof(rgba),VK_BUFFER_USAGE_TRANSFER_SRC_BIT,true);
    staging.write(rgba.data(),sizeof(rgba));
    d.immediate([&](VkCommandBuffer cmd){
        source->to(cmd,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        std::array<VkBufferImageCopy,3> levels{};
        uint32_t offset=0;
        for(uint32_t i=0;i<levels.size();++i){
            auto edge=4u>>i;
            levels[i].bufferOffset=offset;
            levels[i].imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,i,0,1};
            levels[i].imageExtent={edge,edge,1};
            offset+=edge*edge*4;
        }
        vkCmdCopyBufferToImage(cmd,staging.handle,source->handle,source->layout,uint32_t(levels.size()),levels.data());
        source->to(cmd,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    },staging,*source);
    Input value{graph.input("texture"),{},{d.graphQueue(),{},1,7,2,d.submittedPoint()},source};
    value.semantic=wire::RenderSemantic::Linear;
    value.sample={source->handle,source->view,VK_IMAGE_VIEW_TYPE_2D,source->format,source->extent,
                  VK_IMAGE_ASPECT_COLOR_BIT,1,1,3};
    Executor reader(d,graph,1);
    auto before=d.latest();
    for(uint32_t i=0;i<3;++i){
        auto bad=value;
        if(!i)bad.sample.mips=1;
        if(i==1)bad.sample.format=VK_FORMAT_R8G8B8A8_UNORM;
        if(i==2)bad.semantic=wire::RenderSemantic::Display;
        reject([&]{reader.inputReady(bad);});
    }
    ensure(d.latest()==before,"Invalid borrowed texture submitted");
    auto done=reader.execute(0,std::array{value}).value();
    STUDIO_VK(d.wait(done.point,5'000'000'000ull));
    auto bytes=reader.read(done,0).value();
    const std::array expected{1.f,0.f,0.f,1.f, 0.f,1.f,0.f,1.f, .2158605f,.0512695f,1.f,170/255.f};
    float worst{};
    for(uint32_t i=0;i<expected.size();++i){
        float error=std::abs(read<float>(bytes,i)-expected[i]);
        ensure(error<=(i==8||i==9?.002f:.00001f),"Incorrect mip or sRGB decode");
        worst=std::max(worst,error);
    }
    ensure(!reader.costs().resources.uploadBytes&&reader.costs().resources.readbackBytes==48,"Borrowed image copied");
    // A stale imported view type fails during descriptor resolution,
    // including when the owner, generation and Vulkan handles are retained.
    const auto first=reader.costs();
    auto bad=value;
    bad.sample.type=VK_IMAGE_VIEW_TYPE_CUBE;
    reject([&]{reader.execute(0,std::array{bad});});
    ensure(reader.costs().submissions==first.submissions,"A failed rebind submitted work");
    const auto second=reader.execute(0,std::array{value}).value();
    STUDIO_VK(d.wait(second.point,5'000'000'000ull));
    const auto recovered=reader.read(second,0).value();
    ensure(second.generation==done.generation+1&&reader.costs().descriptorWrites==2*first.descriptorWrites,
           "Lost or reused a partially resolved descriptor set");
    for(uint32_t i=0;i<expected.size();++i)ensure(std::abs(read<float>(recovered,i)-expected[i])<=worst,
        "Lost a mip layer after a failed descriptor update");
    std::printf("external sRGB mips=3 maxError=%g uploads=0\n",double(worst));
}

void run(Device& d,const std::filesystem::path& file){
    auto program=Session::prepare(file);
    for(int i=0;i<8;++i){
        wire::RendererIR ir=program.plan(0).description();
        auto& draw=std::get<wire::RenderDraw>(ir.steps[0].value);
        switch(i){
        case 0:draw.depth->resolveMode.reset();break;
        case 1:draw.colors[0].resolve=draw.colors[1].resolve;break;
        case 2:ir.resources[0].samples=4;break;
        case 3:ir.resources[0].height=31;break;
        case 4:draw.depth->resolve->count=1;break;
        case 5:ir.outputs[0].view=draw.colors[0].view;break;
        case 6:draw.mask=1;break;
        case 7:ir.resources[3].samples=2;break;
        }
        reject([&]{Plan::compile(std::move(ir),file);});
    }
    auto graph=Plan::compile(wire::RendererIR{program.plan(0).description()},file);
    attachments(d,graph,0);
    attachments(d,program.plan(1),1);
    texture(d,program.plan(2));
}
}
int main(int argc,char** argv)try{
    studio::ensure(argc==2,"Expected a coverage test plan");
    studio::Device device;
    device.init({},true,UINT32_MAX,14);
    run(device,argv[1]);
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Coverage validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Coverage: %s\n",e.what());
    return 1;
}
