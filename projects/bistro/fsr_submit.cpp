// Standalone D3D12 producer on the Vulkan adapter. Only the public ABI crosses
// this boundary. Context history is per view, frame resources are per slot.
#include "SubmitPass.h"
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <api/include/ffx_api_loader.h>
#include <api/include/dx12/ffx_api_dx12.h>
#include <upscalers/include/ffx_upscale.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>

namespace {
using Microsoft::WRL::ComPtr;
constexpr uint32_t ports=5,maxSlots=3;
constexpr VkFormat formats[]{VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R32_SFLOAT,VK_FORMAT_R16G16_SFLOAT,
    VK_FORMAT_R8_UNORM,VK_FORMAT_R16G16B16A16_SFLOAT};
constexpr DXGI_FORMAT dx[]{DXGI_FORMAT_R16G16B16A16_FLOAT,DXGI_FORMAT_R32_FLOAT,DXGI_FORMAT_R16G16_FLOAT,
    DXGI_FORMAT_R8_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT};
constexpr const char* names[]{"color","depth","motion","reactive","result"};
void check(HRESULT hr){if(FAILED(hr))throw hr;}
void effect(uint32_t rc,const char* label){
    if(rc!=FFX_API_RETURN_OK){
        std::fprintf(stderr,"FFX %s failed (%u)\n",label,rc);
        throw E_FAIL;
    }
}
struct Handle {
    HANDLE value{};
    void close(){if(value){CloseHandle(value);value=nullptr;}}
    ~Handle(){close();}
};
struct Slot {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Resource> resource[ports];
    Handle shared[ports];
    D3D12_RESOURCE_BARRIER enter[ports]{},leave[ports]{};
    uint64_t last{};
};
float jitter(uint32_t i,uint32_t base){
    float f=1,s=0;
    while(i){f/=float(base);s+=float(i%base)*f;i/=base;}
    return s-.5f;
}
struct FSR {
    ComPtr<ID3D12Device> dev;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> ready,returned;
    ComPtr<ID3D12QueryHeap> timer;
    ComPtr<ID3D12Resource> readback;
    const uint64_t* results{};
    uint64_t frequency{},lastReturn{},lastReady{},generation{},deviceId{};
    uint32_t slots{},pendingSlot{};
    Handle host,done;
    Slot ring[maxSlots];
    bool pending{},unknown{},reset=true;
    ffxFunctions api{};
    ffxContext context{};
    ffxCreateBackendDX12Desc backend{};
    ffxCreateContextDescUpscaleVersion version{};
    ffxOverrideVersion pin{};
    ffxCreateContextDescUpscale init{};
    float nearZ{},farZ{},fov{},dt{},sharpness{};
    uint32_t phases{};
    ~FSR(){
        if(context&&api.DestroyContext(&context,nullptr)!=FFX_API_RETURN_OK)std::fprintf(stderr,"FFX destroy failed\n");
        if(results){D3D12_RANGE empty{};readback->Unmap(0,&empty);}
    }
    void createEffect(const StudioSubmitCreate& c,StudioSubmitImports& out){
        auto module=GetModuleHandleW(L"amd_fidelityfx_upscaler_dx12.dll");
        if(!module)throw E_NOINTERFACE;
        ffxLoadFunctions(&api,module);
        if(!api.Query||!api.CreateContext||!api.Dispatch||!api.DestroyContext)throw E_NOINTERFACE;
        nearZ=std::bit_cast<float>(c.config[0]);farZ=std::bit_cast<float>(c.config[1]);
        fov=std::bit_cast<float>(c.config[2]);dt=std::bit_cast<float>(c.config[3]);
        phases=c.config[4];sharpness=std::bit_cast<float>(c.config[5]);
        if(!(nearZ>0&&farZ>nearZ&&std::isfinite(farZ)&&fov>0&&fov<3.14f&&
             dt>0&&dt<1000&&phases&&phases<=256&&sharpness>=0&&sharpness<=1))throw E_INVALIDARG;
        backend.header.type=FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
        backend.device=dev.Get();
        ffxQueryDescGetVersions desc{};
        desc.header={FFX_API_QUERY_DESC_TYPE_GET_VERSIONS,&backend.header};
        desc.createDescType=FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
        desc.device=dev.Get();
        std::array<uint64_t,32> ids{};
        std::array<const char*,32> labels{};
        uint64_t count=ids.size();
        desc.outputCount=&count;desc.versionIds=ids.data();desc.versionNames=labels.data();
        effect(api.Query(nullptr,&desc.header),"enumerate providers");
        if(count>ids.size())throw E_FAIL;
        for(size_t i=0;i<count;i++){
            std::fprintf(stderr,"FSR available %s 0x%llx\n",labels[i]?labels[i]:"?",ids[i]);
            if(labels[i]&&std::strcmp(labels[i],"4.1.2")==0)pin.versionId=ids[i];
        }
        if(!pin.versionId){
            std::fprintf(stderr,"FSR 4.1.2 unavailable. Refusing an implicit downgrade.\n");
            throw DXGI_ERROR_UNSUPPORTED;
        }
        version.header={FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION,&backend.header};
        version.version=FFX_UPSCALER_VERSION;
        pin.header={FFX_API_DESC_TYPE_OVERRIDE_VERSION,&version.header};
        init.header={FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE,&pin.header};
        init.flags=FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE|FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
        auto* p=c.views[0].ports;
        init.maxRenderSize={p[0].extent.width,p[0].extent.height};
        init.maxUpscaleSize={p[4].extent.width,p[4].extent.height};
        init.fpMessage=[](uint32_t severity,const wchar_t* text){std::fprintf(stderr,"FFX %u %ls\n",severity,text);};
        effect(api.CreateContext(&context,&init.header,nullptr),"create");
        ffxQueryGetProviderVersion used{};
        used.header.type=FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
        effect(api.Query(&context,&used.header),"query active provider");
        if(used.versionId!=pin.versionId||!used.versionName||std::strcmp(used.versionName,"4.1.2"))throw E_FAIL;
        std::fprintf(stderr,"FSR active %s 0x%llx D3D12 %s\n",used.versionName,used.versionId,c.views[0].id);
        FfxApiEffectMemoryUsage bytes{};
        ffxQueryDescUpscaleGetGPUMemoryUsage memory{};
        memory.header.type=FFX_API_QUERY_DESC_TYPE_UPSCALE_GPU_MEMORY_USAGE;
        memory.gpuMemoryUsageUpscaler=&bytes;
        effect(api.Query(&context,&memory.header),"memory usage");
        std::fprintf(stderr,"FSR memory %llu\n",bytes.totalUsageInBytes);
        out.privateBytes=bytes.totalUsageInBytes;
    }
    void open(const StudioSubmitCreate& c,StudioSubmitImports& out){
        deviceId=c.deviceId;generation=c.generation;slots=c.slots;
        LUID id{};
        std::memcpy(&id,c.luid,sizeof(id));
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter1> adapter;
        check(CreateDXGIFactory2(0,IID_PPV_ARGS(&factory)));
        check(factory->EnumAdapterByLuid(id,IID_PPV_ARGS(&adapter)));
        check(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_12_0,IID_PPV_ARGS(&dev)));
        auto actual=dev->GetAdapterLuid();
        if(std::memcmp(&actual,&id,sizeof(id))||dev->GetNodeCount()!=1)throw DXGI_ERROR_UNSUPPORTED;
        D3D12_COMMAND_QUEUE_DESC q{D3D12_COMMAND_LIST_TYPE_COMPUTE,0,D3D12_COMMAND_QUEUE_FLAG_NONE,1};
        check(dev->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)));
        check(dev->CreateFence(0,D3D12_FENCE_FLAG_SHARED,IID_PPV_ARGS(&ready)));
        check(dev->CreateFence(0,D3D12_FENCE_FLAG_SHARED,IID_PPV_ARGS(&returned)));
        check(dev->CreateSharedHandle(ready.Get(),nullptr,GENERIC_ALL,nullptr,&host.value));
        check(dev->CreateSharedHandle(returned.Get(),nullptr,GENERIC_ALL,nullptr,&done.value));
        createEffect(c,out);
        auto make=[&](D3D12_RESOURCE_DESC desc,bool shared,ComPtr<ID3D12Resource>& dest){
            D3D12_HEAP_PROPERTIES h{};
            h.Type=shared?D3D12_HEAP_TYPE_DEFAULT:D3D12_HEAP_TYPE_READBACK;
            h.CreationNodeMask=h.VisibleNodeMask=1;
            auto bytes=dev->GetResourceAllocationInfo(1,1,&desc).SizeInBytes;
            if(!bytes||bytes==UINT64_MAX)throw DXGI_ERROR_UNSUPPORTED;
            check(dev->CreateCommittedResource(&h,shared?D3D12_HEAP_FLAG_SHARED:D3D12_HEAP_FLAG_NONE,&desc,
                shared?D3D12_RESOURCE_STATE_COMMON:D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&dest)));
            (shared?out.sharedBytes:out.privateBytes)+=bytes;
        };
        check(queue->GetTimestampFrequency(&frequency));
        D3D12_QUERY_HEAP_DESC query{D3D12_QUERY_HEAP_TYPE_TIMESTAMP,slots*2,1};
        check(dev->CreateQueryHeap(&query,IID_PPV_ARGS(&timer)));
        make({D3D12_RESOURCE_DIMENSION_BUFFER,0,16ull*slots,1,1,1,DXGI_FORMAT_UNKNOWN,{1,0},D3D12_TEXTURE_LAYOUT_ROW_MAJOR},false,readback);
        void* mapped=nullptr;
        check(readback->Map(0,nullptr,&mapped));
        results=static_cast<const uint64_t*>(mapped);
        for(uint32_t s=0;s<slots;s++){
            auto& f=ring[s];
            check(dev->CreateCommandAllocator(q.Type,IID_PPV_ARGS(&f.allocator)));
            check(dev->CreateCommandList(1,q.Type,f.allocator.Get(),nullptr,IID_PPV_ARGS(&f.list)));
            check(f.list->Close());
            for(uint32_t i=0;i<ports;i++){
                auto& p=c.resources[c.portResources[i]];
                auto flags=D3D12_RESOURCE_FLAG_NONE;
                if(p.imageUsage&VK_IMAGE_USAGE_STORAGE_BIT)flags|=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
                if(p.imageUsage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)flags|=D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
                make({D3D12_RESOURCE_DIMENSION_TEXTURE2D,0,p.width,p.height,1,1,dx[i],{1,0},
                    D3D12_TEXTURE_LAYOUT_UNKNOWN,flags},true,f.resource[i]);
                check(dev->CreateSharedHandle(f.resource[i].Get(),nullptr,GENERIC_ALL,nullptr,&f.shared[i].value));
                auto& b=f.enter[i];
                b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition={f.resource[i].Get(),D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                    D3D12_RESOURCE_STATE_COMMON,i==4?D3D12_RESOURCE_STATE_UNORDERED_ACCESS:D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
                f.leave[i]=b;
                std::swap(f.leave[i].Transition.StateBefore,f.leave[i].Transition.StateAfter);
            }
        }
        for(uint32_t s=0;s<slots;s++)for(uint32_t i=0;i<ports;i++)
            out.resources[s*ports+c.portResources[i]]=ring[s].shared[i].value;
        out.count=ports*slots;out.ready=host.value;out.returned=done.value;
        out.generation=generation;out.deviceId=deviceId;out.nodeMask=1;
        std::memcpy(out.luid,&actual,sizeof(actual));
    }
    void record(const StudioSubmitRequest& r){
        auto& f=ring[r.slot];
        check(f.allocator->Reset());
        auto* cmd=f.list.Get();
        check(cmd->Reset(f.allocator.Get(),nullptr));
        cmd->EndQuery(timer.Get(),D3D12_QUERY_TYPE_TIMESTAMP,2*r.slot);
        cmd->ResourceBarrier(ports,f.enter);
        ffxDispatchDescUpscale d{};
        d.header.type=FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
        d.commandList=cmd;
        d.color=ffxApiGetResourceDX12(f.resource[0].Get());
        d.depth=ffxApiGetResourceDX12(f.resource[1].Get());
        d.motionVectors=ffxApiGetResourceDX12(f.resource[2].Get());
        d.reactive=ffxApiGetResourceDX12(f.resource[3].Get());
        d.output=ffxApiGetResourceDX12(f.resource[4].Get(),FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
        auto index=uint32_t((r.sequence-1)%phases)+1;
        d.jitterOffset={jitter(index,2),jitter(index,3)};
        d.motionVectorScale={1,1};d.renderSize=init.maxRenderSize;d.upscaleSize=init.maxUpscaleSize;
        d.enableSharpening=sharpness>0;d.sharpness=sharpness;
        d.frameTimeDelta=dt;d.preExposure=1;d.reset=r.views[0].reset||reset;
        d.cameraNear=nearZ;d.cameraFar=farZ;d.cameraFovAngleVertical=fov;d.viewSpaceToMetersFactor=1;
        auto rc=api.Dispatch(&context,&d.header);
        cmd->ResourceBarrier(ports,f.leave);
        cmd->EndQuery(timer.Get(),D3D12_QUERY_TYPE_TIMESTAMP,2*r.slot+1);
        cmd->ResolveQueryData(timer.Get(),D3D12_QUERY_TYPE_TIMESTAMP,2*r.slot,2,readback.Get(),16ull*r.slot);
        check(cmd->Close());
        effect(rc,"dispatch");
    }
};

