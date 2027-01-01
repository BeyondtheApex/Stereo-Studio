// Single-process diagnostic. Use only the SDK's public delay-load observer.
// Never drop a reference owned by the SDK. Measure this executable's own
// threads, handles and memory separately from all performance runs.
#include "physics/SimulationStream.hpp"
#include "Device.hpp"
#include <common/windows/PxWindowsDelayLoadHook.h>
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <stdexcept>
#include <optional>
#include <chrono>
#include <thread>
#include <string_view>

namespace {
using namespace studio;
void require(bool value,const char* text){if(!value)throw std::runtime_error(text);}
struct Observer final : physx::PxDelayLoadHook {
    mutable std::atomic_uint32_t foundation{},common{};
    const char* getPhysXFoundationDllName()const override{
        ++foundation;
        return "PhysXFoundation_64.dll";
    }
    const char* getPhysXCommonDllName()const override{
        ++common;
        return "PhysXCommon_64.dll";
    }
};

struct Hook {
    using Set=void(*)(const physx::PxDelayLoadHook*);
    const char* library;
    const char* symbol;
    HMODULE module{};
    Set setter{};
    void install(const Observer& counter){
        module=LoadLibraryExA(library,nullptr,LOAD_LIBRARY_SEARCH_APPLICATION_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        require(module!=nullptr,"Missing diagnostic SDK library");
        setter=std::bit_cast<Set>(GetProcAddress(module,symbol));
        require(setter!=nullptr,"Missing PhysX diagnostic observer");
        setter(&counter);
    }
    ~Hook(){
        if(setter)setter(nullptr);
        if(module)FreeLibrary(module);
    }
};

bool tracing=false;
void traceThread(DWORD id,int32_t iteration){
    if(!tracing)return;
    const auto thread=OpenThread(THREAD_QUERY_LIMITED_INFORMATION,FALSE,id);
    if(!thread)return;
    ULONG64 cycles{};
    wchar_t* description=nullptr;
    GetThreadDescription(thread,&description);
    QueryThreadCycleTime(thread,&cycles);
    std::printf("thread cycle=%d id=%lu cycles=%llu description=%ls\n",
                iteration,id,cycles,description?description:L"");
    if(description)LocalFree(description);
    CloseHandle(thread);
}

struct Sample {
    uint64_t bytes{},allocated{};
    uint32_t handles{},threads{},requests{},resident{};
};
constexpr bool retained(const Sample& warm,const Sample& last){
    return last.handles>warm.handles||last.threads>warm.threads;
}
static_assert(retained({.handles=1,.threads=1},{.handles=1,.threads=2}));
static_assert(retained({.handles=1,.threads=1},{.handles=2,.threads=1}));
static_assert(!retained({.handles=1,.threads=1},{.handles=1,.threads=1}));

Sample sample(const Observer& observer,int32_t iteration,const PhysicsMetrics& metrics={}){
    Sample info;
    PROCESS_MEMORY_COUNTERS_EX memory{};
    const auto current=GetCurrentProcess();
    DWORD handles{};
    require(GetProcessHandleCount(current,&handles)!=0&&
            GetProcessMemoryInfo(current,reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),sizeof(memory))!=0,
            "Process memory or handle counters unavailable");
    info.bytes=memory.PrivateUsage;
    HEAP_SUMMARY heap{};
    heap.cb=sizeof(heap);
    require(HeapSummary(GetProcessHeap(),0,&heap)!=0,"Default heap counters unavailable");
    info.allocated=heap.cbAllocated;
    std::printf("process_heap sample=%d allocated=%zu committed=%zu reserved=%zu private=%llu\n",
                iteration,heap.cbAllocated,heap.cbCommitted,heap.cbReserved,info.bytes);
    info.handles=handles;
    auto list=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
    require(list!=INVALID_HANDLE_VALUE,"Thread counters unavailable");
    THREADENTRY32 item{};
    item.dwSize=sizeof(item);
    for(BOOL found=Thread32First(list,&item);found;found=Thread32Next(list,&item))
        if(item.th32OwnerProcessID==GetCurrentProcessId()){
            ++info.threads;
            traceThread(item.th32ThreadID,iteration);
        }
    CloseHandle(list);
    require(info.threads>0,"Incomplete thread counters");
    info.requests=observer.foundation+observer.common;
    for(auto name:{"PhysX_64.dll","PhysXCooking_64.dll","PhysXCommon_64.dll","PhysXFoundation_64.dll"})
        info.resident+=GetModuleHandleA(name)!=nullptr;
    std::printf("%d,%u,%u,%u,%u,%u,%llu,%llu,%llu\n",iteration,observer.foundation.load(),observer.common.load(),
                info.resident,info.threads,info.handles,info.bytes,metrics.sdkSubmissions,metrics.sdkPeakDeviceBytes);
    return info;
}

PhysicsMetrics cycle(PhysicsProvider& provider,const Observer& observer,const PhysicsDevice& device){
    // Hook installation owns one explicit diagnostic reference per DLL.
    // It is always released before the resident-module measurement.
    std::array<Hook,3> hooks{{
        {"PhysX_64.dll","PxSetPhysXDelayLoadHook"},
        {"PhysXCommon_64.dll","PxSetPhysXCommonDelayLoadHook"},
        {"PhysXCooking_64.dll","PxSetPhysXCookingDelayLoadHook"}
    }};
    for(auto& hook:hooks)hook.install(observer);
    PhysicsConfig cfg;
    const bool direct=device.device!=VK_NULL_HANDLE;
    cfg.backend=direct?PhysicsBackend::VulkanDirect:PhysicsBackend::Cpu;
    cfg.enableProfiling=direct;
    SimulationStream world(provider.acquire(device),device,cfg);
    for(uint64_t k=1;k<=12;++k){
        auto state=world.step({cfg.handStart});
        require(state.state.tick==k&&state.state.contacts.valid,"Missing physics work");
    }
    auto held=world.latest();
    require(held&&held->state.tick==12&&bool(held->state.gpu.buffer)==direct,"Unexpected publication");
    const auto result=world.solver().metrics();
    require(result.steps==12&&bool(result.sdkSubmissions)==direct&&!result.errors&&!result.warnings,
            "Missing Direct work or unexpected solver diagnostics");
    return result;
}
} // namespace

