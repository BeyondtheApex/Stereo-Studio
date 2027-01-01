#include "Graphics.hpp"
#include "prism.inc.h"
#include <cstring>
#include <utility>

namespace prism {
namespace {
void require(HRESULT result){
    if(FAILED(result))throw result;
}
D3D12_RESOURCE_DESC buffer(uint64_t size,D3D12_RESOURCE_FLAGS flags){
    return {D3D12_RESOURCE_DIMENSION_BUFFER,0,size,1,1,1,DXGI_FORMAT_UNKNOWN,{1,0},
            D3D12_TEXTURE_LAYOUT_ROW_MAJOR,flags};
}
D3D12_RESOURCE_DESC shape(const StudioSubmitResource& spec){
    if(spec.format==VK_FORMAT_UNDEFINED)return buffer(spec.bytes,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    D3D12_RESOURCE_FLAGS flags=D3D12_RESOURCE_FLAG_NONE;
    if(spec.imageUsage&VK_IMAGE_USAGE_STORAGE_BIT)flags|=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if(spec.imageUsage&VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)flags|=D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    return {D3D12_RESOURCE_DIMENSION_TEXTURE2D,0,spec.width,spec.height,UINT16(spec.layers),1,
            DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D12_TEXTURE_LAYOUT_UNKNOWN,flags};
}
}

Graphics::~Graphics(){
    if(result){
        const D3D12_RANGE noWrites{};
        readback->Unmap(0,&noWrites);
    }
}
void Graphics::initialize(const StudioSubmitCreate& spec,StudioSubmitImports& out){
    deviceId=spec.deviceId;generation=spec.generation;node=spec.nodeMask;
    slots=spec.slots;count=spec.viewCount;resources=spec.resourceCount;strength=spec.config[0];

    LUID key{};
    static_assert(sizeof(key)==sizeof(spec.luid));
    std::memcpy(&key,spec.luid,sizeof(key));
    ComPtr<IDXGIFactory4> factory;
    require(CreateDXGIFactory2(0,IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter1> adapter;
    require(factory->EnumAdapterByLuid(key,IID_PPV_ARGS(&adapter)));
    require(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device)));
    const auto actual=device->GetAdapterLuid();
    if(std::memcmp(&actual,&key,sizeof(key))||device->GetNodeCount()!=1||node!=1)
        throw DXGI_ERROR_UNSUPPORTED;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{DXGI_FORMAT_R8G8B8A8_UNORM};
    require(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT,&support,sizeof(support)));
    constexpr auto needed=D3D12_FORMAT_SUPPORT1_TEXTURE2D|D3D12_FORMAT_SUPPORT1_SHADER_LOAD|
        D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW|D3D12_FORMAT_SUPPORT1_RENDER_TARGET;
    if((support.Support1&needed)!=needed||!(support.Support2&D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE))
        throw DXGI_ERROR_UNSUPPORTED;

