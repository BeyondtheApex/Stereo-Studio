// A second D3D12 queue stands in for the producer and consumer. This exercises
// both forms of the adapter independently of the engine and of Vulkan interop.
#include "SubmitPass.h"
#include <cstddef>
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

extern "C" const StudioSubmitPassApi* studioDirectSubmitPass(uint32_t);
extern "C" void studioDirectReleaseGate();

namespace {
using Microsoft::WRL::ComPtr;
using Api=StudioSubmitPassApi;
using Release=void(*)();
constexpr uint32_t slots=3,width=32,height=16,pitch=256,layer=pitch*height,page=layer*2+512;
constexpr uint64_t identity=557,generation=19;
constexpr uint32_t key(uint32_t eye){return 11+17*eye;}

void need(bool valid,const char* what){if(!valid)throw std::runtime_error(what);}
void ok(HRESULT hr){if(FAILED(hr))throw hr;}

struct Project {
    uint32_t config[3]{7,1,0};
    uint32_t index[8]{0,1,2,3,0,4,2,5};
    StudioSubmitResource images[6]{};
    StudioRenderPort ports[2][4]{};
    StudioRenderView views[2]{};
    StudioSubmitCreate request{};
    StudioSubmitImports out{};
    HANDLE handles[6*slots]{};
    Project(LUID luid,uint32_t eyes,uint32_t fault){
        config[2]=fault;
        const auto n=2+eyes*2;
        request={sizeof(request),STUDIO_SUBMIT_PASS_ABI,slots,1,{},identity,generation,"grade","grade.0",
                 config,3,images,n,views,eyes,index,4*eyes};
        std::memcpy(request.luid,&luid,sizeof(luid));
        out.size=sizeof(out);out.resources=handles;out.count=slots*n;
        for(uint32_t i=0;i<n;++i){
            auto& r=images[i];r.size=sizeof(r);r.index=i;
            if(i==0||i==2){
                r.width=width;r.height=height;r.layers=eyes;r.format=VK_FORMAT_R8G8B8A8_UNORM;
                r.imageUsage=VK_IMAGE_USAGE_SAMPLED_BIT|
                    (i?VK_IMAGE_USAGE_STORAGE_BIT:VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
            }else{
                r.bufferUsage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;r.bytes=(i==1||i==4)?4:16;
            }
        }
        constexpr const char* names[]{"source","guide","target","counters"};
        constexpr uint32_t roles[]{STUDIO_PASS_SAMPLE,STUDIO_PASS_READ,STUDIO_PASS_WRITE,STUDIO_PASS_WRITE};
        for(uint32_t i=0;i<eyes;++i){
            views[i]={sizeof(StudioRenderView),1,i?"B":"A",1,4,ports[i]};
            for(uint32_t j=0;j<4;++j){
                auto& p=ports[i][j];auto& desc=images[index[i*4+j]];
                p.size=sizeof(p);p.name=names[j];p.access=roles[j];
                if(j%2){
                    p.bytes=desc.bytes;p.bufferUsage=desc.bufferUsage;
                }else{
                    p.viewType=VK_IMAGE_VIEW_TYPE_2D;p.format=desc.format;p.imageUsage=desc.imageUsage;
                    p.samples=VK_SAMPLE_COUNT_1_BIT;p.extent={width,height,1};
                    p.range={VK_IMAGE_ASPECT_COLOR_BIT,0,1,i,1};p.rect.extent={width,height};
                }
            }
        }
    }
};

struct Host {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> cmd;
    ComPtr<ID3D12Fence> completed;
    ComPtr<ID3D12Resource> upload,readback;
    HANDLE event{};
    uint64_t serial{};

