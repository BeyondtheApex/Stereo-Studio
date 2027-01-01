// Independent Vulkan queue adapter. The only shared code with the
// host-recorded test DLL is the Slang filter and its recording routine.
#include "SubmitPass.h"
#include <windows.h>
#include <vulkan/vulkan_win32.h>
#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

int32_t prepare(const StudioRenderCreate*,void**,bool,uint32_t);
int32_t record(void*,const StudioRenderRecord*);
void commit(void*,const StudioRenderCommit*);
int32_t inherit(void*,uint32_t,const void*,uint32_t);
void destroy(void*);

namespace {
constexpr auto memoryKind=VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
constexpr auto timelineKind=VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
constexpr uint32_t maxSlots=3,maxViews=2,ports=4,maxObjects=ports*maxViews;
void require(bool ok){if(!ok)throw VK_ERROR_FEATURE_NOT_PRESENT;}
void check(VkResult rc){if(rc!=VK_SUCCESS)throw rc;}
template<class Fn> Fn proc(VkDevice device,const char* name){
    auto fn=vkGetDeviceProcAddr(device,name);
    require(fn!=nullptr);
    return reinterpret_cast<Fn>(fn);
}
struct Native {
    VkImage image{};
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    HANDLE handle{};
};
struct Surface {
    StudioRenderPort port[ports]{};
    VkImageView images[2]{};
};
struct Frame {
    Native objects[maxObjects];
    Surface surface[maxViews];
    VkCommandBuffer cmd{};
    uint64_t last{};
};
// Replacements can borrow the filter's history buffer only on the same
// logical device. Share the plugin's queue per adapter, never a host queue.
// Weak entries keep neither the GPU nor an unloaded generation alive.
struct Service {
    VkInstance instance{};
    VkPhysicalDevice gpu{};
    VkDevice device{};
    VkQueue queue{};
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    uint32_t family{},timestampBits{};
    std::mutex submitMutex;
    ~Service(){
        if(device)vkDestroyDevice(device,nullptr);
        if(instance)vkDestroyInstance(instance,nullptr);
    }
    static std::shared_ptr<Service> acquire(const StudioSubmitCreate& c){
        static std::mutex lock;
        static std::vector<std::weak_ptr<Service>> services;
        std::lock_guard guard(lock);
        std::erase_if(services,[](const auto& w){return w.expired();});
        for(const auto& w:services){
            auto p=w.lock();
            if(p&&p->id.deviceNodeMask==c.nodeMask&&!std::memcmp(p->id.deviceLUID,c.luid,VK_LUID_SIZE))return p;
        }
        auto p=std::make_shared<Service>();
        p->select(c);
        services.push_back(p);
        return p;
    }
    void select(const StudioSubmitCreate& c){
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion=VK_API_VERSION_1_4;
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ci.pApplicationInfo=&app;
        check(vkCreateInstance(&ci,nullptr,&instance));
        uint32_t n{};
        check(vkEnumeratePhysicalDevices(instance,&n,nullptr));
        std::vector<VkPhysicalDevice> devices(n);
        check(vkEnumeratePhysicalDevices(instance,&n,devices.data()));
        for(auto physical:devices){
            VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&id};
            vkGetPhysicalDeviceProperties2(physical,&props);
            if(!id.deviceLUIDValid||id.deviceNodeMask!=c.nodeMask||std::memcmp(id.deviceLUID,c.luid,VK_LUID_SIZE))continue;
            gpu=physical;
            break;
        }
        require(gpu!=VK_NULL_HANDLE);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,nullptr);
        std::vector<VkQueueFamilyProperties> families(n);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu,&n,families.data());
        while(family<n&&!(families[family].queueFlags&VK_QUEUE_COMPUTE_BIT))++family;
        require(family<n);
        timestampBits=families[family].timestampValidBits;
        float priority=1;
        VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        q.queueFamilyIndex=family;q.queueCount=1;q.pQueuePriorities=&priority;
        const char* extensions[]{VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME,VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME};
        VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        f13.synchronization2=f13.maintenance4=VK_TRUE;
        VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,&f13};
        f12.timelineSemaphore=VK_TRUE;
        VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,&f12};
        dc.queueCreateInfoCount=1;dc.pQueueCreateInfos=&q;
        dc.enabledExtensionCount=2;dc.ppEnabledExtensionNames=extensions;
        check(vkCreateDevice(gpu,&dc,nullptr,&device));
        vkGetDeviceQueue(device,family,0,&queue);
    }
};

