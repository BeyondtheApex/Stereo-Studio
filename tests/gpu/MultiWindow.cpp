// One real device, two independent hidden windows. Use a one-pixel readback
// to distinguish the outputs without coupling WSI tests to a renderer or TS.
#define SDL_MAIN_HANDLED
#include "Window.hpp"
#include "QueueGate.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <thread>

namespace {
using namespace studio;
using gpu::test::Window;
constexpr auto optional=Present::Wait::Optional;

// The host must not receive any surface after partial startup. Both windows
// must still be reusable when this failed instance has been destroyed.
void rejectStartup(Window& left,Window& right){
    Device d;
    Present a(d,left.window),b(d,right.window);
    auto boot=host::bootstrap({&a,&b});
    bool reached=false;
    boot.physicalDevice=[&](VkInstance)->VkPhysicalDevice{
        reached=true;
        throw std::runtime_error("Injected selection failure");
    };
    try{d.init(boot,true,UINT32_MAX,14);}
    catch(const std::runtime_error&){if(!reached)throw;}
    ensure(reached&&!a.surface&&!b.surface&&!d.dev,"Premature surface publication");
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Leaked a pending Vulkan surface");
}

void eventually(auto operation){
    using namespace std::chrono;
    auto until=steady_clock::now()+seconds(3);
    while(!operation()){
        ensure(steady_clock::now()<until,"Optional display never recovered");
        SDL_PumpEvents();
        std::this_thread::yield();
    }
}

struct Probe {
    Device& d;
    std::array<VkSemaphore,2> acquired{};
    VkCommandBuffer cmd{};
    Buffer pixel;
    unsigned checked{},pairs{},singles{},rejected{};
    explicit Probe(Device& device):d(device){}
    void init(){
        pixel=d.buffer(8,VK_BUFFER_USAGE_TRANSFER_DST_BIT,true,true);
        VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for(auto& semaphore:acquired)STUDIO_VK(vkCreateSemaphore(d.dev,&info,nullptr,&semaphore));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool=d.temporary;ai.commandBufferCount=1;
        STUDIO_VK(vkAllocateCommandBuffers(d.dev,&ai,&cmd));
    }
    ~Probe(){
        if(cmd)vkFreeCommandBuffers(d.dev,d.temporary,1,&cmd);
        for(auto semaphore:acquired)if(semaphore)vkDestroySemaphore(d.dev,semaphore,nullptr);
    }
    void paint(Present& output,unsigned index){
        auto& image=output.images.at(output.imageId);
        ensure(image.usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT,"This test requires readable WSI images");
        ensure(image.format==VK_FORMAT_B8G8R8A8_UNORM||image.format==VK_FORMAT_R8G8B8A8_UNORM,
               "This test requires an 8-bit output");
        image.to(cmd,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView=image.view;color.imageLayout=image.layout;
        color.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;color.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        auto value=index?1.f:0.f;
        color.clearValue.color={{value,value,value,1.f}};
        VkRenderingInfo draw{VK_STRUCTURE_TYPE_RENDERING_INFO};
        draw.renderArea.extent=image.extent;draw.layerCount=1;
        draw.colorAttachmentCount=1;draw.pColorAttachments=&color;
        vkCmdBeginRendering(cmd,&draw);vkCmdEndRendering(cmd);
        image.to(cmd,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
        copy.imageExtent={1,1,1};copy.bufferOffset=4*index;
        vkCmdCopyImageToBuffer(cmd,image.handle,image.layout,pixel.handle,1,&copy);
        image.to(cmd,VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    }
    using Binary=std::array<VkSemaphoreSubmitInfo,2>;
    void rejectInvalid(const Binary& waits,const Binary& signals){
        const auto prior=d.latest();
        auto reject=[&](auto edit){
            auto w=waits,s=signals;
            QueueBatch bad{"invalid-multi",cmd};
            bad.binaryWaits=w;bad.binarySignals=s;
            edit(w,s,bad);
            gpu::TimelinePoint point{};
            ensure(d.submit(bad,point)==VK_ERROR_INITIALIZATION_FAILED&&!point&&d.latest()==prior,
                   "An invalid batch consumed an acquire or advanced completion");
            ++rejected;
        };
        reject([](auto& w,auto&,auto&){w[1]=w[0];});
        reject([](auto&,auto& s,auto&){s[1]=s[0];});
        reject([](auto& w,auto& s,auto&){s[1]=w[0];});
        reject([](auto& w,auto&,auto& b){b.signal=w[1];});
        reject([](auto&,auto& s,auto& b){b.wait=s[1];});
        reject([](auto& w,auto&,auto& b){b.wait=w[0];});
        reject([](auto&,auto& s,auto& b){b.signal=s[0];});
        reject([&](auto& w,auto&,auto&){w[1].semaphore=d.submittedPoint().timeline;});
        reject([&](auto&,auto& s,auto&){s[1].semaphore=d.submittedPoint().timeline;});
        reject([](auto& w,auto&,auto&){w[0].semaphore={};});
        reject([](auto&,auto& s,auto&){s[0].stageMask=0;});
        reject([](auto& w,auto&,auto&){w[1].sType=VK_STRUCTURE_TYPE_SUBMIT_INFO;});
        reject([](auto&,auto& s,auto&){s[1].value=1;});
        reject([](auto& w,auto&,auto&){w[1].deviceIndex=1;});
        reject([](auto&,auto& s,auto&){s[0].pNext=&s[1];});
        reject([](auto& w,auto&,auto& b){
            b.binaryWaits={};b.binarySignals={};b.wait=w[0];b.signal=w[0];
        });
    }
    void frame(Present* left,Present* right,unsigned expected){
        const std::array<Present*,2> outputs{left,right};
        Binary waits{},signals{};
        std::array<bool,2> included{};
        unsigned active{};
        STUDIO_VK(vkResetCommandPool(d.dev,d.temporary,0));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        STUDIO_VK(vkBeginCommandBuffer(cmd,&begin));
        for(unsigned i=0;i<outputs.size();++i){
            auto* output=outputs[i];
            if(!output)continue;
            if(output->suspended||output->dirty){
                ensure(!output->acquire(acquired[i],optional),"Disabled display acquired an image");
                continue;
            }
            eventually([&]{return output->acquire(acquired[i],optional);});
            waits[active]={VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
            waits[active].semaphore=acquired[i];
            waits[active].stageMask=VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
            signals[active]={VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
            signals[active].semaphore=output->ready.at(output->imageId);
            signals[active].stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            included[i]=true;++active;
            paint(*output,i);
        }
        STUDIO_VK(vkEndCommandBuffer(cmd));
        ensure(active==expected,"Wrong set of enabled displays");
        if(!checked)rejectInvalid(waits,signals);
        QueueBatch batch{"multi-window",cmd};
        batch.binaryWaits=std::span{waits}.first(active);
        batch.binarySignals=std::span{signals}.first(active);
        gpu::TimelinePoint point{};
        const auto prior=d.latest();
        STUDIO_VK(d.submit(batch,point));
        ensure(d.latest()==prior+1&&point.value==prior+1,"More than one submission for these displays");
        for(unsigned i=0;i<outputs.size();++i)if(included[i])outputs[i]->submitted(point);
        for(unsigned i=0;i<outputs.size();++i)if(included[i])outputs[i]->show();
        // Only wait on this copy's timeline point to reuse the test slots.
        STUDIO_VK(d.wait(point,UINT64_MAX));
        pixel.invalidate();
        for(unsigned i=0;i<outputs.size();++i){
            if(!included[i])continue;
            auto* p=static_cast<const uint8_t*>(pixel.mapped)+i*4;
            ensure(p[0]==(i?255:0)&&p[1]==p[0]&&p[2]==p[0]&&p[3]==255,"Incorrect output pixel");
            ++checked;
        }
        if(active==2)++pairs;else ++singles;
    }
};

void exercise(Device& d,Window& left,Window& right){
    Probe probe(d);
    std::optional<Present> first;
    auto& a=first.emplace(d,left.window);
    Present b(d,right.window);
    d.init(host::bootstrap({&a,&b}),true,UINT32_MAX,14);
    probe.init();
    a.vsync=b.vsync=false;
    ensure(a.surface&&b.surface&&a.surface!=b.surface&&a.resize()&&b.resize(),"Missing displays");
    auto device=d.dev;
    auto stable=b.swap;
    auto surface=b.surface;
    const auto n=3*std::max({size_t(Frames),a.images.size(),b.images.size()})+1;
    for(size_t i=0;i<n;++i)probe.frame(&a,&b,2);

    // Abandon after taking a real image, with the consuming submission held.
    // An optional resize must leave the old chain in place without waiting.
    {
        gpu::test::QueueGate gate(d);
        eventually([&]{return a.acquire(probe.acquired[0],optional);});
        auto old=a.swap;
        gate.hold();
        STUDIO_VK(a.abandon());
        gate.afterSubmit();
        ensure(!a.resize(optional)&&a.swap==old&&!a.acquisition,"Blocked optional retirement");
        gate.release();
    }
    a.changed(0,0);
    a.invalidateSurface();
    ensure(!a.resize(optional)&&!a.acquire(probe.acquired[0],optional),"Acquired a disabled window");
    for(size_t i=0;i<n;++i)probe.frame(&a,&b,1);
    auto size=left.resize(416,234);
    a.changed(int(size.width),int(size.height));
    eventually([&]{return a.resize(optional);});
    ensure(!a.surfaceLost&&a.size.width==size.width&&a.size.height==size.height,"Surface did not recover");
    probe.frame(&a,&b,2);
    first.reset();
    probe.frame(nullptr,&b,1);
    auto& attached=first.emplace(d,left.window);
    ensure(attached.resize(optional),"Late window could not join the device");
    probe.frame(&attached,&b,2);
    ensure(b.swap==stable&&b.surface==surface&&d.dev==device,"Unrelated window or device was replaced");
    ensure((SDL_GetWindowFlags(left.window)&SDL_WINDOW_HIDDEN)&&
           (SDL_GetWindowFlags(right.window)&SDL_WINDOW_HIDDEN),"A test window became visible");
    ensure(probe.pairs==n+2&&probe.singles==n+1&&probe.checked==2*probe.pairs+probe.singles,
           "Wrong atomic or fallback submission count");
    std::printf("wsi_windows=2 pixels_checked=%u pair_submits=%u survivor_frames=%u rejected=%u "
                "rollback=1 held=1 reopened=1 late=1\n",probe.checked,probe.pairs,probe.singles,probe.rejected);
}
}

int main()try{
    Window left(320,180),right(384,216);
    rejectStartup(left,right);
    Device d;
    exercise(d,left,right);
    d.destroy();
    ensure(!d.failedSubmissions.pending()&&!d.validationErrors&&!d.validationWarnings,"Multi-window validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Multi-window: %s\n",e.what());
    return 1;
}