    explicit Host(ID3D12Device* owner):device(owner){
        const D3D12_COMMAND_QUEUE_DESC queueInfo{D3D12_COMMAND_LIST_TYPE_DIRECT};
        ok(device->CreateCommandQueue(&queueInfo,IID_PPV_ARGS(&queue)));
        ok(device->CreateCommandAllocator(queueInfo.Type,IID_PPV_ARGS(&allocator)));
        ok(device->CreateCommandList(0,queueInfo.Type,allocator.Get(),nullptr,IID_PPV_ARGS(&cmd)));
        ok(cmd->Close());
        ok(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&completed)));
        auto stage=[&](D3D12_HEAP_TYPE kind,D3D12_RESOURCE_STATES state,ID3D12Resource** dest){
            D3D12_HEAP_PROPERTIES properties{kind};
            properties.CreationNodeMask=properties.VisibleNodeMask=1;
            D3D12_RESOURCE_DESC desc{D3D12_RESOURCE_DIMENSION_BUFFER,0,page*slots,1,1,1,DXGI_FORMAT_UNKNOWN,
                                      {1,0},D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
            ok(device->CreateCommittedResource(&properties,D3D12_HEAP_FLAG_NONE,&desc,state,nullptr,IID_PPV_ARGS(dest)));
        };
        stage(D3D12_HEAP_TYPE_UPLOAD,D3D12_RESOURCE_STATE_GENERIC_READ,&upload);
        stage(D3D12_HEAP_TYPE_READBACK,D3D12_RESOURCE_STATE_COPY_DEST,&readback);
        void* mapped=nullptr;
        const D3D12_RANGE empty{};
        ok(upload->Map(0,&empty,&mapped));
        for(uint32_t eye=0;eye<2;++eye){
            auto* bytes=static_cast<unsigned char*>(mapped);
            for(uint32_t y=0;y<height;++y)for(uint32_t x=0;x<width;++x){
                const unsigned char pixel[]{(unsigned char)x,(unsigned char)y,13,255};
                std::memcpy(bytes+eye*layer+y*pitch+4*x,pixel,4);
            }
            auto k=key(eye);
            std::memcpy(bytes+2*layer+eye*16,&k,sizeof(k));
        }
        upload->Unmap(0,nullptr);
        event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        need(event,"CreateEvent");
    }
    ~Host(){if(event)CloseHandle(event);}
    void begin(){ok(allocator->Reset());ok(cmd->Reset(allocator.Get(),nullptr));}
    void submit(){
        ok(cmd->Close());
        ID3D12CommandList* list=cmd.Get();
        queue->ExecuteCommandLists(1,&list);
    }
    void retire(){
        ok(queue->Signal(completed.Get(),++serial));
        ok(completed->SetEventOnCompletion(serial,event));
        need(WaitForSingleObject(event,10000)==WAIT_OBJECT_0&&completed->GetCompletedValue()==serial,
             "Host queue did not retire");
    }
    void transfer(ID3D12Resource* image,ID3D12Resource* data,uint32_t eye,uint32_t slot,bool input){
        auto* heap=input?upload.Get():readback.Get();
        const auto offset=input?0:slot*page;
        D3D12_TEXTURE_COPY_LOCATION row{},slice{};
        row.pResource=heap;row.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        row.PlacedFootprint={offset+eye*layer,{DXGI_FORMAT_R8G8B8A8_UNORM,width,height,1,pitch}};
        slice.pResource=image;slice.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;slice.SubresourceIndex=eye;
        const auto use=input?D3D12_RESOURCE_STATE_COPY_DEST:D3D12_RESOURCE_STATE_COPY_SOURCE;
        D3D12_RESOURCE_BARRIER barriers[2]{};
        barriers[0].Transition={image,eye,D3D12_RESOURCE_STATE_COMMON,use};
        barriers[1].Transition={data,0,D3D12_RESOURCE_STATE_COMMON,use};
        cmd->ResourceBarrier(2,barriers);
        if(input){
            cmd->CopyTextureRegion(&slice,0,0,0,&row,nullptr);
            cmd->CopyBufferRegion(data,0,heap,offset+2*layer+eye*16,4);
        }else{
            cmd->CopyTextureRegion(&row,0,0,0,&slice,nullptr);
            cmd->CopyBufferRegion(heap,offset+2*layer+eye*16,data,0,16);
        }
        for(auto& b:barriers)std::swap(b.Transition.StateBefore,b.Transition.StateAfter);
        cmd->ResourceBarrier(2,barriers);
    }
    void inspect(uint32_t eyes,uint32_t first){
        void* data=nullptr;
        ok(readback->Map(0,nullptr,&data));
        for(uint32_t slot=0;slot<slots;++slot)for(uint32_t i=0;i<eyes;++i){
            const auto* bytes=static_cast<const unsigned char*>(data)+slot*page;
            const auto ordinal=first+slot;
            uint32_t expected[]{width*height,key(i)*ordinal,ordinal,key(i)};
            need(!std::memcmp(bytes+2*layer+16*i,expected,sizeof(expected)),"Wrong per-view counter or history");
            for(uint32_t y=0;y<height;++y)for(uint32_t x=0;x<width;++x){
                const auto* p=bytes+i*layer+y*pitch+4*x;
                need(p[0]==x+key(i)&&p[1]==y+7&&p[2]==13+ordinal&&p[3]==255,"Wrong per-eye RGBA");
            }
        }
        const D3D12_RANGE empty{};
        readback->Unmap(0,&empty);
    }
};

uint64_t exercise(Host& host,StudioSubmitPassEntry entry,Release release,uint32_t eyes,uint32_t fault,
                  bool timed=true){
    SetEnvironmentVariableW(L"STUDIO_D3D12_TIMESTAMPS",timed?L"1":nullptr);
    need(!entry(0),"Accepted other ABI");
    const auto* api=entry(STUDIO_SUBMIT_PASS_ABI);
    need(api&&api->size>=offsetof(Api,inherit)&&api->abi==1&&api->contract==17&&api->configVersion==2&&
         api->mode==STUDIO_PASS_BATCH&&api->maxBatch==2&&api->history&&api->maxSlots==slots&&
         api->memoryType==STUDIO_SUBMIT_D3D12_RESOURCE&&api->semaphoreType==STUDIO_SUBMIT_D3D12_FENCE&&
         !std::strcmp(api->name,"prism"),"Missing API");
    Project plan(host.device->GetAdapterLuid(),eyes,fault);
    auto& c=plan.request;auto& out=plan.out;
    void* context{};
    if(!fault){
        auto refuse=[&](){
            need(api->create(&c,&out,&context)==STUDIO_PASS_INCOMPATIBLE&&!context,"Invalid metadata accepted");
        };
        c.nodeMask=3;refuse();c.nodeMask=1;
        auto actual=host.device->GetAdapterLuid();
        std::memset(c.luid,0xff,sizeof(c.luid));refuse();
        need(!out.ready&&!out.returned&&!out.resources[0],"Failed probe published handles");
        std::memcpy(c.luid,&actual,sizeof(actual));
        c.portCount--;refuse();c.portCount++;
        plan.images[0].imageUsage=0;refuse();
        plan.images[0].imageUsage=VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        plan.ports[0][3].offset=4;refuse();plan.ports[0][3].offset=0;
        if(eyes==2){
            plan.ports[1][2].range.baseArrayLayer=0;refuse();
            plan.ports[1][2].range.baseArrayLayer=1;
        }
    }
    need(api->create(&c,&out,&context)==STUDIO_PASS_OK&&context,"Cannot create D3D12 pass");
    const auto count=c.resourceCount;
    need(out.deviceId==identity&&out.generation==generation&&out.nodeMask==1&&out.count==slots*count&&
         out.sharedBytes>0&&out.privateBytes>0&&out.ready!=out.returned,"Inconsistent imports");
    need((std::memcmp(c.luid,out.luid,8)!=0)==(fault==5),"Wrong adapter identity");
    if(fault==5){
        api->destroy(context);
        DWORD flags=0;
        need(!GetHandleInformation(out.ready,&flags),"Creation rollback leaked a handle");
        return out.privateBytes;
    }
    auto* device=host.device.Get();
    ComPtr<ID3D12Fence> ready,returned;
    ok(device->OpenSharedHandle(out.ready,IID_PPV_ARGS(&ready)));
    ok(device->OpenSharedHandle(out.returned,IID_PPV_ARGS(&returned)));
    ComPtr<ID3D12Resource> inputs[slots][6];
    for(uint32_t s=0;s<slots;++s)for(uint32_t i=0;i<count;++i)
        ok(device->OpenSharedHandle(out.resources[s*count+i],IID_PPV_ARGS(&inputs[s][i])));
    api->releaseHandles(context);api->releaseHandles(context);
    DWORD flags=0;
    need(!GetHandleInformation(out.ready,&flags)&&!GetHandleInformation(out.returned,&flags),"Live fence handle");
    for(uint32_t i=0;i<out.count;++i)need(!GetHandleInformation(out.resources[i],&flags),"Live resource handle");
    auto transfer=[&](bool input){
        host.begin();
        for(uint32_t s=0;s<slots;++s)for(uint32_t eye=0;eye<eyes;++eye){
            auto* slot=inputs[s];
            const auto i=4*eye+(input?0:2);
            host.transfer(slot[plan.index[i]].Get(),slot[plan.index[i+1]].Get(),eye,s,input);
        }
        host.submit();
    };
    transfer(true);
    host.retire();
    auto* queue=host.queue.Get();
    StudioSubmitRequest req{sizeof(req),0,identity,generation,1,1,(1ull<<count)-1,
                            19,1,1,0.,0,plan.views,eyes};
    auto notify=[&](bool published){
        StudioSubmitCommit confirm{sizeof(confirm),req.slot,published,identity,generation,req.returnValue};
        api->commit(context,&confirm);
    };
    auto reject=[&](){
        StudioSubmitReceipt receipt{sizeof(receipt)};
        need(api->submit(context,&req,&receipt)==STUDIO_PASS_INCOMPATIBLE&&receipt.state==STUDIO_NOT_QUEUED,
             "Bad request admitted");
        notify(false);
    };
    req.coverage--;reject();req.coverage++;
    req.generation++;reject();req.generation--;
    req.slot=slots;reject();req.slot=0;
    uint64_t ticks=0,frequency=0;
    if(fault){
        ok(queue->Signal(ready.Get(),1));
        StudioSubmitReceipt receipt{sizeof(receipt)};
        const auto status=api->submit(context,&req,&receipt);
        need(status==((fault==1||fault==2)?STUDIO_PASS_FAILED:STUDIO_PASS_OK),"Fault return status");
        need(receipt.state==(fault==1?STUDIO_NOT_QUEUED:STUDIO_QUEUED),"Fault queue state");
        if(fault==3)need(receipt.generation!=generation,"Missing malformed receipt");
        notify(false);
        if(fault==4){
            need(!api->quiescent(context)&&!api->timing(context,0,1,&ticks,&frequency),"Premature retirement");
            req.readyValue=req.returnValue=req.sequence=2;
            reject();
            release();
        }
        if(fault!=1){
            ok(queue->Wait(returned.Get(),1));
            host.retire();
        }
        need(api->quiescent(context)&&returned->GetCompletedValue()==uint64_t(fault!=1),"Incorrect final fence");
    }
    // Issue three slots together. Retire all three before reuse. The second
    // cohort shares the same descriptors, while history continues per eye.
    for(uint32_t n=0;n<2;++n){
        for(uint32_t s=0;s<slots;++s){
            const auto ordinal=n*slots+s+1;
            req.slot=s;req.readyValue=req.returnValue=req.sequence=ordinal+uint64_t(fault!=0);
            for(uint32_t i=0;i<eyes;++i){
                plan.views[i].sample=ordinal;
                plan.views[i].reset=ordinal==1;
            }
            ok(queue->Signal(ready.Get(),req.readyValue));
            StudioSubmitReceipt receipt{sizeof(receipt)};
            need(api->submit(context,&req,&receipt)==STUDIO_PASS_OK&&receipt.state==STUDIO_QUEUED&&
                 receipt.deviceId==identity&&receipt.generation==generation&&receipt.value==req.returnValue&&
                 receipt.coverage==req.coverage&&receipt.slot==s&&receipt.commands.dispatches==eyes&&
                 receipt.commands.barriers>=2*count&&!receipt.commands.copyBytes,"Unexpected queue receipt");
            notify(true);
        }
        ok(queue->Wait(returned.Get(),req.returnValue));
        transfer(false);
        host.retire();
        need(api->quiescent(context),"Lost completion");
        host.inspect(eyes,1+n*slots);
        for(uint32_t s=0;s<slots;++s){
            const auto value=req.returnValue-slots+1+s;
            need(!api->timing(context,s,value+1,&ticks,&frequency),"Reported timing for wrong activation");
            if(timed)need(api->timing(context,s,value,&ticks,&frequency)&&frequency&&ticks,"Missing GPU interval");
            else need(!api->timing(context,s,value,&ticks,&frequency)&&!ticks&&!frequency,
                      "Returned interval with profiling disabled");
        }
    }
    api->destroy(context);
    std::printf("views=%u fault=%u slots=%u shared=%llu private=%llu timing_frequency=%llu\n",
                eyes,fault,slots,out.sharedBytes,out.privateBytes,frequency);
    return out.privateBytes;
}

bool verify(ID3D12Device* device,const wchar_t* path){
    ComPtr<ID3D12InfoQueue> log;
    device->QueryInterface(IID_PPV_ARGS(&log));
    {
        Host host(device);
        HMODULE module=LoadLibraryExW(path,nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        need(module,"Load test adapter");
        auto entry=std::bit_cast<StudioSubmitPassEntry>(GetProcAddress(module,"studioSubmitPass"));
        auto release=std::bit_cast<Release>(GetProcAddress(module,"studioReleaseGate"));
        need(entry&&release,"Adapter entry points");
        for(bool direct:{true,false}){
            auto test=[&](uint32_t eyes,uint32_t fault,bool timed=true){
                return exercise(host,direct?studioDirectSubmitPass:entry,direct?studioDirectReleaseGate:release,
                                eyes,fault,timed);
            };
            test(1,0);
            const auto unprofiled=test(2,0,false);
            need(test(2,0)>unprofiled,"Disabling timing retained the query readback allocation");
            for(uint32_t fault=1;fault<=5;++fault)test(2,fault);
        }
        need(FreeLibrary(module)&&!GetModuleHandleW(path),"DLL was not unloaded");
    }
    uint32_t errors=0;
    if(log)for(uint64_t i=0;i<log->GetNumStoredMessages();++i){
        SIZE_T size=0;
        ok(log->GetMessage(i,nullptr,&size));
        std::vector<std::byte> bytes(size);
        auto* message=reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
        ok(log->GetMessage(i,message,&size));
        if(message->Severity<=D3D12_MESSAGE_SEVERITY_WARNING){
            std::fprintf(stderr,"%s\n",message->pDescription);
            ++errors;
        }
    }
    const auto luid=device->GetAdapterLuid();
    std::printf("LUID=%08lx:%08lx direct=8 dll=8 debug=%d warnings_or_errors=%u\n",
                static_cast<unsigned long>(luid.HighPart),luid.LowPart,int(bool(log)),errors);
    return !errors;
}
}

int wmain(int argc,wchar_t** argv)try{
    need(argc==2,"Expected an absolute adapter DLL path");
    ComPtr<ID3D12Debug> debug;
    if(SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))debug->EnableDebugLayer();
    ComPtr<IDXGIFactory4> factory;
    ok(CreateDXGIFactory2(0,IID_PPV_ARGS(&factory)));
    uint32_t devices=0;
    for(uint32_t i=0;;++i){
        ComPtr<IDXGIAdapter1> adapter;
        const auto hr=factory->EnumAdapters1(i,&adapter);
        if(hr==DXGI_ERROR_NOT_FOUND)break;
        ok(hr);
        DXGI_ADAPTER_DESC1 info{};
        ok(adapter->GetDesc1(&info));
        if(info.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)continue;
        ComPtr<ID3D12Device> device;
        if(FAILED(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device)))||
           device->GetNodeCount()!=1)continue;
        need(verify(device.Get(),argv[1]),"D3D12 validation");
        ++devices;
    }
    if(!devices){std::puts("No compatible hardware D3D12 adapter");return 77;}
    return 0;
}catch(HRESULT error){
    std::fprintf(stderr,"D3D12 HRESULT 0x%08lx\n",static_cast<unsigned long>(error));
    return 1;
}catch(const std::exception& error){
    std::fprintf(stderr,"%s\n",error.what());
    return 1;
}
