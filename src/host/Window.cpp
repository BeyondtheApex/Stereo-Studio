#include "Window.hpp"
#include "gpu/DriverCall.hpp"
#include "xr/XrHost.hpp"
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <algorithm>
#include <cstdio>
#include <utility>

namespace studio {
static VkSurfaceKHR openSurface(SDL_Window* window,VkInstance instance){
    VkSurfaceKHR surface{};
    if(!SDL_Vulkan_CreateSurface(window,instance,nullptr,&surface))throw std::runtime_error(SDL_GetError());
    return surface;
}
DeviceBootstrap host::bootstrap(std::span<Present* const> windows,XrHost* xr){
    DeviceBootstrap boot;
    if(windows.size()){
        uint32_t count{};
        auto list=SDL_Vulkan_GetInstanceExtensions(&count);
        ensure(list!=nullptr,SDL_GetError());
        boot.instanceExtensions.assign(list,list+count);
        boot.surfaces.reserve(windows.size());
        for(auto* target:windows){
            ensure(target&&!target->surface,"Invalid startup window");
            for(size_t i=0;i<boot.surfaces.size();++i)
                ensure(windows.begin()[i]->window!=target->window,"Duplicate startup window");
            boot.surfaces.push_back({&target->surface,[target](VkInstance instance){
                ensure(instance==target->vk.instance,"Window belongs to another device");
                return openSurface(target->window,instance);
            }});
        }
    }
    if(xr){
        boot.createInstance=[xr](auto& info,auto& instance){xr->createVkInstance(info,instance);};
        boot.physicalDevice=[xr](auto instance){return xr->physicalDevice(instance);};
        boot.createDevice=[xr](auto gpu,auto& info,auto& device){xr->createVkDevice(gpu,info,device);};
    }
    return boot;
}

static void clearRetired(auto& p)noexcept{
    p.images.clear();
    for(auto s:p.ready)vkDestroySemaphore(p.vk.dev,s,nullptr);
    p.ready.clear();
    if(p.swap)vkDestroySwapchainKHR(p.vk.dev,p.swap,nullptr);
    p.swap={};p.dirty=true;
}
// After acquire a dropped frame still owns a driver signal. Consume that
// signal once, even when the command buffer itself was never submitted.
static VkResult consumeWindow(Device& vk,VkSemaphore& acquire,gpu::TimelinePoint& last)noexcept{
    if(!acquire)return VK_SUCCESS;
    QueueBatch batch{"abandon"};
    batch.wait.semaphore=acquire;batch.wait.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    gpu::TimelinePoint done{};
    const auto status=vk.submit(batch,done);
    if(status==VK_SUCCESS){acquire={};last=done;}
    return status;
}

// Retain two pages. Wait/reset a whole page only after another page of
// presentations has been issued. No allocation, status polling, device drain
// or per-present fence creation in the steady path.
struct Present::Retained final:gpu::FailedSubmissions::Entry {
    Device& vk;
    VkSurfaceKHR surface{};
    VkSwapchainKHR swap{};
    std::vector<Image> images;
    std::vector<VkSemaphore> ready;
    bool dirty{};
    VkSemaphore orphan{};
    gpu::TimelinePoint recovery{};
    std::vector<VkFence> receipts;
    std::array<VkSemaphore,Frames> available{};
    uint32_t page{},width{},used[2]{};

