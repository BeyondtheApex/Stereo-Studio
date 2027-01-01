#include "Compute.hpp"
#include "Launch.hpp"
#include "gpu/Device.hpp"
#include "bridge/compute/Execution.hpp"
#include <array>
#include <fstream>
#include <iostream>
#include <set>

namespace studio {
namespace {
struct Sample {
    uint32_t frame{};
    Clock::time_point submitted{};
    double waitMs{},prepareMs{},recordMs{},submitMs{};
    gpu::Stats graph{};
    gpu::ResourceStats memory{};
};
struct ComputeSlot {
    VkDevice device{};
    VkCommandPool pool{};
    VkCommandBuffer cmd{};
    gpu::TimelinePoint point{};
    VkQueryPool queries{};
    Sample sample;
    bool pending{};
    ComputeSlot()=default;
    ComputeSlot(const ComputeSlot&)=delete;
    void init(Device& gpu,bool profile){
        device=gpu.dev;
        VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        poolInfo.queueFamilyIndex=gpu.family;
        poolInfo.flags=VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        STUDIO_VK(vkCreateCommandPool(device,&poolInfo,nullptr,&pool));
        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool=pool;alloc.commandBufferCount=1;
        STUDIO_VK(vkAllocateCommandBuffers(device,&alloc,&cmd));
        if(profile){
            ensure(gpu.timestampBits!=0,"The compute queue does not support timestamp queries");
            VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            info.queryCount=2;info.queryType=VK_QUERY_TYPE_TIMESTAMP;
            STUDIO_VK(vkCreateQueryPool(device,&info,nullptr,&queries));
        }
    }
    void record(gpu::Graph& graph){
        STUDIO_VK(vkResetCommandPool(device,pool,0));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        STUDIO_VK(vkBeginCommandBuffer(cmd,&begin));
        if(queries){
            vkCmdResetQueryPool(cmd,queries,0,2);
            vkCmdWriteTimestamp2(cmd,VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,queries,0);
        }
        graph.record(cmd);
        if(queries)vkCmdWriteTimestamp2(cmd,VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,queries,1);
        STUDIO_VK(vkEndCommandBuffer(cmd));
    }
    void submit(Device& gpu,gpu::compute::Execution& execution,gpu::Graph& graph,uint32_t slot,uint64_t started){
        sample.submitted=Clock::now();
        STUDIO_VK(gpu.submit({.source="compute",.command=cmd,.graph=&graph,.recordStart=started,
                              .version=sample.frame,.slot=slot},point));
        pending=true;
        execution.submitted(point);
        sample.submitMs=millis(sample.submitted);
    }
    double elapsed(const Device& gpu)const {
        std::array<uint64_t,2> ticks{};
        STUDIO_VK(vkGetQueryPoolResults(device,queries,0,2,sizeof(ticks),ticks.data(),
                                      sizeof(uint64_t),VK_QUERY_RESULT_64_BIT));
        gpu.traceTicks(point,ticks[0],ticks[1]);
        const auto mask=UINT64_MAX>>(64-gpu.timestampBits);
        return double((ticks[1]-ticks[0])&mask)*gpu.props.limits.timestampPeriod*1.e-6;
    }
    ~ComputeSlot(){
        if(!device)return;
        if(queries)vkDestroyQueryPool(device,queries,nullptr);
        if(pool)vkDestroyCommandPool(device,pool,nullptr);
    }
};
// Keep the pipelines, descriptors, pool, inputs and all command slots in a
// single owner. An exception cannot release a slot still referenced by GPU.
struct ComputeWork final:gpu::DeferredOwner<ComputeWork>{
    std::array<ComputeSlot,Frames> slots;
    gpu::Graph graph;
    gpu::compute::Execution execution;
    ComputeWork(Device& d,const gpu::compute::Asset& package,uint32_t count):
        DeferredOwner(d.dev),graph(d.graphQueue()),execution(d,package,count){}
};
struct ActiveCompute {
    Device& gpu;
    std::unique_ptr<ComputeWork> work;
    ~ActiveCompute(){
        for(auto& slot:work->slots)if(slot.pending){
            const auto result=gpu.finish(slot.point);
            if(!gpu::terminal(result)){
                gpu::retain(gpu.failedSubmissions,work,result);
                return;
            }
        }
    }
};
void checkResults(const fs::path& folder,const wire::ComputePlan& plan){
    if(folder.empty())return;
    ensure(plan.readbacks&&!plan.readbacks->empty(),"--readback requires a named compute export");
    std::set<std::string> names;
    for(const auto& request:*plan.readbacks){
        auto lower=request.name;
        for(char& c:lower)if(c>='A'&&c<='Z')c=char(c-'A'+'a');
        ensure(names.insert(lower).second,"Readback filenames differ only in case");
        ensure(lower!="con"&&lower!="aux"&&lower!="prn"&&lower!="nul"&&
               !(lower.size()==4&&(lower.starts_with("lpt")||lower.starts_with("com"))&&
                 lower[3]>='0'&&lower[3]<='9'),"Reserved readback filename");
    }
}
}
int runCompute(Device& gpu,const Options& options,wire::ComputePlan spec){
    ensure(options.frames,"Offscreen compute needs a positive frame count");
    const auto load=Clock::now();
    const gpu::compute::Asset package(std::move(spec),options.ir);
    const auto& plan=package.plan();
    ensure(!plan.draws||plan.draws->empty(),"Surface draws require a scene program");
    ensure(!plan.palette,"Skin palettes require a scene program");
    checkResults(options.readback,plan);
    const auto count=std::min(Frames,options.frames);
    ActiveCompute active{gpu,std::make_unique<ComputeWork>(gpu,package,count)};
    auto& slots=active.work->slots;
    auto& graph=active.work->graph;
    auto& execution=active.work->execution;
    for(uint32_t i=0;i<count;++i)slots[i].init(gpu,options.profile);
    const double loadMs=millis(load);
    std::ofstream metrics;
    if(!options.metrics.empty()){
        fs::create_directories(options.metrics.parent_path());
        metrics.open(options.metrics);
        ensure(metrics.is_open(),"Cannot open compute metrics");
        metrics<<"frame,wait_ms,prepare_ms,record_ms,submit_ms,observed_completion_ms,gpu_ms,tasks,batches,"
                 "barriers,cache_hits,compilations,allocations,peak_bytes,upload_bytes,copy_bytes,fill_bytes,readback_bytes,"
                 "image_views,view_hits,blit_pixels,resolve_pixels\n";
    }
    double waits{},gpuMs{};
    uint64_t barriers{},tasks{};
    auto retire=[&](uint32_t slot){
        auto& f=slots[slot];
        if(!f.pending)return 0.;
        const auto t=Clock::now();
        STUDIO_VK(gpu.wait(f.point,UINT64_MAX));
        ensure(execution.retire(slot),"Submitted compute slot did not retire");
        f.pending=false;
        const auto now=Clock::now();
        const double wait=millis(t,now);
        waits+=wait;
        const auto& s=f.sample;
        const auto& g=s.graph;
        const auto& a=s.memory;
        const auto gpuTime=f.queries?f.elapsed(gpu):0.;
        gpuMs+=gpuTime;
        tasks+=g.tasks;
        barriers+=g.bufferBarriers+g.imageBarriers;
        if(metrics.is_open()&&s.frame>=options.warmup){
            metrics<<s.frame<<','<<s.waitMs<<','<<s.prepareMs<<','<<s.recordMs<<','<<s.submitMs
                   <<','<<millis(s.submitted,now)<<',';
            if(f.queries)metrics<<gpuTime;
            metrics<<','<<g.tasks<<','<<g.batches<<','<<(g.bufferBarriers+g.imageBarriers)
                   <<','<<g.cacheHits<<','<<g.compilations<<','<<a.allocations<<','<<a.peakBytes
                   <<','<<a.uploadBytes<<','<<a.copiedBytes<<','<<a.filledBytes<<','<<a.readbackBytes
                   <<','<<a.views<<','<<a.viewHits<<','<<a.blitPixels<<','<<a.resolvePixels<<'\n';
        }
        return wait;
    };
    const auto started=Clock::now();
    for(uint32_t frame=0;frame<options.frames;++frame){
        const auto slot=frame%count;
        auto& current=slots[slot];
        const auto waitMs=retire(slot);
        auto& sample=current.sample;
        sample.frame=frame;
        sample.waitMs=waitMs;
        const auto t=Clock::now();
        graph.reset();
        execution.add(graph,slot,frame+1==options.frames&&!options.readback.empty());
        try{
            // A valid zero-size grid has no writes. A timestamp boundary
            // keeps an otherwise empty submission legal without a dummy access.
            if(graph.tasks().empty())graph.cut("Empty compute grid",[](VkCommandBuffer){});
            graph.compile();
            const auto recording=Clock::now();
            sample.prepareMs=millis(t,recording);
            const auto startedRecording=gpu.recordStart();
            current.record(graph);
            sample.recordMs=millis(recording);
            sample.graph=graph.stats();
            current.submit(gpu,execution,graph,slot,startedRecording);
            sample.memory=execution.stats();
        }catch(...){
            if(!current.pending)execution.cancel();
            throw;
        }
    }
    for(uint32_t i=options.frames-count;i<options.frames;++i)retire(i%count);
    const auto wall=millis(started);
    if(metrics.is_open()){
        metrics.close();
        ensure(bool(metrics),"Cannot write compute metrics");
    }
    if(!options.readback.empty()){
        fs::create_directories(options.readback);
        for(uint32_t i=0;i<plan.readbacks->size();++i){
            const auto& name=(*plan.readbacks)[i].name;
            const auto data=execution.result((options.frames-1)%count,i);
            std::ofstream out(options.readback/(name+".bin"),std::ios::binary);
            out.write(reinterpret_cast<const char*>(data.data()),std::streamsize(data.size()));
            out.close();
            ensure(bool(out),"Cannot write readback "+name);
        }
    }
    const auto& memory=execution.stats();
    const auto& stats=graph.stats();
    std::cout<<"compute frames="<<options.frames<<" slots="<<count<<" submissions="<<options.frames
             <<" tasks="<<tasks<<" barriers="<<barriers<<" compilations="<<stats.compilations
             <<" cache_hits="<<stats.cacheHits<<" load_ms="<<loadMs<<" wall_ms="<<wall<<" wait_ms="<<waits
             <<" allocations="<<memory.allocations<<" reuses="<<memory.reuses<<" peak_bytes="<<memory.peakBytes
             <<" upload_bytes="<<memory.uploadBytes<<" copy_bytes="<<memory.copiedBytes
             <<" fill_bytes="<<memory.filledBytes<<" readback_bytes="<<memory.readbackBytes
             <<" image_views="<<memory.views<<" view_hits="<<memory.viewHits
             <<" blit_pixels="<<memory.blitPixels<<" resolve_pixels="<<memory.resolvePixels;
    if(options.profile)std::cout<<" gpu_ms="<<gpuMs;
    std::cout<<'\n';
    return 0;
}
}