int32_t open(const StudioSubmitCreate* c,StudioSubmitImports* out,void** context)try{
    if(!c||!out||!context||c->size<sizeof(*c)||c->abi!=STUDIO_SUBMIT_PASS_ABI||!c->config||c->configWords!=6||
       !c->slots||c->slots>maxSlots||c->nodeMask!=1||!c->views||c->viewCount!=1||!c->views[0].id||
       !c->resources||c->resourceCount!=ports||!c->portResources||c->portCount!=ports||
       c->views[0].portCount!=ports||!c->views[0].ports||out->size<sizeof(*out)||
       !out->resources||out->count<ports*c->slots)return STUDIO_PASS_INCOMPATIBLE;
    uint32_t seen=0;
    for(uint32_t i=0;i<ports;i++){
        auto& p=c->views[0].ports[i];
        auto id=c->portResources[i];
        if(id>=ports||(seen&(1u<<id)))return STUDIO_PASS_INCOMPATIBLE;
        seen|=1u<<id;
        auto& spec=c->resources[id];
        if(p.size<sizeof(p)||!p.name||std::strcmp(p.name,names[i])||p.format!=formats[i]||
           p.access!=(i==4?STUDIO_PASS_WRITE:STUDIO_PASS_SAMPLE)||p.range.layerCount!=1||p.range.levelCount!=1||
           p.samples!=VK_SAMPLE_COUNT_1_BIT||p.extent.width!=p.rect.extent.width||p.extent.height!=p.rect.extent.height||
           spec.format!=p.format||spec.layers!=1||spec.width!=p.extent.width||spec.height!=p.extent.height||
           (i<4&&(spec.width!=c->views[0].ports[0].extent.width||spec.height!=c->views[0].ports[0].extent.height)))
            return STUDIO_PASS_INCOMPATIBLE;
    }
    auto f=std::make_unique<FSR>();
    out->sharedBytes=out->privateBytes=0;
    f->open(*c,*out);
    *context=f.release();return STUDIO_PASS_OK;
}catch(HRESULT hr){
    std::fprintf(stderr,"D3D12 FSR open failed 0x%08lx\n",hr);
    return STUDIO_PASS_FAILED;
}catch(...){return STUDIO_PASS_FAILED;}
void release(void* ptr){
    auto& f=*static_cast<FSR*>(ptr);
    f.host.close();f.done.close();
    for(auto& slot:f.ring)for(auto& handle:slot.shared)handle.close();
}
int32_t submit(void* ptr,const StudioSubmitRequest* request,StudioSubmitReceipt* out)try{
    if(!out||out->size<sizeof(*out))return STUDIO_PASS_INCOMPATIBLE;
    *out={sizeof(*out),STUDIO_NOT_QUEUED};
    if(!ptr||!request||request->size<sizeof(*request))return STUDIO_PASS_INCOMPATIBLE;
    auto& f=*static_cast<FSR*>(ptr);
    auto& r=*request;
    if(f.pending||f.unknown||r.slot>=f.slots||r.deviceId!=f.deviceId||r.generation!=f.generation||r.viewCount!=1||
       !r.views||!r.sequence||r.coverage!=(1ull<<ports)-1||r.readyValue<=f.lastReady||r.returnValue<=f.lastReturn||
       f.ring[r.slot].last>f.returned->GetCompletedValue())return STUDIO_PASS_INCOMPATIBLE;
    f.record(r);
    check(f.queue->Wait(f.ready.Get(),r.readyValue));
    f.unknown=true;out->state=STUDIO_QUEUE_UNKNOWN;
    ID3D12CommandList* list=f.ring[r.slot].list.Get();
    f.queue->ExecuteCommandLists(1,&list);
    check(f.queue->Signal(f.returned.Get(),r.returnValue));
    f.unknown=false;f.pending=true;f.pendingSlot=r.slot;
    f.lastReady=r.readyValue;f.lastReturn=f.ring[r.slot].last=r.returnValue;
    out->state=STUDIO_QUEUED;out->slot=r.slot;out->generation=f.generation;out->deviceId=f.deviceId;
    out->value=r.returnValue;out->coverage=r.coverage;out->commands.barriers=2;
    return STUDIO_PASS_OK;
}catch(HRESULT hr){
    std::fprintf(stderr,"D3D12 FSR dispatch failed 0x%08lx\n",hr);
    return STUDIO_PASS_FAILED;
}catch(...){return STUDIO_PASS_FAILED;}
void commit(void* ptr,const StudioSubmitCommit* c){
    auto& f=*static_cast<FSR*>(ptr);
    f.reset=!(f.pending&&c&&c->published&&c->slot==f.pendingSlot&&c->value==f.lastReturn&&
              c->generation==f.generation&&c->deviceId==f.deviceId);
    f.pending=false;
}
uint32_t quiet(void* ptr){
    auto& f=*static_cast<FSR*>(ptr);
    return FAILED(f.dev->GetDeviceRemovedReason())||(!f.unknown&&f.returned->GetCompletedValue()>=f.lastReturn);
}
uint32_t timing(void* ptr,uint32_t slot,uint64_t value,uint64_t* ticks,uint64_t* hz){
    auto& f=*static_cast<FSR*>(ptr);
    if(!value||slot>=f.slots||value!=f.ring[slot].last||f.returned->GetCompletedValue()<value||!ticks||!hz)return 0;
    *ticks=f.results[2*slot+1]-f.results[2*slot];*hz=f.frequency;return 1;
}
void destroy(void* ptr){delete static_cast<FSR*>(ptr);}
constexpr StudioSubmitPassApi api{sizeof(StudioSubmitPassApi),STUDIO_SUBMIT_PASS_ABI,"fsr4",1,1,
    STUDIO_PASS_SINGLE,1,1,maxSlots,STUDIO_SUBMIT_D3D12_RESOURCE,STUDIO_SUBMIT_D3D12_FENCE,
    open,release,submit,commit,quiet,destroy,timing,nullptr};
}
extern "C" __declspec(dllexport) const StudioSubmitPassApi* studioSubmitPass(uint32_t abi){
    return abi==STUDIO_SUBMIT_PASS_ABI?&api:nullptr;
}
