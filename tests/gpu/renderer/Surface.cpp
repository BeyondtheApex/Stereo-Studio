#include "renderer/Session.hpp"
#include "gpu/Device.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <vector>
namespace {
using namespace studio;
using namespace studio::render;
using Pixel=std::array<uint8_t,4>;
constexpr VkFormat rgba=VK_FORMAT_R8G8B8A8_UNORM,bgra=VK_FORMAT_B8G8R8A8_UNORM,srgb=VK_FORMAT_R8G8B8A8_SRGB;
constexpr VkExtent2D size{64,32},bigger{109,55};
constexpr auto usage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
constexpr auto finalLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
int refused{};
template<class F>void reject(F&& f){
    try{f();}
    catch(const std::exception&){++refused;return;}
    throw std::runtime_error("Expected invalid destination");
}
std::vector<Pixel> pixels(Device& device,Image& im){
    ensure(im.layout==finalLayout,"No final transfer layout");
    std::vector<Pixel> data(size_t(im.extent.width)*im.extent.height*im.layers);
    auto dst=device.buffer(data.size()*4,VK_BUFFER_USAGE_TRANSFER_DST_BIT,true,true);
    device.immediate([&](VkCommandBuffer cmd){
        VkBufferImageCopy region{};
        region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,im.layers};
        region.imageExtent={im.extent.width,im.extent.height,1};
        vkCmdCopyImageToBuffer(cmd,im.handle,im.layout,dst.handle,1,&region);
    },im,dst);
    dst.invalidate();
    std::copy_n(static_cast<const Pixel*>(dst.mapped),data.size(),data.begin());
    return data;
}
void run(Device& device,const std::filesystem::path& file){
    auto program=Session::prepare(file);
    auto& triple=program.plan(0);
    PipelineCache cache(device);
    const Surface direct{0,rgba,size};
    Executor producer(cache,triple,3,direct);
    reject([&]{producer.execute(0);});
    reject([&]{Executor invalid(cache,triple,3,Surface{0,srgb,size});});
    reject([&]{Executor invalid(cache,triple,3,Surface{0,rgba,{0,22}});});
    reject([&]{Executor invalid(cache,program.plan(6),3,Surface{0,bgra,bigger});});
    reject([&]{Executor invalid(cache,program.plan(4),3,direct);});
    auto wrong=device.image(size,rgba,usage,2);
    auto dst=device.image(size,rgba,usage,3);
    auto before=device.latest();
    reject([&]{producer.drawTo(0,{});});
    reject([&]{producer.drawTo(0,{&wrong,finalLayout});});
    reject([&]{producer.drawTo(0,{&dst,VK_IMAGE_LAYOUT_PRESENT_SRC_KHR});});
    reject([&]{producer.drawTo(0,{&dst,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});});
    reject([&]{producer.drawTo(0,{&dst,VK_IMAGE_LAYOUT_GENERAL});});
    ensure(device.latest()==before&&dst.layout==VK_IMAGE_LAYOUT_UNDEFINED,"Rejected surface mutated device state");

    auto receipt=producer.drawTo(0,{&dst,finalLayout}).value();
    reject([&]{producer.publish(receipt,0,0);});
    reject([&]{producer.read(receipt,0);});
    auto first=pixels(device,dst);
    for(size_t i=0;i<first.size();++i){
        auto p=Pixel{0,0,0,255};
        p[i/(size.width*size.height)]=255;
        ensure(first[i]==p,"Multiview layer routing");
    }
    Executor split(cache,program.plan(1),3,direct);
    (void)split.drawTo(1,{&dst,finalLayout}).value();
    ensure(pixels(device,dst)==first&&split.costs().draws==3&&producer.costs().draws==1,
        "Layer draw and multiview differ");
    auto cost=producer.costs();
    ensure(!cost.resources.allocations&&!cost.resources.uploadBytes&&!cost.resources.readbackBytes&&
        !cost.resources.copiedBytes&&!cost.copies&&cost.submissions==1,"Unexpected intermediate target or host copy");
    Executor single(cache,program.plan(3),3,Surface{0,bgra,bigger});
    auto monitor=device.image(bigger,bgra,usage);
    (void)single.drawTo(0,{&monitor,finalLayout}).value();
    for(auto p:pixels(device,monitor))ensure(p==Pixel{0,0,255,255},"BGRA channel order");
    Executor otherSize(cache,program.plan(3),3,Surface{0,bgra,size});
    ensure(otherSize.costs().pipelineHits==1,"Resizing rebuilt the pipeline");
    Executor color(cache,program.plan(4),3,Surface{0,srgb,size});
    auto stereo=device.image(size,srgb,usage,2);
    (void)color.drawTo(0,{&stereo,finalLayout}).value();
    auto eyes=pixels(device,stereo);
    ensure(std::equal(eyes.begin(),eyes.end(),first.begin()),"sRGB projection array");

    Executor source(cache,triple);
    Executor card(cache,program.plan(3));
    Executor inset(cache,program.plan(6),3,direct);
    auto sourceView=source.publish(source.execute(0).value(),0,program.plan(6).input("source"));
    auto cardView=card.publish(card.execute(0).value(),0,program.plan(6).input("card"));
    std::array inputs{sourceView,cardView};
    auto picture=device.image(size,rgba,usage);
    auto alias=inputs;
    alias[1].sample.image=picture.handle;
    reject([&]{inset.drawTo(0,{&picture,finalLayout},alias);});
    (void)inset.drawTo(0,{&picture,finalLayout},inputs).value();
    auto screen=pixels(device,picture);
    for(uint32_t y=0;y<size.height;++y)for(uint32_t x=0;x<size.width;++x){
        auto p=screen[x+y*size.width];
        if(x>=8&&x<40&&y>=6&&y<22)
            ensure(p[0]>=127&&p[0]<=128&&p[1]==0&&p[2]>=127&&p[2]<=128,"Incorrect overlay");
        else ensure(p==Pixel{0,0,255,255},"Overlay changed pixels outside its region");
    }
    // The slot can retain descriptors without retaining an acquired color
    // attachment. A different allocation on that same slot must receive it.
    auto nextPicture=device.image(size,rgba,usage);
    (void)inset.drawTo(0,{&nextPicture,finalLayout},inputs).value();
    ensure(pixels(device,nextPicture)==screen,"Carried an acquisition across recordings");
    Executor scaled(cache,program.plan(5),3,Surface{0,bgra,bigger});
    sourceView.port=program.plan(5).input("source");
    (void)scaled.drawTo(0,{&monitor,finalLayout},{&sourceView,1}).value();
    for(auto p:pixels(device,monitor))ensure(p==Pixel{255,0,0,255},"Reordered layer across resize");
    ensure(inset.costs().resources.readbackBytes==0&&scaled.costs().copies==0,"Publication copied on host");
    std::printf("surface three-view=1 split=3 imageCopies=0 terminalAllocations=0 inset=512 scaled=%zu rejected=%d\n",
        size_t(bigger.width)*bigger.height,refused);
}
}
int main(int argc,char** argv)try{
    studio::ensure(argc==2,"Expected a surface test plan");
    studio::Device device;
    device.init({},true,UINT32_MAX,14);
    run(device,argv[1]);
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Surface validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Surface: %s\n",e.what());
    return 1;
}
