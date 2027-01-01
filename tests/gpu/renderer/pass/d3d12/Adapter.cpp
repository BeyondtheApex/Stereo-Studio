#include "Graphics.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>

namespace prism {
namespace {
constexpr uint32_t none=0,before=1,after=2,badReceipt=3,delay=4,badDevice=5;

bool compatible(const StudioSubmitCreate& c){
    if(c.size<sizeof(c)||c.abi!=STUDIO_SUBMIT_PASS_ABI||!c.deviceId||!c.generation||c.nodeMask!=1||
       !c.slots||c.slots>maxSlots||!c.viewCount||c.viewCount>maxViews||
       !c.resources||!c.resourceCount||c.resourceCount>maxResources||
       !c.views||!c.portResources||c.portCount!=ports*c.viewCount||
       !c.config||c.configWords!=3||c.config[0]>63||c.config[2]>badDevice)return false;

    constexpr const char* names[]{"source","guide","target","counters"};
    constexpr uint32_t access[]{STUDIO_PASS_SAMPLE,STUDIO_PASS_READ,STUDIO_PASS_WRITE,STUDIO_PASS_WRITE};
    uint32_t assigned[maxResources]{};
    for(uint32_t i=0;i<c.viewCount;++i){
        const auto& view=c.views[i];
        if(view.size<sizeof(view)||!view.id||!*view.id||!view.ports||view.portCount!=ports||
           (i&&std::strcmp(view.id,c.views[0].id)==0))return false;
        for(uint32_t p=0;p<ports;++p){
            uint32_t index=c.portResources[i*ports+p];
            if(index>=c.resourceCount)return false;
            const auto& meta=view.ports[p];
            const auto& spec=c.resources[index];
            if(spec.size<sizeof(spec)||spec.index!=index||meta.size<sizeof(meta)||meta.access!=access[p]||
               !meta.name||std::strcmp(meta.name,names[p])||meta.buffer||meta.image||meta.view||
               (assigned[index]&&assigned[index]!=p+1))return false;
            assigned[index]=p+1;
            if(p%2==0){
                const auto extent=view.ports[0].extent;
                const auto usage=p==0?VK_IMAGE_USAGE_SAMPLED_BIT:VK_IMAGE_USAGE_STORAGE_BIT;
                if(!spec.width||!spec.height||spec.width>D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION||
                   spec.height>D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION||!spec.layers||spec.layers>maxViews||
                   spec.format!=VK_FORMAT_R8G8B8A8_UNORM||meta.format!=spec.format||!(spec.imageUsage&usage)||
                   meta.samples!=VK_SAMPLE_COUNT_1_BIT||meta.viewType!=VK_IMAGE_VIEW_TYPE_2D||
                   meta.range.baseMipLevel||meta.range.levelCount!=1||meta.range.layerCount!=1||
                   meta.range.baseArrayLayer>=spec.layers||meta.range.aspectMask!=VK_IMAGE_ASPECT_COLOR_BIT||
                   meta.rect.offset.x||meta.rect.offset.y||meta.rect.extent.width!=spec.width||
                   meta.rect.extent.height!=spec.height||meta.extent.depth!=1||
                   meta.extent.width!=spec.width||meta.extent.height!=spec.height||
                   extent.width!=spec.width||extent.height!=spec.height)return false;
                if(i&&p==2&&index==c.portResources[p]&&
                   meta.range.baseArrayLayer==c.views[0].ports[p].range.baseArrayLayer)return false;
            }else{
                if(spec.format!=VK_FORMAT_UNDEFINED||!(spec.bufferUsage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)||
                   spec.imageUsage||spec.bytes>(1ull<<30)||meta.bytes!=(p==1?4:16)||meta.offset%4||
                   meta.offset>spec.bytes||meta.bytes>spec.bytes-meta.offset)return false;
                if(i&&p==3&&index==c.portResources[p]){
                    const auto other=c.views[0].ports[p].offset;
                    if(meta.offset<other+16&&other<meta.offset+16)return false;
                }
            }
        }
    }
    for(uint32_t i=0;i<c.resourceCount;++i)if(!assigned[i])return false;
    return true;
}

// Test-only delay, independent of both shared timeline writers. The two
// normal modes never acquire a lock or enqueue a CPU-controlled fence.
struct Gate {
    static inline SRWLOCK lock=SRWLOCK_INIT;
    static inline Gate* first{};
    Gate* next{};
    ComPtr<ID3D12Fence> fence;
    HRESULT attach(ID3D12Device* device)noexcept{
        const auto hr=device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence));
        if(FAILED(hr))return hr;
        AcquireSRWLockExclusive(&lock);
        next=first;first=this;
        ReleaseSRWLockExclusive(&lock);
        return S_OK;
    }
    ~Gate(){
        if(!fence)return;
        AcquireSRWLockExclusive(&lock);
        auto** it=&first;
        while(*it&&*it!=this)it=&(*it)->next;
        if(*it)*it=next;
        ReleaseSRWLockExclusive(&lock);
    }
};

