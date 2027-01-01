#include "Display.hpp"
#include <chrono>
#include <fstream>

namespace stream {
using Clock=std::chrono::steady_clock;
using Path=std::filesystem::path;
double ms(Clock::time_point a,Clock::time_point b){
    return std::chrono::duration<double,std::milli>(b-a).count();
}
struct Result {
    double total{},wait{},submit{};
    Cost gpu{};
};
void run(Device& d,Queue owner,const Plan& plan,std::string_view motion,std::string_view route,std::string_view kind,
         const Path& folder,uint32_t warm,uint32_t count){
    const bool verify=kind=="verify",ticks=kind=="ticks",sparse=route!="full";
    PipelineCache cache(d);
    Display display(d,cache,owner,plan,ticks,motion);
    std::vector<Result> results(warm+count);
    Costs steady{};
    auto allocations=[&]{
        auto n=display.geometry.pool.stats().allocations;
        for(auto& p:display.palette.table)n+=p->stream.costs().allocations;
        return n;
    };
    uint64_t before{};
    auto previous=Clock::now();
    for(uint32_t i=0;i<results.size();++i){
        if(i==warm){
            steady=display.renderer.costs();
            before=allocations();
            previous=Clock::now();
        }
        const auto begin=Clock::now();
        // An extra slot protects the previous publication still referenced
        // by the oldest outstanding frame.
        if(i>=slots-1)results[i-slots+1].gpu=display.retire(i-slots+1,verify);
        const auto ready=Clock::now();
        display.render(i,display.prepare(i,sparse),verify);
        if(verify)ensure(display.geometry.scenes[i%slots]->busy(),"Missing in-flight AS dependency");
        const auto end=Clock::now();
        results[i]={ms(previous,end),ms(begin,ready),ms(ready,end)};
        previous=end;
    }
    for(uint32_t i=warm+count-slots+1;i<warm+count;++i)results[i].gpu=display.retire(i,verify);

    const auto c=display.renderer.costs();
    auto& materials=display.palette;
    auto& geometry=display.geometry;
    const auto heap=geometry.pool.allocatorStats();
    uint64_t upload{},allocation{};
    for(auto& p:materials.table){
        upload+=p->stream.costs().uploadBytes;
        allocation+=p->stream.costs().peakBytes;
    }
    const auto n=results.size();
    ensure(c.traces==n&&c.submissions==n&&materials.copy.submissions==n&&
           geometry.builds+geometry.updates+geometry.hits==n,"Drifted stream workload");
    ensure(materials.images==(sparse?pages+n-1:n*pages)&&
           upload==materials.images*materials.table.front()->pixels.size()*4,"Wrong page uploads");
    ensure(c.resources.readbackBytes==display.inspected*4,"Unexpected host copies");
    if(warm>=slots*pages)ensure(c.pipelineBuilds==steady.pipelineBuilds&&allocations()==before&&
        c.resources.allocations==steady.resources.allocations&&c.resources.uploadBytes==steady.resources.uploadBytes,
        "Steady stream allocated extra resources");
    std::ofstream csv(folder/"samples.csv");
    csv<<"index,frame_ms,wait_ms,submit_ms,paint_ms,shape_ms,render_ms\n";
    csv.precision(10);
    for(uint32_t i=warm;i<results.size();++i){
        auto& m=results[i];
        csv<<i<<','<<m.total<<','<<m.wait<<','<<m.submit<<','<<m.gpu.paint<<','<<m.gpu.shape<<','<<m.gpu.display<<'\n';
    }
    ensure(csv.good(),"Failed to save timing records");
    std::cout<<"stage frames="<<n<<" width="<<display.width<<" height="<<display.height
             <<" indexed="<<plan.requiresSampledImageIndexing()<<" async="<<(owner.handle!=d.queue)
             <<" draws="<<c.draws<<" computes="<<c.dispatches<<" guard="<<c.guardDispatches<<" traces="<<c.traces
             <<" descriptors="<<c.descriptorWrites<<" pipelines="<<c.pipelineBuilds
             <<" steadyWrites="<<c.descriptorWrites-steady.descriptorWrites
             <<" steadyAllocations="<<(c.resources.allocations-steady.resources.allocations)+(allocations()-before)
             <<" submits="<<c.submissions+materials.copy.submissions+geometry.lane.submissions
             <<" builds="<<geometry.builds<<" updates="<<geometry.updates<<" reused="<<geometry.hits
             <<" pages="<<materials.images<<" uploaded="<<upload<<" palettePeak="<<allocation
             <<" geometryPeak="<<geometry.pool.stats().peakBytes<<" geometryUpload="<<geometry.pool.stats().uploadBytes
             <<" backing="<<geometry.storage<<" scratch="<<geometry.scratch
             <<" rendererPeak="<<c.resources.peakBytes<<" rendererUpload="<<c.resources.uploadBytes
             <<" allocated="<<heap.allocationBytes<<" blocks="<<heap.blockBytes
             <<" readback="<<c.resources.readbackBytes<<'\n';
}
}
int main(int argc,char** argv)try{
    using namespace stream;
    ensure(argc==8,"Expected plan, motion, route, mode, folder, warmup, frames");
    const auto plan=Plan::load(argv[1]);
    std::string_view motion=argv[2],route=argv[3],mode=argv[4];
    const auto warm=std::stoul(argv[6]),count=std::stoul(argv[7]);
    ensure(warm>=3&&warm<=65535&&count&&count<=65535,"Bad sample size");
    ensure(motion=="keep"||motion=="static"||motion=="moving"||motion=="update","Unknown geometry");
    ensure(route=="sparse"||route=="full"||route=="peer"||route=="v13","Unknown upload route");
    ensure(mode=="verify"||mode=="api"||mode=="ticks"||mode=="time"||mode=="resize"||
           mode=="noRays"||mode=="noIndex"||mode=="queryOnly"||mode=="traceOnly","Unknown experiment");
    const bool negative=mode=="noRays"||mode=="noIndex"||mode=="queryOnly"||mode=="traceOnly";
    const auto labels=plan.rayRequirements();
    ensure(labels.query&&labels.trace&&!labels.indirect,"Incomplete joint program");
    DeviceBootstrap boot;
    if(route=="peer")boot.computeQueue=DeviceBootstrap::ComputeQueue::SameFamily;
    boot.rayTracing=mode!="noRays"&&mode!="queryOnly";
    boot.sampledImageIndexing=plan.requiresSampledImageIndexing()&&mode!="noIndex";
    Device d;
    d.init(boot,mode=="verify"||mode=="resize"||negative,UINT32_MAX,route=="v13"?13:14,
           mode!="noRays"&&mode!="traceOnly");
    const auto q=d.graphQueue(),owner=route=="peer"?d.computeQueue():q;
    const bool supported=q.rayTracingPipeline&&q.rayQuery&&owner.handle&&owner.accelerationStructure&&
                         (!plan.requiresSampledImageIndexing()||d.sampledImageIndexing)&&
                         (mode!="ticks"||d.timestampBits==64);
    if(negative){
        ensure(!supported,"Disabled features were retained");
        rejects([&]{Executor invalid(d,plan,1);});
        std::cout<<"rejected "<<mode<<" query="<<q.rayQuery<<" trace="<<q.rayTracingPipeline
                 <<" table="<<d.sampledImageIndexing<<'\n';
    }else if(supported){
        if(mode=="resize"){
            textureChecks(d,plan);
            changeSize(d,owner,plan,Plan::load(argv[5]));
            auto mipChain=plan.description();
            for(auto& resource:mipChain.resources)
                if(resource.external&&resource.name.starts_with("page."))resource.mips=3;
            auto mipped=Plan::compile(std::move(mipChain),argv[1]);
            PipelineCache cache(d);
            Display preview(d,cache,owner,mipped,false,"update");
            auto inputs=preview.prepare(0,true);
            auto& page=*preview.palette.table.front();
            auto& sample=page.input.sample;
            ensure(sample.mips==3&&page.stream.costs().uploadBytes==
                   uint64_t(sample.extent.width)*sample.extent.height*4*21/16,
                   "Incomplete material mip chain");
            preview.render(0,std::move(inputs),true);
            preview.retire(0,true);
        }
        else run(d,owner,plan,motion,route,mode,argv[5],uint32_t(warm),uint32_t(count));
    }
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Stream validation diagnostics");
    return supported||negative?0:77;
}catch(const std::exception& e){
    std::cerr<<"Stream: "<<e.what()<<'\n';
    return 1;
}