    explicit Retained(Device& d):Entry(d.dev,release,confirm),vk(d){}
    ~Retained(){
        if(swap)clearRetired(*this);
        if(surface)vkDestroySurfaceKHR(vk.instance,surface,nullptr);
        for(auto f:receipts)if(f)vkDestroyFence(vk.dev,f,nullptr);
        for(auto s:available)if(s)vkDestroySemaphore(vk.dev,s,nullptr);
    }
    void reserve(uint32_t n){
        n=std::max(n,Frames);
        ensure(!used[0]&&!used[1]&&n<=UINT32_MAX/2,"Unretired desktop fence page");
        if(n<=width)return;
        receipts.resize(size_t(2)*n);
        VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        for(auto& fence:receipts)if(!fence)STUDIO_VK(vkCreateFence(vk.dev,&info,nullptr,&fence));
        VkSemaphoreCreateInfo binary{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for(auto& s:available)if(!s)STUDIO_VK(vkCreateSemaphore(vk.dev,&binary,nullptr,&s));
        width=n;
    }
    VkResult discharge(uint32_t i,bool reset,uint64_t timeout)noexcept{
        if(!used[i])return VK_SUCCESS;
        auto* fences=receipts.data()+i*width;
        auto status=gpu::driverWait(vk,"vkWaitForFences",[&]{
            return vkWaitForFences(vk.dev,used[i],fences,VK_TRUE,timeout);
        });
        if(status==VK_SUCCESS&&reset)status=vkResetFences(vk.dev,used[i],fences);
        if(vk.tracingSubmissions())std::printf("gpu_wsi_retire count=%u reset=%u result=%d\n",
            used[i],unsigned(reset),int(status));
        if(status==VK_SUCCESS)used[i]=0;
        return status;
    }
    VkResult finish(bool reuse,uint64_t timeout=UINT64_MAX)noexcept{
        auto result=discharge(page^1u,reuse,timeout);
        return result==VK_SUCCESS?discharge(page,reuse,timeout):result;
    }
    VkResult prepare(VkFence& out,uint64_t timeout)noexcept{
        if(used[page]==width){
            auto result=discharge(page^1u,true,timeout);
            if(result!=VK_SUCCESS)return result;
            page^=1u;
        }
        out=receipts[page*width+used[page]];
        return VK_SUCCESS;
    }
    static VkResult confirm(Entry* entry)noexcept{
        auto& self=*static_cast<Retained*>(entry);
        // The enclosing final wait covers all previous queue work. A retry
        // of a rejected abandon, if needed, is newer and needs its own point.
        auto result=consumeWindow(self.vk,self.orphan,self.recovery);
        if(result==VK_SUCCESS&&self.recovery)result=self.vk.wait(self.recovery,UINT64_MAX);
        return result==VK_SUCCESS?self.finish(false):result;
    }
    static void release(Entry* entry,VkResult)noexcept{delete static_cast<Retained*>(entry);}
};
Present::Present(Device& d,SDL_Window* w):vk(d),window(w){
    ensure(window,"Missing presentation window");
}
VkResult Present::abandon()noexcept{
    if(acquisition){dirty=true;reserved={};}
    return consumeWindow(vk,acquisition,last);
}
VkResult Present::finishFrames()noexcept{
    auto result=abandon();
    if(result==VK_SUCCESS)result=vk.failedSubmissions.status();
    if(result==VK_SUCCESS&&last){
        result=vk.finish(last);
        if(result==VK_SUCCESS)last={};
    }
    return result;
}
void Present::retire(){
    STUDIO_VK(finishFrames());
    STUDIO_VK(retained->finish(true));
}
void Present::clear(){
    candidate.reset();
    if(swap)retire();
    clearRetired(*this);
}
Present::~Present(){
    if(swap){
        auto result=finishFrames();
        if(result==VK_SUCCESS)result=retained->finish(false);
        if(!gpu::terminal(result)){
            retained->surface=std::exchange(surface,VkSurfaceKHR{});
            retained->swap=std::exchange(swap,VkSwapchainKHR{});
            retained->orphan=std::exchange(acquisition,VkSemaphore{});
            retained->images=std::move(images);
            retained->ready=std::move(ready);
            gpu::retain(vk.failedSubmissions,retained,result);
            return;
        }
    }
    clearRetired(*this);
    if(surface)vkDestroySurfaceKHR(vk.instance,surface,nullptr);
}
bool Present::available(VkResult result,const char* operation){
    if(result==VK_ERROR_SURFACE_LOST_KHR){invalidateSurface();return false;}
    if(result==VK_ERROR_OUT_OF_DATE_KHR){dirty=true;return false;}
    checkResult(result,operation);
    return true;
}
void Present::reopen(){
    // No swapchain image may outlive the surface that owns it.
    clear();
    if(surface)vkDestroySurfaceKHR(vk.instance,std::exchange(surface,VkSurfaceKHR{}),nullptr);
    surfaceLost=true;
    auto next=openSurface(window,vk.instance);
    VkBool32 supported{};
    auto result=vkGetPhysicalDeviceSurfaceSupportKHR(vk.gpu,vk.family,next,&supported);
    if(result!=VK_SUCCESS||!supported){
        vkDestroySurfaceKHR(vk.instance,next,nullptr);
        checkResult(result,"vkGetPhysicalDeviceSurfaceSupportKHR");
        throw std::runtime_error("Recreated surface needs a different presentation queue");
    }
    surface=next;
    surfaceLost=false;
}
std::optional<VkSwapchainCreateInfoKHR> Present::configuration(){
    ensure(!acquisition,"Cannot replace an acquired window");
    if(suspended)return std::nullopt;
    int w=0,h=0;
    if(!SDL_GetWindowSizeInPixels(window,&w,&h))throw std::runtime_error(SDL_GetError());
    if(w<=0||h<=0)return std::nullopt;
    VkSurfaceCapabilitiesKHR c{};
    if(!available(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk.gpu,surface,&c),
                  "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"))return std::nullopt;
    if(!c.maxImageExtent.width||!c.maxImageExtent.height)return std::nullopt;
    auto extent=c.currentExtent;
    if(extent.width==UINT32_MAX)extent={std::clamp(uint32_t(w),c.minImageExtent.width,c.maxImageExtent.width),std::clamp(uint32_t(h),c.minImageExtent.height,c.maxImageExtent.height)};
    if(!extent.width||!extent.height)return std::nullopt;
    uint32_t n=0;
    if(!available(vkGetPhysicalDeviceSurfaceFormatsKHR(vk.gpu,surface,&n,nullptr),
                  "vkGetPhysicalDeviceSurfaceFormatsKHR"))return std::nullopt;
    ensure(n>0,"No desktop surface format");std::vector<VkSurfaceFormatKHR> fmts(n);
    if(!available(vkGetPhysicalDeviceSurfaceFormatsKHR(vk.gpu,surface,&n,fmts.data()),
                  "vkGetPhysicalDeviceSurfaceFormatsKHR"))return std::nullopt;
    fmts.resize(n);ensure(n>0,"No desktop surface format");
    auto choice=fmts.front();
    for(auto f:fmts)if(f.format==VK_FORMAT_B8G8R8A8_UNORM&&f.colorSpace==VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)choice=f;
    if(format!=VK_FORMAT_UNDEFINED)ensure(format==choice.format,"Desktop swapchain format changed");
    VkPresentModeKHR mode=VK_PRESENT_MODE_FIFO_KHR;
    if(!vsync){
        if(!available(vkGetPhysicalDeviceSurfacePresentModesKHR(vk.gpu,surface,&n,nullptr),
                      "vkGetPhysicalDeviceSurfacePresentModesKHR"))return std::nullopt;
        std::vector<VkPresentModeKHR> modes(n);
        if(!available(vkGetPhysicalDeviceSurfacePresentModesKHR(vk.gpu,surface,&n,modes.data()),
                      "vkGetPhysicalDeviceSurfacePresentModesKHR"))return std::nullopt;
        modes.resize(n);
        if(std::ranges::find(modes,VK_PRESENT_MODE_MAILBOX_KHR)!=modes.end())mode=VK_PRESENT_MODE_MAILBOX_KHR;
        else if(std::ranges::find(modes,VK_PRESENT_MODE_IMMEDIATE_KHR)!=modes.end())mode=VK_PRESENT_MODE_IMMEDIATE_KHR;
    }
    VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    info.surface=surface;info.minImageCount=std::max(Frames,c.minImageCount);
    if(c.maxImageCount)info.minImageCount=std::min(info.minImageCount,c.maxImageCount);
    info.imageFormat=choice.format;info.imageColorSpace=choice.colorSpace;info.imageExtent=extent;
    info.imageArrayLayers=1;info.imageUsage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if(c.supportedUsageFlags&VK_IMAGE_USAGE_TRANSFER_SRC_BIT)info.imageUsage|=VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    info.preTransform=c.currentTransform;info.compositeAlpha=VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    info.presentMode=mode;info.clipped=VK_TRUE;info.oldSwapchain=swap;
    return info;
}
// The caller retires submissions before replacing the swapchain. Vulkan
// retires oldSwapchain even when creation fails, so never retry acquisition
// from that handle. Also reclaim any partially constructed views and signals.
bool Present::replace(const VkSwapchainCreateInfoKHR& info){
    ensure(info.oldSwapchain==swap&&info.surface==surface,"Stale window configuration");
    // A failed proof leaves the old chain and all its owners in place.
    if(swap)retire();
    if(!retained)retained=std::make_unique<Retained>(vk);
    try{
        VkSwapchainKHR fresh{};
        if(!available(vkCreateSwapchainKHR(vk.dev,&info,nullptr,&fresh),"vkCreateSwapchainKHR")){
            clearRetired(*this);return false;
        }
        clearRetired(*this);swap=fresh;format=info.imageFormat;size=info.imageExtent;
        negotiatedMode=info.presentMode;++replacements;
        uint32_t n=0;
        STUDIO_VK(vkGetSwapchainImagesKHR(vk.dev,swap,&n,nullptr));std::vector<VkImage> targets(n);
        STUDIO_VK(vkGetSwapchainImagesKHR(vk.dev,swap,&n,targets.data()));
        retained->reserve(n);
        VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};ready.resize(n);
        for(uint32_t i=0;i<n;++i){images.push_back(vk.external(targets[i],size,format,1,info.imageUsage));STUDIO_VK(vkCreateSemaphore(vk.dev,&sem,nullptr,&ready[i]));}
        dirty=false;
        return true;
    }catch(...){
        clearRetired(*this);
        throw;
    }
}
VkResult Present::pollRetirement()noexcept{
    if(!swap)return VK_SUCCESS;
    if(acquisition)return VK_NOT_READY;
    if(last){
        auto status=vk.wait(last,0);
        if(status!=VK_SUCCESS)return status;
        last={};
    }
    return retained->finish(true,0);
}
bool Present::acquireFrame(uint32_t slot,Wait mode){
    return acquire(retained->available.at(slot),mode);
}
bool Present::resize(Wait mode){
    ensure(vk.dev&&vk.presentationEnabled,"Device has no presentation support");
    ensure(!acquisition,"Cannot replace an acquired window");
    if(suspended)return false;
    if(mode==Wait::Optional){
        auto status=pollRetirement();
        if(status==VK_TIMEOUT)return false;
        checkResult(status,"Check presentation retirement");
    }
    if(!surface||surfaceLost)reopen();
    auto info=configuration();
    if(!info)return false;
    return replace(*info);
}
bool Present::acquire(VkSemaphore wait,Wait mode){
    ensure(wait&&!acquisition&&!reserved,"Duplicate window acquisition");
    const bool optional=mode==Wait::Optional;
    if(optional&&(!swap||dirty||suspended))return false;
    ensure(swap&&!dirty&&!suspended,"Window has not been negotiated for acquisition");
    // Probe the receipt before taking an image. Once the image is acquired
    // its binary signal must be consumed, even if this output is optional.
    VkFence receipt{};
    if(optional){
        auto status=retained->prepare(receipt,0);
        if(status==VK_TIMEOUT)return false;
        checkResult(status,"Check desktop presentation page");
    }
    auto r=gpu::driverWait(vk,"vkAcquireNextImageKHR",[&]{
        return vkAcquireNextImageKHR(vk.dev,swap,optional?0:UINT64_MAX,wait,{},&imageId);
    });
    if(optional&&(r==VK_TIMEOUT||r==VK_NOT_READY))return false;
    if(r==VK_SUBOPTIMAL_KHR)dirty=true;
    else if(!available(r,"vkAcquireNextImageKHR"))return false;
    acquisition=wait;reserved=receipt;
    return true;
}
void Present::show(){
    auto done=std::exchange(reserved,VkFence{});
    auto result=done?VK_SUCCESS:retained->prepare(done,UINT64_MAX);
    if(result!=VK_SUCCESS){
        dirty=true;
        checkResult(result,"Recycle desktop presentation fences");
    }
    VkSwapchainPresentFenceInfoKHR fence{VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR};
    fence.swapchainCount=1;fence.pFences=&done;
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,&fence};
    pi.swapchainCount=1;pi.pSwapchains=&swap;pi.pImageIndices=&imageId;
    pi.waitSemaphoreCount=1;pi.pWaitSemaphores=&ready[imageId];
    auto r=gpu::queueCall(vk,"vkQueuePresentKHR",[&]{return vkQueuePresentKHR(vk.queue,&pi);});
    // Rejection by WSI still enqueues the waits. Allocation failures do
    // not enqueue anything, so their unsignaled fences must stay unused.
    if(gpu::presentEnqueued(r))++retained->used[retained->page];
    if(r==VK_SUCCESS||r==VK_SUBOPTIMAL_KHR)++presentations;
    if(r!=VK_SUCCESS)dirty=true;
    if(r!=VK_SUBOPTIMAL_KHR)available(r,"vkQueuePresentKHR");
}
} // namespace studio