struct Adapter:Graphics {
    Gate gate;
    uint32_t behavior{},trigger{},submittedSlot{};
    bool fired{},pending{},reset{true},uncertain{};
    bool valid(const StudioSubmitRequest& r)const noexcept{
        if(r.size<sizeof(r)||handles||pending||uncertain||r.slot>=slots||r.generation!=generation||
           r.deviceId!=deviceId||!r.epoch||!r.origin||!r.sequence||r.coverage!=(uint64_t(1)<<resources)-1||
           r.readyValue<=lastReady||r.readyValue==UINT64_MAX||r.returnValue<=lastReturn||r.returnValue==UINT64_MAX||
           !r.views||r.viewCount!=count)return false;
        for(uint32_t i=0;i<count;++i){
            const auto& v=r.views[i];
            if(v.size<sizeof(v)||!v.id||v.id!=views[i].id||v.reset>1||
               (reset&&!v.reset)||!v.sample||v.sample!=(v.reset?1:views[i].sample+1))return false;
        }
        return true;
    }
    int32_t run(const StudioSubmitRequest& r,StudioSubmitReceipt& out)noexcept{
        if(!valid(r))return STUDIO_PASS_INCOMPATIBLE;
        auto& frame=frames[r.slot];
        if(frame.last){
            const auto done=returned.object->GetCompletedValue();
            if(done==UINT64_MAX)return STUDIO_PASS_DEVICE_LOST;
            if(done<frame.last)return STUDIO_PASS_INCOMPATIBLE;
            for(auto& source:frame.seed)if(source)source.Reset();
        }
        const auto fault=!fired&&behavior!=none&&trigger==r.sequence?behavior:none;
        fired|=fault!=none;
        if(fault==before)return STUDIO_PASS_FAILED;
        StudioRenderCommands cost{};
        if(FAILED(record(r,cost)))return STUDIO_PASS_FAILED;

        // A failed submission cannot install an imaginary timeline value.
        // From the first enqueue, an uncertain signal quarantines this adapter.
        if(FAILED(queue->Wait(ready.object.Get(),r.readyValue)))return STUDIO_PASS_DEVICE_LOST;
        out.state=STUDIO_QUEUE_UNKNOWN;
        uncertain=true;
        ID3D12CommandList* list=frame.commands.Get();
        queue->ExecuteCommandLists(1,&list);
        if(fault==delay&&FAILED(queue->Wait(gate.fence.Get(),1)))return STUDIO_PASS_DEVICE_LOST;
        if(FAILED(queue->Signal(returned.object.Get(),r.returnValue)))return STUDIO_PASS_DEVICE_LOST;
        uncertain=false;
        pending=true;submittedSlot=r.slot;
        if(!lastReturn)for(uint32_t i=0;i<count;++i)frame.seed[i]=std::move(views[i].seed);
        lastReady=r.readyValue;
        lastReturn=frames[r.slot].last=r.returnValue;
        for(uint32_t i=0;i<count;++i)views[i].pending=r.views[i].sample;
        out.state=STUDIO_QUEUED;
        out.deviceId=deviceId;out.generation=generation+(fault==badReceipt);out.slot=r.slot;
        out.value=r.returnValue;out.coverage=r.coverage;out.commands=cost;
        return fault==after?STUDIO_PASS_FAILED:STUDIO_PASS_OK;
    }
};