    const D3D12_COMMAND_QUEUE_DESC desc{D3D12_COMMAND_LIST_TYPE_COMPUTE,0,D3D12_COMMAND_QUEUE_FLAG_NONE,node};
    require(device->CreateCommandQueue(&desc,IID_PPV_ARGS(&queue)));
    for(auto* fence:{&ready,&returned}){
        require(device->CreateFence(0,D3D12_FENCE_FLAG_SHARED,IID_PPV_ARGS(&fence->object)));
        require(device->CreateSharedHandle(fence->object.Get(),nullptr,GENERIC_ALL,nullptr,&fence->handle.value));
    }
    configure(spec);
    allocate(spec,out);
    out.ready=ready.handle.value;out.returned=returned.handle.value;
    out.deviceId=deviceId;out.generation=generation;out.nodeMask=node;
    std::memcpy(out.luid,&actual,sizeof(actual));
    out.count=slots*resources;
}

void Graphics::configure(const StudioSubmitCreate& spec){
    for(uint32_t eye=0;eye<count;++eye){
        auto& v=views[eye];
        v.id=spec.views[eye].id;
        const auto* metadata=spec.views[eye].ports;
        v.width=metadata[0].extent.width;v.height=metadata[0].extent.height;
        for(uint32_t p=0;p<ports;++p){
            uint32_t index=spec.portResources[eye*ports+p];
            v.resource[p]=index;
            v.offset[p]=p%2?metadata[p].offset:metadata[p].range.baseArrayLayer;
            states[index]=p>=2?D3D12_RESOURCE_STATE_UNORDERED_ACCESS:D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        }
    }
    const D3D12_DESCRIPTOR_RANGE ranges[]{
        {D3D12_DESCRIPTOR_RANGE_TYPE_SRV,2,0,0,0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_UAV,3,0,0,2}};
    D3D12_ROOT_PARAMETER root[2]{};
    root[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;root[0].Constants={0,0,3};
    root[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;root[1].DescriptorTable={2,ranges};
    const D3D12_ROOT_SIGNATURE_DESC layout{2,root,0,nullptr,D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> serialized,errors;
    require(D3D12SerializeRootSignature(&layout,D3D_ROOT_SIGNATURE_VERSION_1,&serialized,&errors));
    require(device->CreateRootSignature(node,serialized->GetBufferPointer(),serialized->GetBufferSize(),
                                         IID_PPV_ARGS(&signature)));
    D3D12_COMPUTE_PIPELINE_STATE_DESC shader{};
    shader.NodeMask=node;shader.pRootSignature=signature.Get();
    shader.CS={prismCode,prismCode_sizeInBytes};
    require(device->CreateComputePipelineState(&shader,IID_PPV_ARGS(&pipeline)));
    const D3D12_DESCRIPTOR_HEAP_DESC heapInfo{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
        descriptors*slots*count,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,node};
    require(device->CreateDescriptorHeap(&heapInfo,IID_PPV_ARGS(&heap)));
}

void Graphics::allocate(const StudioSubmitCreate& spec,StudioSubmitImports& out){
    const auto local=[&](ComPtr<ID3D12Resource>& resource,const D3D12_RESOURCE_DESC& desc,
                         D3D12_RESOURCE_STATES initial,bool shared,bool cpu=false){
        D3D12_HEAP_PROPERTIES properties{};
        properties.Type=cpu?D3D12_HEAP_TYPE_READBACK:D3D12_HEAP_TYPE_DEFAULT;
        properties.CreationNodeMask=node;properties.VisibleNodeMask=node;
        const auto bytes=device->GetResourceAllocationInfo(node,1,&desc).SizeInBytes;
        if(!bytes||bytes==UINT64_MAX)throw DXGI_ERROR_UNSUPPORTED;
        require(device->CreateCommittedResource(&properties,shared?D3D12_HEAP_FLAG_SHARED:D3D12_HEAP_FLAG_NONE,
            &desc,initial,nullptr,IID_PPV_ARGS(&resource)));
        (shared?out.sharedBytes:out.privateBytes)+=bytes;
    };
    out.sharedBytes=out.privateBytes=0;
    // Default buffers begin in COMMON and promote on first UAV access.
    // The explicit UAV barrier between submissions orders the stateful sums.
    local(history,buffer(count*sizeof(uint32_t),D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
          D3D12_RESOURCE_STATE_COMMON,false);
    char requested[2]{};
    if(GetEnvironmentVariableA("STUDIO_D3D12_TIMESTAMPS",requested,sizeof(requested))==1&&requested[0]=='1'){
        require(queue->GetTimestampFrequency(&frequency));
        D3D12_QUERY_HEAP_DESC query{D3D12_QUERY_HEAP_TYPE_TIMESTAMP,2*slots,node};
        require(device->CreateQueryHeap(&query,IID_PPV_ARGS(&timestamps)));
        local(readback,buffer(2*slots*sizeof(uint64_t),D3D12_RESOURCE_FLAG_NONE),
              D3D12_RESOURCE_STATE_COPY_DEST,false,true);
        void* mapped=nullptr;
        require(readback->Map(0,nullptr,&mapped));
        result=static_cast<const uint64_t*>(mapped);
    }
    for(uint32_t slot=0;slot<slots;++slot){
        auto& frame=frames[slot];
        require(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE,IID_PPV_ARGS(&frame.allocator)));
        require(device->CreateCommandList(node,D3D12_COMMAND_LIST_TYPE_COMPUTE,frame.allocator.Get(),
                                          pipeline.Get(),IID_PPV_ARGS(&frame.commands)));
        require(frame.commands->Close());
        for(uint32_t i=0;i<resources;++i){
            auto& resource=frame.resources[i];
            local(resource.object,shape(spec.resources[i]),D3D12_RESOURCE_STATE_COMMON,true);
            require(device->CreateSharedHandle(resource.object.Get(),nullptr,GENERIC_ALL,nullptr,&resource.handle.value));
            auto& b=frame.enter[i];
            b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition={resource.object.Get(),D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                          D3D12_RESOURCE_STATE_COMMON,states[i]};
            auto& back=frame.leave[i];
            back=b;
            std::swap(back.Transition.StateBefore,back.Transition.StateAfter);
        }
        auto& order=frame.enter[resources];
        order.Type=D3D12_RESOURCE_BARRIER_TYPE_UAV;
        order.UAV.pResource=history.Get();
        bind(frame,slot);
    }
    // Do not expose partially created arrays when preparation fails.
    for(uint32_t s=0;s<slots;++s)for(uint32_t i=0;i<resources;++i)
        out.resources[s*resources+i]=frames[s].resources[i].handle.value;
}

void Graphics::bind(Frame& frame,uint32_t slot){
    const auto stride=device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for(uint32_t eye=0;eye<count;++eye){
        const auto& v=views[eye];
        const auto start=(slot*count+eye)*descriptors*stride;
        auto cpu=heap->GetCPUDescriptorHandleForHeapStart();cpu.ptr+=start;
        frame.table[eye]=heap->GetGPUDescriptorHandleForHeapStart();frame.table[eye].ptr+=start;

        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Format=DXGI_FORMAT_R8G8B8A8_UNORM;srv.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        srv.Texture2DArray={0,1,UINT(v.offset[0]),1,0,0};
        device->CreateShaderResourceView(frame.resources[v.resource[0]].object.Get(),&srv,cpu);
        cpu.ptr+=stride;
        srv.Format=DXGI_FORMAT_UNKNOWN;srv.ViewDimension=D3D12_SRV_DIMENSION_BUFFER;
        srv.Buffer={v.offset[1]/4,1,4,D3D12_BUFFER_SRV_FLAG_NONE};
        device->CreateShaderResourceView(frame.resources[v.resource[1]].object.Get(),&srv,cpu);
        cpu.ptr+=stride;

        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format=DXGI_FORMAT_R8G8B8A8_UNORM;uav.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
        uav.Texture2DArray={0,UINT(v.offset[2]),1,0};
        device->CreateUnorderedAccessView(frame.resources[v.resource[2]].object.Get(),nullptr,&uav,cpu);
        cpu.ptr+=stride;
        uav.Format=DXGI_FORMAT_UNKNOWN;uav.ViewDimension=D3D12_UAV_DIMENSION_BUFFER;
        uav.Buffer={v.offset[3]/4,4,4,0,D3D12_BUFFER_UAV_FLAG_NONE};
        device->CreateUnorderedAccessView(frame.resources[v.resource[3]].object.Get(),nullptr,&uav,cpu);
        cpu.ptr+=stride;
        uav.Buffer={eye,1,4,0,D3D12_BUFFER_UAV_FLAG_NONE};
        device->CreateUnorderedAccessView(history.Get(),nullptr,&uav,cpu);
    }
}

void Graphics::releaseHandles()noexcept{
    ready.handle.reset();returned.handle.reset();
    for(uint32_t s=0;s<slots;++s)for(uint32_t i=0;i<resources;++i)
        frames[s].resources[i].handle.reset();
    handles=false;
}

// Reuse all descriptors, views and transition batches until the allocation
// generation changes. A single list and a single wait cover the whole batch.
HRESULT Graphics::record(const StudioSubmitRequest& request,StudioRenderCommands& cost)noexcept{
    auto& frame=frames[request.slot];
    auto status=frame.allocator->Reset();
    if(FAILED(status))return status;
    const auto list=frame.commands.Get();
    status=list->Reset(frame.allocator.Get(),pipeline.Get());
    if(FAILED(status))return status;
    const auto first=2*request.slot;
    if(timestamps)list->EndQuery(timestamps.Get(),D3D12_QUERY_TYPE_TIMESTAMP,first);
    // The host release is ordered after the old adapter's return. Only
    // the first real submission after regrouping needs a GPU seed copy.
    uint32_t seeded=0;
    if(!lastReturn)for(uint32_t i=0;i<count;++i){
        auto& v=views[i];
        if(!v.seed||request.views[i].reset)continue;
        list->CopyBufferRegion(history.Get(),4ull*i,v.seed.Get(),4ull*v.seedIndex,4);
        ++seeded;
    }
    if(seeded){
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition={history.Get(),D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                            D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        list->ResourceBarrier(1,&barrier);
    }
    list->ResourceBarrier(resources+(lastReturn!=0),frame.enter);
    auto* descriptorsHeap=heap.Get();
    list->SetDescriptorHeaps(1,&descriptorsHeap);
    list->SetComputeRootSignature(signature.Get());
    for(uint32_t i=0;i<count;++i){
        const auto& eye=views[i];const auto& sample=request.views[i];
        const uint32_t effect[]{strength,UINT(sample.sample),sample.reset};
        list->SetComputeRoot32BitConstants(0,3,effect,0);
        list->SetComputeRootDescriptorTable(1,frame.table[i]);
        list->Dispatch((eye.width+7)/8,(eye.height+7)/8,1);
    }
    list->ResourceBarrier(resources,frame.leave);
    if(timestamps){
        list->EndQuery(timestamps.Get(),D3D12_QUERY_TYPE_TIMESTAMP,first+1);
        list->ResolveQueryData(timestamps.Get(),D3D12_QUERY_TYPE_TIMESTAMP,first,2,
                               readback.Get(),first*sizeof(uint64_t));
    }
    cost={count,resources*2+(lastReturn!=0)+(seeded!=0),seeded*4ull};
    return list->Close();
}
}
