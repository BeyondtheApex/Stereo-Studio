#include "Display.hpp"
#include <Windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <dxgi1_4.h>
#include <psapi.h>
#include <wrl/client.h>
#include <fstream>
#include <map>

namespace stream {
using Microsoft::WRL::ComPtr;
using Path=std::filesystem::path;
struct Audit {
    Resources heap;
    ComPtr<IDXGIAdapter3> adapter;
    LUID luid{};
    uint32_t segments{};
    std::ofstream csv;

    Audit(Device& d,const Path& file):heap(d,1),csv(file){
        VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&id};
        vkGetPhysicalDeviceProperties2(d.gpu,&info);
        static_assert(sizeof(luid)==VK_LUID_SIZE);
        ensure(id.deviceLUIDValid&&id.deviceNodeMask==1,"Expected a single physical adapter LUID");
        std::memcpy(&luid,id.deviceLUID,sizeof(luid));
        ComPtr<IDXGIFactory4> factory;
        ensure(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))&&
               SUCCEEDED(factory->EnumAdapterByLuid(luid,IID_PPV_ARGS(&adapter))),"Could not identify the Vulkan adapter");
        D3DKMT_QUERYSTATISTICS query{};
        query.Type=D3DKMT_QUERYSTATISTICS_ADAPTER;
        query.AdapterLuid=luid;
        ensure(D3DKMTQueryStatistics(&query)==0,"Missing WDDM adapter statistics");
        segments=query.QueryResult.AdapterInformation.NbSegments;
        ensure(segments&&segments<=128,"Unexpected WDDM segment count");
        csv<<"generation,point,allocations,allocation_bytes,blocks,block_bytes,local_usage,local_budget,"
              "nonlocal_usage,nonlocal_budget,adapter_resident,adapter_committed,process_ws,process_private\n";
        std::cout<<"LUID "<<luid.HighPart<<':'<<luid.LowPart<<" segments="<<segments<<'\n';
    }
    AllocatorStats record(uint32_t generation,std::string_view point){
        auto stats=heap.allocatorStats();
        DXGI_QUERY_VIDEO_MEMORY_INFO local{},other{};
        ensure(SUCCEEDED(adapter->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&local))&&
               SUCCEEDED(adapter->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL,&other)),
               "Missing per-process WDDM budget information");
        // Segment residency is adapter-wide. In particular it includes
        // other processes, caches and shared allocations on the adapter.
        uint64_t resident{},committed{};
        for(uint32_t i=0;i<segments;++i){
            D3DKMT_QUERYSTATISTICS q{};
            q.Type=D3DKMT_QUERYSTATISTICS_SEGMENT;
            q.AdapterLuid=luid;
            q.QuerySegment.SegmentId=i;
            ensure(D3DKMTQueryStatistics(&q)==0,"Incomplete memory segment enumeration");
            resident+=q.QueryResult.SegmentInformation.BytesResident;
            committed+=q.QueryResult.SegmentInformation.BytesCommitted;
        }
        PROCESS_MEMORY_COUNTERS_EX host{};
        ensure(GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&host),
                                    sizeof(host)),"Missing process memory counters");
        csv<<generation<<','<<point<<','<<stats.allocations<<','<<stats.allocationBytes<<','<<stats.blocks
           <<','<<stats.blockBytes<<','<<local.CurrentUsage<<','<<local.Budget<<','<<other.CurrentUsage
           <<','<<other.Budget<<','<<resident<<','<<committed<<','<<host.WorkingSetSize<<','<<host.PrivateUsage<<'\n';
        ensure(csv.good(),"Cannot record memory observations");
        return stats;
    }
};

void observe(Device& d,const Plan& base,const Plan& large,bool sparse,Audit& audit){
    const auto baseline=audit.record(0,"empty");
    PipelineCache cache(d);
    std::unique_ptr<Display> active;
    std::map<uint32_t,AllocatorStats> stable;
    constexpr uint32_t frames=64,generations=6;
    uint64_t uploads{};
    for(uint32_t epoch=1;epoch<=generations;++epoch){
        const auto& plan=epoch%2?base:large;
        auto next=std::make_unique<Display>(d,cache,d.graphQueue(),plan,false,"update");
        ensure(epoch==1||!next->renderer.costs().pipelineBuilds,"Reload rebuilt compatible pipelines");
        auto initial=next->prepare(0,sparse);
        if(active){
            auto last=active->prepare(frames,sparse);
            std::weak_ptr<const void> oldPage=last[0].lease;
            gpu::test::QueueGate gate(d);
            gate.hold();
            active->render(frames,std::move(last),true);
            next->render(0,std::move(initial),true);
            gate.afterSubmit();
            ensure(!active->renderer.ready(active->receipts[frames%slots])&&
                   !next->renderer.ready(next->receipts[0]),"The GPU gate did not retain both generations");
            audit.record(epoch,"overlap");
            gate.release();
            next->retire(0,true);
            active->retire(frames,true);
            active.reset();
            ensure(oldPage.expired(),"Retired generation still owns its texture");
            uploads+=sparse?1:pages;
        }else{
            next->render(0,std::move(initial),true);
            next->retire(0,true);
        }
        active=std::move(next);
        audit.record(epoch,"installed");
        for(uint32_t i=1;i<frames;++i){
            if(i>=slots)active->retire(i-slots+1,false);
            active->render(i,active->prepare(i,sparse),i==frames-1);
            if(i%pages==pages-1)audit.record(epoch,"pass"+std::to_string((i+1)/pages));
        }
        active->retire(frames-2,false);
        active->retire(frames-1,true);
        ensure(active->palette.images==(sparse?pages+frames-1:frames*pages),"Page schedule changed");
        uploads+=active->palette.images;
        const auto now=audit.record(epoch,"ready");
        auto [pos,unused]=stable.emplace(epoch%2,now);
        ensure(now.allocations==pos->second.allocations&&now.allocationBytes==pos->second.allocationBytes,
               "Retained allocations across identical generations");
    }
    active.reset();
    cache.clear();
    const auto end=audit.record(generations,"released");
    ensure(end.allocations==baseline.allocations&&end.allocationBytes==baseline.allocationBytes,
           "Live GPU resources after retiring both generations");
    std::cout<<"generations="<<generations<<" transactions="<<generations-1
             <<" frames="<<generations*frames+generations-1<<" pages="<<uploads<<'\n';
}
}
int main(int argc,char** argv)try{
    using namespace stream;
    ensure(argc==6,"Expected small, large, sparse|full, verify|memory, csv");
    const bool sparse=std::string_view(argv[3])=="sparse";
    ensure(sparse||std::string_view(argv[3])=="full","Unknown page policy");
    const bool verify=std::string_view(argv[4])=="verify";
    ensure(verify||std::string_view(argv[4])=="memory","Unknown diagnostic");
    const auto base=Plan::load(argv[1]),large=Plan::load(argv[2]);
    DeviceBootstrap boot;
    boot.rayTracing=boot.sampledImageIndexing=true;
    Device d;
    d.init(boot,verify,UINT32_MAX,14,true);
    auto q=d.graphQueue();
    const bool supported=d.sampledImageIndexing&&q.rayQuery&&q.rayTracingPipeline;
    if(supported){
        Audit audit(d,argv[5]);
        observe(d,base,large,sparse,audit);
    }
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Unexpected validation diagnostics");
    return supported?0:77;
}catch(const std::exception& e){
    std::cerr<<"Residency: "<<e.what()<<'\n';
    return 1;
}