int32_t open(const StudioSubmitCreate* c,StudioSubmitImports* out,void** ptr)noexcept{
    if(!ptr)return STUDIO_PASS_INCOMPATIBLE;
    *ptr=nullptr;
    if(!c||!out||out->size<sizeof(*out)||!compatible(*c)||!out->resources||
       out->count<c->resourceCount*c->slots)return STUDIO_PASS_INCOMPATIBLE;
    try{
        auto adapter=std::make_unique<Adapter>();
        adapter->behavior=c->config[2];adapter->trigger=c->config[1];
        // Do not expose any borrowed handle until every part of the
        // generation, including optional fault-test services, is ready.
        std::array<HANDLE,maxSlots*maxResources> handles{};
        StudioSubmitImports prepared{sizeof(prepared)};
        prepared.resources=handles.data();
        adapter->initialize(*c,prepared);
        if(adapter->behavior==delay&&FAILED(adapter->gate.attach(adapter->device.Get())))return STUDIO_PASS_FAILED;
        if(adapter->behavior==badDevice)prepared.luid[0]^=1;
        std::copy_n(handles.data(),prepared.count,out->resources);
        prepared.resources=out->resources;
        *out=prepared;
        *ptr=adapter.release();
        return STUDIO_PASS_OK;
    }catch(HRESULT hr){
        std::fprintf(stderr,"D3D12 pass preparation failed (0x%08lx)\n",static_cast<unsigned long>(hr));
        return hr==DXGI_ERROR_UNSUPPORTED||hr==DXGI_ERROR_NOT_FOUND?STUDIO_PASS_INCOMPATIBLE:STUDIO_PASS_FAILED;
    }catch(...){return STUDIO_PASS_FAILED;}
}
void closeHandles(void* pointer)noexcept{
    if(pointer)static_cast<Adapter*>(pointer)->releaseHandles();
}
int32_t submit(void* pointer,const StudioSubmitRequest* request,StudioSubmitReceipt* out)noexcept{
    if(!out||out->size<sizeof(*out))return STUDIO_PASS_INCOMPATIBLE;
    *out={sizeof(*out),STUDIO_NOT_QUEUED};
    if(!pointer||!request)return STUDIO_PASS_INCOMPATIBLE;
    return static_cast<Adapter*>(pointer)->run(*request,*out);
}
void commit(void* pointer,const StudioSubmitCommit* c)noexcept{
    auto& f=*static_cast<Adapter*>(pointer);
    const bool valid=f.pending&&c&&c->size>=sizeof(*c)&&c->published==1&&c->slot==f.submittedSlot&&
          c->generation==f.generation&&c->deviceId==f.deviceId&&c->value==f.lastReturn;
    if(valid)for(uint32_t i=0;i<f.count;++i)f.views[i].sample=f.views[i].pending;
    f.reset=!valid;
    f.pending=false;
}
uint32_t quiet(void* pointer)noexcept{
    if(!pointer)return 1;
    auto& f=*static_cast<Adapter*>(pointer);
    if(f.uncertain)return FAILED(f.device->GetDeviceRemovedReason());
    return !f.lastReturn||f.returned.object->GetCompletedValue()>=f.lastReturn;
}
int32_t inherit(void* dest,uint32_t eye,const void* src,uint32_t priorEye)noexcept{
    if(!dest||!src||dest==src)return STUDIO_PASS_INCOMPATIBLE;
    auto& a=*static_cast<Adapter*>(dest);
    auto& b=*static_cast<const Adapter*>(src);
    if(a.lastReturn||a.deviceId!=b.deviceId||a.device.Get()!=b.device.Get()||
       eye>=a.count||priorEye>=b.count||b.pending||b.uncertain)return STUDIO_PASS_INCOMPATIBLE;
    auto& target=a.views[eye];
    const auto& prior=b.views[priorEye];
    if(target.id!=prior.id||!prior.sample||target.seed)return STUDIO_PASS_INCOMPATIBLE;
    target.sample=prior.sample;
    target.seed=prior.seed?prior.seed:b.history;
    target.seedIndex=prior.seed?prior.seedIndex:priorEye;
    a.reset=false;
    return STUDIO_PASS_OK;
}
void destroy(void* pointer)noexcept{delete static_cast<Adapter*>(pointer);}

uint32_t timing(void* pointer,uint32_t slot,uint64_t value,uint64_t* ticks,uint64_t* frequency)noexcept{
    if(!pointer||!ticks||!frequency||!value)return 0;
    auto& f=*static_cast<Adapter*>(pointer);
    if(!f.result||slot>=f.slots||f.frames[slot].last!=value)return 0;
    const auto done=f.returned.object->GetCompletedValue();
    if(done==UINT64_MAX||done<value)return 0;
    const auto* pair=f.result+2*slot;
    *ticks=pair[1]-pair[0];*frequency=f.frequency;
    return 1;
}
}

void release()noexcept{
    AcquireSRWLockShared(&Gate::lock);
    for(auto* p=Gate::first;p;p=p->next)p->fence->Signal(1);
    ReleaseSRWLockShared(&Gate::lock);
}

extern const StudioSubmitPassApi api{
    sizeof(StudioSubmitPassApi),STUDIO_SUBMIT_PASS_ABI,"prism",
    17,2,STUDIO_PASS_BATCH,maxViews,1,maxSlots,STUDIO_SUBMIT_D3D12_RESOURCE,STUDIO_SUBMIT_D3D12_FENCE,
    open,closeHandles,submit,commit,quiet,destroy,timing,inherit};
}