struct Adapter {
    std::shared_ptr<Service> service;
    VkDevice device{};
    VkPhysicalDevice gpu{};
    VkCommandPool pool{};
    VkQueryPool queries{};
    uint64_t frequency{};
    uint32_t trigger{},behavior{};
    VkSemaphore ready{},returned{};
    HANDLE start{},end{};
    uint32_t family{},slots{},count{},objects{},pendingSlot{};
    uint64_t generation{},owner{},last{};
    Frame frames[maxSlots];
    void* filter{};
    bool pending{},lost{},adopted{};
    void close()noexcept{
        auto release=[](HANDLE& h){if(h)CloseHandle(h);h=nullptr;};
        release(start);release(end);
        for(auto& f:frames)for(auto& a:f.objects)release(a.handle);
    }
    ~Adapter(){
        close();
        if(device){
            // The host already observed the exported completion signal.
            // Retire the adapter's final batch locally before tearing down
            // its pool, pipeline and imported synchronization references.
            if(last&&!lost){
                VkSemaphoreWaitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
                info.semaphoreCount=1;info.pSemaphores=&returned;info.pValues=&last;
                vkWaitSemaphores(device,&info,UINT64_MAX);
            }
            if(filter)destroy(filter);
            vkDestroyCommandPool(device,pool,nullptr);
            vkDestroyQueryPool(device,queries,nullptr);
            for(auto& f:frames){
                for(auto& s:f.surface)for(auto view:s.images)vkDestroyImageView(device,view,nullptr);
                for(auto& a:f.objects){
                    vkDestroyImage(device,a.image,nullptr);
                    vkDestroyBuffer(device,a.buffer,nullptr);
                    vkFreeMemory(device,a.memory,nullptr);
                }
            }
            vkDestroySemaphore(device,ready,nullptr);
            vkDestroySemaphore(device,returned,nullptr);
        }
    }
    void select(const StudioSubmitCreate& c,StudioSubmitOpaqueImports& payload){
        service=Service::acquire(c);
        device=service->device;
        gpu=service->gpu;
        family=service->family;
        const auto& id=service->id;
        payload.base.nodeMask=id.deviceNodeMask;
        std::memcpy(payload.base.luid,id.deviceLUID,VK_LUID_SIZE);
        std::memcpy(payload.deviceUUID,id.deviceUUID,VK_UUID_SIZE);
        std::memcpy(payload.driverUUID,id.driverUUID,VK_UUID_SIZE);
        VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pc.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;pc.queueFamilyIndex=family;
        check(vkCreateCommandPool(device,&pc,nullptr,&pool));
        char requested[2]{};
        if(GetEnvironmentVariableA("STUDIO_RELAY_TIMESTAMPS",requested,sizeof(requested))==1&&requested[0]=='1'){
            require(service->timestampBits>0);
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(gpu,&props);
            frequency=uint64_t(1e9/props.limits.timestampPeriod+.5);
            VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qi.queryType=VK_QUERY_TYPE_TIMESTAMP;qi.queryCount=c.slots*2;
            check(vkCreateQueryPool(device,&qi,nullptr,&queries));
        }
    }

