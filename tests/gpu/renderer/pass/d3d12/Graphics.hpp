#pragma once
#include "SubmitPass.h"
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <array>
#include <string>

namespace prism {
using Microsoft::WRL::ComPtr;
constexpr uint32_t maxSlots=3,maxViews=2,ports=4,descriptors=5,maxResources=ports*maxViews;

struct Handle {
    HANDLE value{};
    Handle()=default;
    Handle(const Handle&)=delete;
    Handle& operator=(const Handle&)=delete;
    ~Handle(){reset();}
    void reset()noexcept{if(value){CloseHandle(value);value=nullptr;}}
};
struct Fence {
    ComPtr<ID3D12Fence> object;
    Handle handle;
};
struct Shared {
    ComPtr<ID3D12Resource> object;
    Handle handle;
};
struct Frame {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    Shared resources[maxResources];
    D3D12_RESOURCE_BARRIER enter[maxResources+1]{},leave[maxResources]{};
    D3D12_GPU_DESCRIPTOR_HANDLE table[maxViews]{};
    // Keep source buffers alive through the copy, even after the old
    // module and all handles belonging to its frame slots have retired.
    ComPtr<ID3D12Resource> seed[maxViews];
    uint64_t last{};
};
struct View {
    std::string id;
    uint32_t resource[ports]{},width{},height{};
    uint64_t offset[ports]{},sample{},pending{};
    ComPtr<ID3D12Resource> seed;
    uint32_t seedIndex{};
};
struct Graphics {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12RootSignature> signature;
    ComPtr<ID3D12PipelineState> pipeline;
    ComPtr<ID3D12DescriptorHeap> heap;
    ComPtr<ID3D12Resource> history;
    ComPtr<ID3D12QueryHeap> timestamps;
    ComPtr<ID3D12Resource> readback;
    const uint64_t* result{};
    Fence ready,returned;
    Frame frames[maxSlots];
    View views[maxViews];
    D3D12_RESOURCE_STATES states[maxResources]{};
    uint64_t deviceId{},generation{},lastReady{},lastReturn{},frequency{};
    uint32_t node{},count{},slots{},resources{},strength{};
    bool handles{true};

    ~Graphics();
    void initialize(const StudioSubmitCreate&,StudioSubmitImports&);
    void releaseHandles()noexcept;
    HRESULT record(const StudioSubmitRequest&,StudioRenderCommands&)noexcept;
private:
    void configure(const StudioSubmitCreate&);
    void allocate(const StudioSubmitCreate&,StudioSubmitImports&);
    void bind(Frame&,uint32_t);
};
}