int main(int argc,char** argv)try{
    const bool extended=argc>=2&&std::string_view(argv[1])=="--device-only-long";
    const bool idle=extended||(argc>=2&&std::string_view(argv[1])=="--device-only");
    const bool direct=idle||(argc>=2&&std::string_view(argv[1])=="--direct");
    tracing=argc==3&&std::string_view(argv[2])=="--trace";
    require(argc==1||(direct&&(argc==2||tracing)),"Expected [--direct|--device-only|--device-only-long [--trace]]");
    std::optional<studio_test::TestDevice> device{std::in_place};
    if(direct)device->init(false);
    std::puts("cycle,foundation_requests,common_requests,resident_sdk,threads,handles,private_bytes,sdk_submits,sdk_peak_device_bytes");
    Observer observer;
    PhysicsProvider provider;
    // A device with no solver or SDK loaded can start two more workers
    // around 30 s after vkCreateDevice. Observe that entire interval before
    // measuring repeated registration, keeping all 64 solver cycles intact.
    const int controlSeconds=idle?8:36;
    if(direct)for(int i=-controlSeconds;i<0;++i){
        const auto control=sample(observer,i);
        require(!control.resident&&!GetModuleHandleW(L"studio_physx.dll"),
                "A Vulkan-only process activated the solver");
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    const auto empty=sample(observer,0);
    require(!empty.resident&&!GetModuleHandleW(L"studio_physx.dll"),"Solver loaded before first request");
    if(idle){
        const auto start=std::chrono::steady_clock::now();
        for(int i=1;i<=64;++i){
            std::this_thread::sleep_until(start+std::chrono::milliseconds((extended?1000:500)*i));
            const auto row=sample(observer,i);
            require(!row.resident&&!GetModuleHandleW(L"studio_physx.dll"),
                    "A Vulkan-only control acquired the solver");
        }
        device.reset();
        sample(observer,65);
        return 0;
    }
    Sample warm{},last{};
    uint64_t peak{},submits{},earlyBytes{},lateBytes{};
    // Some drivers start their asynchronous workers well after the first
    // scene. Preserve the whole cold sequence and a second complete sweep.
    const uint32_t warmAt=direct?40:8;
    uint32_t requests{};
    for(uint32_t i=1;i<=warmAt+24;++i){
        const auto metrics=cycle(provider,observer,device->borrowed);
        if(i==1){
            peak=metrics.sdkPeakDeviceBytes;
            submits=metrics.sdkSubmissions;
            require(bool(peak)==direct,"Missing Direct memory counters");
        }
        require(metrics.sdkPeakDeviceBytes==peak&&metrics.sdkSubmissions==submits,
                "Repeated admission changed solver work or SDK high water mark");
        require(!GetModuleHandleW(L"studio_physx.dll"),"The solver DLL survived its last owner");
        last=sample(observer,i,metrics);
        if(i==1)requests=last.requests;
        require(last.requests==requests,"A repeated registration reloaded SDK dependencies");
        if(i==warmAt)warm=last;
        // The driver can release compiler scratch pages between observations.
        // Compare high-water marks of equally sized windows after warm-up.
        if(i>warmAt&&i<=warmAt+8)earlyBytes=std::max(earlyBytes,last.bytes);
        if(i>warmAt+16)lateBytes=std::max(lateBytes,last.bytes);
    }
    device.reset();
    if(direct){
        const auto closed=sample(observer,warmAt+25);
        require(closed.handles<last.handles&&closed.threads<=last.threads,
                "Vulkan shutdown did not release its device handles");
    }
    require(last.resident==warm.resident,"Unbounded SDK module set");
    require(!retained(warm,last),"Solver retained threads or handles");
    // PrivateUsage includes outstanding driver scratch and cached heap pages.
    // Gate the actual live default heap independently without a byte allowance.
    require(last.allocated<=warm.allocated,"Live process heap grew after solver warm-up");
    std::printf("residency memory_early=%llu memory_late=%llu limit=%u\n",earlyBytes,lateBytes,1u<<20);
    require(lateBytes<=earlyBytes+(1u<<20),"Private memory high-water mark grew after warm-up");
    if(!direct)require(last.bytes<=warm.bytes+(1u<<20),"Unbounded private memory after warm-up");
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"%s\n",e.what());
    return 1;
}