    void timeline(VkSemaphore& sem,HANDLE& handle){
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
        VkPhysicalDeviceExternalSemaphoreInfo query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO,&type};
        query.handleType=timelineKind;
        VkExternalSemaphoreProperties props{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
        vkGetPhysicalDeviceExternalSemaphoreProperties(gpu,&query,&props);
        require(props.externalSemaphoreFeatures&VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT);
        VkExportSemaphoreCreateInfo ext{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
        ext.handleTypes=timelineKind;type.pNext=&ext;
        VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,&type};
        check(vkCreateSemaphore(device,&ci,nullptr,&sem));
        VkSemaphoreGetWin32HandleInfoKHR get{VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR};
        get.semaphore=sem;get.handleType=timelineKind;
        check(proc<PFN_vkGetSemaphoreWin32HandleKHR>(device,"vkGetSemaphoreWin32HandleKHR")(device,&get,&handle));
    }
    void allocate(Native& a,const StudioSubmitResource& s,uint32_t i,StudioSubmitOpaqueImports& out){
        VkMemoryRequirements req{};
        if(s.format){
            VkExternalMemoryImageCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
            ext.handleTypes=memoryKind;
            VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,&ext};
            ci.imageType=VK_IMAGE_TYPE_2D;ci.format=s.format;ci.usage=s.imageUsage;
            ci.extent={s.width,s.height,1};ci.mipLevels=1;ci.arrayLayers=s.layers;
            ci.samples=VK_SAMPLE_COUNT_1_BIT;
            check(vkCreateImage(device,&ci,nullptr,&a.image));
            vkGetImageMemoryRequirements(device,a.image,&req);
        }else{
            VkExternalMemoryBufferCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
            ext.handleTypes=memoryKind;
            VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,&ext};
            ci.size=s.bytes;ci.usage=s.bufferUsage;
            check(vkCreateBuffer(device,&ci,nullptr,&a.buffer));
            vkGetBufferMemoryRequirements(device,a.buffer,&req);
        }
        VkPhysicalDeviceMemoryProperties types{};
        vkGetPhysicalDeviceMemoryProperties(gpu,&types);
        uint32_t mask=0;
        for(uint32_t j=0;j<types.memoryTypeCount;++j)
            if(types.memoryTypes[j].propertyFlags&VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)mask|=1u<<j;
        mask&=req.memoryTypeBits;
        require(mask!=0);
        VkExportMemoryAllocateInfo ext{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
        ext.handleTypes=memoryKind;
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,&ext};
        dedicated.image=a.image;dedicated.buffer=a.buffer;
        VkMemoryAllocateInfo ci{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,&dedicated};
        out.memoryTypes[i]=ci.memoryTypeIndex=std::countr_zero(mask);
        out.allocationBytes[i]=ci.allocationSize=req.size;
        out.base.sharedBytes+=req.size;
        check(vkAllocateMemory(device,&ci,nullptr,&a.memory));
        if(a.image)check(vkBindImageMemory(device,a.image,a.memory,0));
        else check(vkBindBufferMemory(device,a.buffer,a.memory,0));
        VkMemoryGetWin32HandleInfoKHR get{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
        get.memory=a.memory;get.handleType=memoryKind;
        check(proc<PFN_vkGetMemoryWin32HandleKHR>(device,"vkGetMemoryWin32HandleKHR")(device,&get,&a.handle));
        out.base.resources[i]=a.handle;
    }

    void init(const StudioSubmitCreate& c,StudioSubmitOpaqueImports& out){
        select(c,out);
        slots=c.slots;count=c.viewCount;objects=c.resourceCount;
        out.base.deviceId=owner=c.deviceId;out.base.generation=generation=c.generation;
        timeline(ready,start);timeline(returned,end);
        out.base.ready=start;out.base.returned=end;
        uint32_t config[]{c.config[0],0,0};
        StudioRenderCreate spec{sizeof(spec),STUDIO_RENDER_PASS_ABI,service->instance,gpu,device,family,slots,
            vkGetInstanceProcAddr,vkGetDeviceProcAddr,c.node,c.instanceId,config,3,c.views,count};
        require(prepare(&spec,&filter,true,0)==STUDIO_PASS_OK);
        out.base.privateBytes=512;
        for(uint32_t k=0;k<slots;++k){
            auto& f=frames[k];
            VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            alloc.commandPool=pool;alloc.commandBufferCount=1;
            check(vkAllocateCommandBuffers(device,&alloc,&f.cmd));
            for(uint32_t i=0;i<objects;++i)allocate(f.objects[i],c.resources[i],k*objects+i,out);
            for(uint32_t v=0;v<count;++v){
                auto& s=f.surface[v];
                for(uint32_t p=0;p<ports;++p){
                    const auto index=c.portResources[v*ports+p];
                    require(index<objects);
                    auto& a=f.objects[index];
                    auto& port=s.port[p];
                    port=c.views[v].ports[p];
                    port.queueFamily=family;
                    if(p%2){require(a.buffer!=VK_NULL_HANDLE);port.buffer=a.buffer;continue;}
                    require(a.image!=VK_NULL_HANDLE);
                    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
                    vi.image=port.image=a.image;vi.format=port.format;
                    vi.viewType=port.viewType;vi.subresourceRange=port.range;
                    check(vkCreateImageView(device,&vi,nullptr,&s.images[p/2]));
                    port.view=s.images[p/2];
                }
            }
        }
        // Trigger zero injects import errors. Positive sequences exercise
        // failed submissions and invalid receipts after publication.
        trigger=c.config[1];behavior=c.config[2];
        if(trigger){require(behavior>=1&&behavior<=3);return;}
        switch(behavior){
        case 0:break;
        case 1:out.driverUUID[0]^=1;break;
        case 2:out.memoryTypes[0]=32;break;
        case 3:--out.allocationBytes[0];break;
        case 4:out.base.returned=out.base.ready;break;
        default:require(false);
        }
    }

    void barrier(Frame& f,bool acquire){
        VkImageMemoryBarrier2 images[2*maxViews]{};
        VkBufferMemoryBarrier2 buffers[2*maxViews]{};
        auto scope=[&](auto& b,const StudioRenderPort& p){
            b.srcQueueFamilyIndex=acquire?VK_QUEUE_FAMILY_EXTERNAL:family;
            b.dstQueueFamilyIndex=acquire?family:VK_QUEUE_FAMILY_EXTERNAL;
            if(acquire){b.dstStageMask=p.stages;b.dstAccessMask=p.accessMask;}
            else{b.srcStageMask=p.stages;b.srcAccessMask=p.accessMask;}
        };
        for(uint32_t v=0;v<count;++v)for(uint32_t k=0;k<2;++k){
            const auto& image=f.surface[v].port[2*k];
            const auto& buffer=f.surface[v].port[2*k+1];
            auto& a=images[2*v+k];
            a.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
            a.image=image.image;a.subresourceRange=image.range;
            a.oldLayout=acquire?VK_IMAGE_LAYOUT_GENERAL:image.layout;
            a.newLayout=acquire?image.layout:VK_IMAGE_LAYOUT_GENERAL;
            scope(a,image);
            auto& b=buffers[2*v+k];
            b.sType=VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
            b.buffer=buffer.buffer;b.offset=buffer.offset;b.size=buffer.bytes;
            scope(b,buffer);
        }
        VkMemoryBarrier2 history{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        history.srcStageMask=history.dstStageMask=VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        history.srcAccessMask=VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        history.dstAccessMask=VK_ACCESS_2_SHADER_STORAGE_READ_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        VkDependencyInfo dependencies{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependencies.memoryBarrierCount=acquire&&(last||adopted);
        dependencies.pMemoryBarriers=&history;
        dependencies.bufferMemoryBarrierCount=dependencies.imageMemoryBarrierCount=count*2;
        dependencies.pImageMemoryBarriers=images;
        dependencies.pBufferMemoryBarriers=buffers;
        vkCmdPipelineBarrier2(f.cmd,&dependencies);
    }
    int32_t run(const StudioSubmitRequest& r,StudioSubmitReceipt& result){
        if(pending||r.slot>=slots||r.deviceId!=owner||r.generation!=generation||r.viewCount!=count||
           r.returnValue<=last||!r.readyValue||r.coverage!=(1ull<<objects)-1)return STUDIO_PASS_INCOMPATIBLE;
        const auto fault=trigger&&trigger==r.sequence?behavior:0;
        if(fault)trigger=0;
        if(fault==1)return STUDIO_PASS_FAILED;
        auto& f=frames[r.slot];
        uint64_t completed{};
        check(vkGetSemaphoreCounterValue(device,returned,&completed));
        require(completed>=f.last);
        check(vkResetCommandBuffer(f.cmd,0));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(f.cmd,&begin));
        if(queries){
            vkCmdResetQueryPool(f.cmd,queries,2*r.slot,2);
            vkCmdWriteTimestamp2(f.cmd,VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,queries,2*r.slot);
        }
        barrier(f,true);
        StudioRenderView views[maxViews]{};
        for(uint32_t i=0;i<count;++i){
            views[i]=r.views[i];views[i].ports=f.surface[i].port;
        }
        StudioRenderRecord request{sizeof(request),r.slot,f.cmd,r.origin,r.epoch,r.sequence,r.seconds,r.predictedNs,
            views,count,&result.commands};
        pending=true;pendingSlot=r.slot;
        if(auto rc=record(filter,&request);rc!=STUDIO_PASS_OK)return rc;
        barrier(f,false);
        if(queries)vkCmdWriteTimestamp2(f.cmd,VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,queries,2*r.slot+1);
        result.commands.barriers+=2*count*ports+(last||adopted);
        check(vkEndCommandBuffer(f.cmd));
        VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        wait.semaphore=ready;wait.value=r.readyValue;wait.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        auto signal=wait;signal.semaphore=returned;signal.value=r.returnValue;
        VkCommandBufferSubmitInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        command.commandBuffer=f.cmd;
        VkSubmitInfo2 info{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        info.waitSemaphoreInfoCount=info.commandBufferInfoCount=info.signalSemaphoreInfoCount=1;
        info.pWaitSemaphoreInfos=&wait;info.pCommandBufferInfos=&command;info.pSignalSemaphoreInfos=&signal;
        {
            std::lock_guard guard(service->submitMutex);
            check(vkQueueSubmit2(service->queue,1,&info,VK_NULL_HANDLE));
        }
        result={sizeof(result),STUDIO_QUEUED,r.slot,owner,generation,r.returnValue,r.coverage,result.commands};
        f.last=last=r.returnValue;
        if(fault==3)++result.generation;
        return fault==2?STUDIO_PASS_FAILED:STUDIO_PASS_OK;
    }
};
int32_t create(const StudioSubmitCreate* c,StudioSubmitImports* out,void** context)noexcept{
    if(!c||!out||!context||c->size<sizeof(*c)||c->abi!=STUDIO_SUBMIT_PASS_ABI||
       out->size<sizeof(StudioSubmitOpaqueImports)||!out->resources||!c->slots||c->slots>maxSlots||
       !c->viewCount||c->viewCount>maxViews||!c->resourceCount||c->resourceCount>maxObjects||
       c->portCount!=ports*c->viewCount||out->count!=c->slots*c->resourceCount||c->configWords!=3)
        return STUDIO_PASS_INCOMPATIBLE;
    *context=nullptr;
    try{
        auto a=std::make_unique<Adapter>();
        auto& payload=*reinterpret_cast<StudioSubmitOpaqueImports*>(out);
        require(payload.memoryTypes&&payload.allocationBytes);
        a->init(*c,payload);
        *context=a.release();
        return STUDIO_PASS_OK;
    }catch(VkResult rc){
        std::fprintf(stderr,"Opaque exporter preparation failed (%d)\n",int(rc));
        return rc==VK_ERROR_DEVICE_LOST?STUDIO_PASS_DEVICE_LOST:STUDIO_PASS_FAILED;
    }catch(...){return STUDIO_PASS_FAILED;}
}
int32_t submit(void* ctx,const StudioSubmitRequest* request,StudioSubmitReceipt* result)noexcept{
    *result={sizeof(*result),STUDIO_NOT_QUEUED};
    auto& a=*static_cast<Adapter*>(ctx);
    try{return a.run(*request,*result);}
    catch(VkResult rc){
        if(rc!=VK_ERROR_DEVICE_LOST)return STUDIO_PASS_FAILED;
        a.lost=true;
        result->state=STUDIO_QUEUE_UNKNOWN;
        return STUDIO_PASS_DEVICE_LOST;
    }catch(...){return STUDIO_PASS_FAILED;}
}
void accept(void* ctx,const StudioSubmitCommit* c)noexcept{
    auto& a=*static_cast<Adapter*>(ctx);
    if(!a.pending)return;
    StudioRenderCommit result{sizeof(result),a.pendingSlot,c->published,
        c->published?a.returned:VK_NULL_HANDLE,c->published?c->value:0};
    commit(a.filter,&result);
    a.pending=false;
}
uint32_t idle(void* ctx)noexcept{
    auto& a=*static_cast<Adapter*>(ctx);
    uint64_t done{};
    return a.lost||(vkGetSemaphoreCounterValue(a.device,a.returned,&done)==VK_SUCCESS&&done>=a.last);
}
uint32_t timing(void* ctx,uint32_t slot,uint64_t value,uint64_t* ticks,uint64_t* frequency)noexcept{
    if(!ctx||!ticks||!frequency||!value)return 0;
    auto& a=*static_cast<Adapter*>(ctx);
    if(!a.queries||slot>=a.slots||a.frames[slot].last!=value)return 0;
    uint64_t points[2]{};
    if(vkGetQueryPoolResults(a.device,a.queries,slot*2,2,sizeof(points),points,sizeof(uint64_t),
                             VK_QUERY_RESULT_64_BIT)!=VK_SUCCESS)return 0;
    const auto bits=a.service->timestampBits;
    *ticks=(points[1]-points[0])&(UINT64_MAX>>(64-bits));
    *frequency=a.frequency;
    return 1;
}
int32_t adopt(void* context,uint32_t i,const void* prior,uint32_t j)noexcept{
    auto& a=*static_cast<Adapter*>(context);
    const auto& b=*static_cast<const Adapter*>(prior);
    if(a.service!=b.service||a.last||b.pending||b.lost)return STUDIO_PASS_INCOMPATIBLE;
    const auto status=inherit(a.filter,i,b.filter,j);
    if(status==STUDIO_PASS_OK)a.adopted=true;
    return status;
}
const StudioSubmitPassApi api{sizeof(api),STUDIO_SUBMIT_PASS_ABI,"relay",17,2,STUDIO_PASS_BATCH,maxViews,1,
    maxSlots,STUDIO_SUBMIT_OPAQUE_WIN32_MEMORY,STUDIO_SUBMIT_OPAQUE_WIN32_TIMELINE,create,
    [](void* a){static_cast<Adapter*>(a)->close();},submit,accept,idle,
    [](void* a){delete static_cast<Adapter*>(a);},timing,adopt};
}
extern "C" __declspec(dllexport) const StudioSubmitPassApi* studioSubmitPass(uint32_t abi){
    return abi==STUDIO_SUBMIT_PASS_ABI?&api:nullptr;
}
