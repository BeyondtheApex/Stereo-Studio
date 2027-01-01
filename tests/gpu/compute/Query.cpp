// Reuse a packaged TS geometry kernel. The only bytes crossing to the
// host are the hit records. The BLAS and its input stay resident.
#include "bridge/compute/Asset.hpp"
#include "gpu/compute/Pipeline.hpp"
#include "gpu/RaySupport.hpp"
#include "bridge/compute/Reflection.hpp"
#include "gpu/graph/RayScene.hpp"
#include "contracts/generated/Gpu.hpp"
#include "runtime/Program.hpp"
#include "Timer.hpp"
#include "../QueueGate.hpp"
#include "../TestFrame.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <chrono>
#include <optional>
#include <cstring>
#include <iostream>
#include <vector>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::compute;
using U=uint32_t;
constexpr U probe[]{
#include "test_compute_probeRay.inc"
};
using Results=std::array<std::array<U,4>,8>;

void verify(std::span<const std::byte> data,U tick){
    Results rows{};
    ensure(data.size()==sizeof(rows),"Wrong size for query readback");
    std::memcpy(&rows,data.data(),sizeof(rows));
    for(U i=0;i<rows.size();++i){
        const auto [id,primitive,t,index]=rows[i];
        if(i<2||(i==3&&tick==0)){
            ensure(id==(i==1?91u:17u)&&primitive==0&&index==(i==1?1u:0u)&&
                   std::abs(std::bit_cast<float>(t)-1.04f)<1e-5f,"Wrong instance, distance or primitive");
        }else ensure((id&primitive&t&index)==UINT32_MAX,"Masked, moved or clipped ray hit");
    }
}
void dependencies(Graph& g,Id mesh,Id scene,VkDeviceSize split,VkDeviceSize scratch){
    constexpr auto buildStage=VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
    constexpr auto write=VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    constexpr auto read=VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    auto edge=[&](U task,auto pred){return std::ranges::any_of(g.barriersBefore(task),pred);};
    auto tasks=g.tasks();
    auto ordinal=[&](std::string_view name){
        auto found=std::ranges::find(tasks,name,&Task::name);
        ensure(found!=tasks.end(),"Missing ray task");
        return U(found-tasks.begin());
    };
    const U blas=ordinal("Build BLAS"),tlas=ordinal("Build TLAS"),query=ordinal("Intersect");
    ensure(blas<tlas&&tlas<query&&g.lifetimes()[scene.index].last==query,"Missing ray geometry lifetime");
    ensure(edge(blas,[&](const Transition& b){
        return b.id==mesh.index&&(b.src.memory.access&VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT)&&
               (b.dst.memory.stages&buildStage)&&(b.dst.memory.access&VK_ACCESS_2_SHADER_READ_BIT);
    }),"Missing geometry producer to build dependency");
    ensure(edge(tlas,[&](const Transition& b){
        return b.id==scene.index&&b.bytes.offset==0&&b.bytes.bytes==split&&
               (b.src.memory.access&write)&&(b.dst.memory.stages&buildStage)&&
               (b.dst.memory.stages&VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT)&&(b.dst.memory.access&read);
    }),"BLAS must stay visible to the build and the later traversal");
    ensure(edge(tlas,[&](const Transition& b){
        return b.id!=scene.index&&b.bytes.bytes==scratch&&b.hazards().writeAfterWrite&&
               (b.src.memory.access&write)&&(b.dst.memory.access&(read|write))==(read|write);
    }),"Missing scratch reuse dependency");
    ensure(edge(query,[&](const Transition& b){
        return b.id==scene.index&&b.bytes.offset==split&&(b.src.memory.access&write)&&
               (b.dst.memory.stages&VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT)&&(b.dst.memory.access&read);
    }),"Missing TLAS visibility to the compute shader");
}
enum class Run { Validate, Rebind, Recreate };
void run(Device& d,const std::filesystem::path& ir,Run mode){
    const bool checking=mode==Run::Validate;
    Evaluation scene{};
    Program::read(ir).init(scene);
    ensure(bool(scene.graph.compute),"Missing authored geometry");
    const auto& asset=*scene.graph.compute;
    const auto& k=std::get<wire::ComputeKernel>(asset.plan().steps.at(1).value);
    const auto& mesh=asset.plan().buffers.at(1);
    U n=std::get<wire::ElementGrid>(k.grid.value).count;
    ensure(k.name=="form"&&mesh.name=="mesh"&&mesh.stride==sizeof(contract::gpu::SurfaceVertex)&&n==3,
           "Unexpected authored geometry layout");
    std::vector<U> push{n};
    if(k.params)push.insert(push.end(),k.params->begin(),k.params->end());
    const auto& buffers=asset.plan().buffers;
    const std::array inputs{PortLayout{&buffers.at(0)},PortLayout{&mesh},PortLayout{&buffers.at(2)}};
    reflect(asset.code(k),k,inputs);
    for(size_t i=0;i<inputs.size();++i){
        const auto& port=k.ports.at(i);
        ensure(port.region&&port.region->resource==inputs[i].buffer->name&&
               port.access==(i==0?wire::BufferAccess::Read:wire::BufferAccess::Write),
               "Unexpected geometry producer binding");
    }
    constexpr std::array geometry{Use::StorageRead,Use::StorageWrite,Use::StorageWrite};
    constexpr std::array ports{Use::QueryAS,Use::StorageWrite};
    Pipeline generate(d.dev,d.props.limits,{asset.code(k),k.entry,{k.threads.x,k.threads.y,k.threads.z},
                                            geometry,U(push.size()*sizeof(U))});
    Module program{probe,"probeRay",{8,1,1},ports};
    test::rejects([&]{Pipeline missing(d.dev,d.props.limits,program);},"Ungated ray query pipeline");
    auto support=*d.raySupport;
    auto budget=d.props.limits;
    program.queries=&support;
    if(checking){
        // One output buffer and one TLAS occupy independent stage budgets.
        const auto before=d.submittedPoint().value;
        budget.maxPerStageResources=0;
        test::rejects([&]{Pipeline missing(d.dev,budget,program);},"Missing storage budget");
        budget.maxPerStageResources=1;
        support.limits.maxPerStageDescriptorAccelerationStructures=0;
        test::rejects([&]{Pipeline missing(d.dev,budget,program);},"Missing query stage budget");
        support.limits.maxPerStageDescriptorAccelerationStructures=1;
        support.limits.maxDescriptorSetAccelerationStructures=0;
        test::rejects([&]{Pipeline missing(d.dev,budget,program);},"Missing query set budget");
        support.limits.maxDescriptorSetAccelerationStructures=1;
        ensure(d.submittedPoint().value==before,"Invalid query pipeline submitted work");
    }
    Pipeline query(d.dev,budget,program);
    Resources pool(d,checking?2:1);
    constexpr auto storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    auto tick=pool.buffer(4,storage|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    auto vertices=pool.buffer(mesh.stride*n,storage|bufferUsage(Use::BuildInput));
    auto indices=pool.buffer(n*4,storage);
    auto results=pool.buffer(sizeof(Results),storage|VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    std::array<VkAccelerationStructureInstanceKHR,2> instances{};
    for(U i=0;i<instances.size();++i){
        auto& item=instances[i];
        for(U j=0;j<3;++j)item.transform.matrix[j][j]=1;
        item.transform.matrix[0][3]=float(i);
        item.instanceCustomIndex=i?91:17;
        item.mask=1u<<i;
    }
    auto invalid=instances;
    invalid[0].accelerationStructureReference=1;
    test::rejects([&]{RayScene wrong(d,pool,n,mesh.stride,invalid);},"Supplied BLAS address accepted");
    invalid[0]={};
    test::rejects([&]{RayScene wrong(d,pool,n,mesh.stride,invalid);},"Singular transform accepted");
    test::rejects([&]{RayScene wrong(d,pool,n,13,instances);},"Unaligned stride accepted");
    const auto idle=pool.allocatorStats().allocationBytes;
    auto acceleration=std::make_unique<RayScene>(d,pool,n,mesh.stride,instances);
    const auto backingAllocation=pool.allocatorStats().allocationBytes-idle;
    const auto split=acceleration->bottomBytes(),backing=acceleration->storageBytes(),work=acceleration->scratchBytes();
    ensure(split%256==0&&split<backing&&backingAllocation>=backing,"Invalid TLAS storage");
    std::unique_ptr<RayScene> backup;
    if(checking)backup=std::make_unique<RayScene>(d,pool,n,mesh.stride,instances);
    test::Frame frame(d);
    test::QueueGate gate(d);
    test::Timer elapsed(d);
    auto& g=frame.graph;
    ensure(g.queue().rayQuery&&g.queue().accelerationStructure&&!g.queue().rayTracingPipeline,
           "Wrong inline tracing features on the graph");
    double gpuUs=0;
    const U samples=checking?8:432;
    using Clock=std::chrono::steady_clock;
    struct Costs { double geometry,build,query,record,submit,wait,total,gpu; };
    std::vector<Costs> metrics;
    metrics.reserve(samples);
    std::optional<Dispatch> form,intersect;
    U updates{},sets{},writes{};
    auto bind=[&](std::optional<Dispatch>& call,const Pipeline& kernel,const auto& fields,
                  std::span<const U> values,Groups dims,U expected,const char* name){
        if(mode==Run::Recreate||!call){
            call.emplace(kernel,g,fields,values,dims,&pool);
            ++sets;writes+=U(fields.size());
        }else{
            auto changed=call->rebind(g,fields,pool);
            ensure(changed==expected,"Unexpected descriptor update count");
            updates+=changed;writes+=changed;
        }
        call->add(g,name);
    };
    for(U iteration=0;iteration<=samples;++iteration){
        bool change=checking&&(iteration==4||iteration==7);
        if(change)acceleration.swap(backup);
        const auto start=Clock::now();
        g.reset();pool.begin(g,0);
        const U t=iteration%2?0:10;
        auto counter=pool.bind(tick),stream=pool.bind(vertices),order=pool.bind(indices),hits=pool.bind(results);
        pool.fill(counter,t);
        std::array shape{Binding{counter,geometry[0]},Binding{stream,geometry[1]},Binding{order,geometry[2]}};
        const auto beforeShape=Clock::now();
        bind(form,generate,shape,push,generate.groupsForElements(n),0,"Generate positions");
        const auto beforeBuild=Clock::now();
        elapsed.stamp(g,false);
        const Binding input{stream,Use::BuildInput};
        if(!iteration)test::rejects([&]{acceleration->build(g,{stream,input.use,0,8});},"Short position stream accepted");
        const auto as=acceleration->build(g,input);
        if(!iteration)test::rejects([&]{acceleration->build(g,input);},"Concurrent overwrite of ray geometry accepted");
        std::array args{Binding{as,ports[0]},Binding{hits,ports[1]}};
        if(!iteration){
            auto partial=args;
            partial[0].offset=split;
            test::rejects([&]{Dispatch bad(query,g,partial,{},{1,1,1},&pool);},"Lost indirect BLAS dependency");
        }
        const auto beforeQuery=Clock::now();
        bind(intersect,query,args,{},{1,1,1},change?1:0,"Intersect");
        const auto afterQuery=Clock::now();
        elapsed.stamp(g,true);
        auto ticket=pool.readback(hits);
        if(checking||!iteration){g.compile();dependencies(g,stream,as,split,work);}
        if(!iteration){
            frame.record();pool.cancel();sets=writes=updates=0;
            ensure(!acceleration->busy(),"Discarded recording held ray storage");
            continue;
        }
        frame.record();
        const auto recorded=Clock::now();
        if(checking&&iteration==samples){
            try{
                frame.submitRecorded(pool,gate.handle);
                ensure(acceleration->busy()&&!pool.retire(0),"Early release of a pending hierarchy");
                Graph other(d.graphQueue());
                pool.begin(other,1);
                const auto fresh=pool.bind(vertices);
                test::rejects([&]{acceleration->build(other,{fresh,Use::BuildInput});},
                              "Overwrote a hierarchy from another active slot");
                pool.cancel();
                acceleration.reset(); // The submitted slot now owns the hierarchy.
            }catch(...){gate.signal();throw;}
            gate.signal();
        }else frame.submitRecorded(pool);
        const auto submitted=Clock::now();
        frame.finish(pool,0);
        const auto done=Clock::now();
        ensure(!acceleration||!acceleration->busy(),"Retired hierarchy still busy");
        verify(pool.read(ticket),t);
        const auto cost=elapsed.readUs();
        gpuUs+=cost;
        if(!checking&&iteration>32){
            auto us=[](auto a,auto b){return std::chrono::duration<double,std::micro>(b-a).count();};
            metrics.push_back({us(beforeShape,beforeBuild),us(beforeBuild,beforeQuery),us(beforeQuery,afterQuery),
                               us(afterQuery,recorded),us(recorded,submitted),us(submitted,done),us(start,done),cost});
        }
    }
    const auto& stats=pool.stats();
    ensure(stats.uploadBytes==samples*sizeof(instances)&&stats.readbackBytes==samples*sizeof(Results)&&
           frame.submissions==samples,"Unexpected ray payload copy or submission");
    for(const auto& row:metrics)
        std::cout<<"timing_us "<<row.geometry<<' '<<row.build<<' '<<row.query<<' '<<row.record<<' '
                 <<row.submit<<' '<<row.wait<<' '<<row.total<<' '<<row.gpu<<'\n';
    std::cout<<"frames="<<samples<<" sets="<<sets<<" writes="<<writes<<" updates="<<updates<<" rays_per_frame=8 blas_extent="<<split<<" storage_bytes="<<backing
             <<" allocation_bytes="<<backingAllocation<<" scratch_bytes="<<work<<" alignment="<<d.raySupport->limits.minAccelerationStructureScratchOffsetAlignment
             <<" upload="<<stats.uploadBytes<<" readback="<<stats.readbackBytes<<" submissions="<<frame.submissions
             <<" plans="<<g.stats().compilations<<" hits="<<g.stats().cacheHits<<" gpu_us="<<gpuUs/samples<<'\n';
}
} // namespace

int main(int argc,char** argv)try{
    studio::ensure(argc==2||argc==3,"Expected a TS geometry fixture [--recreate|--rebind]");
    Run mode=Run::Validate;
    if(argc==3){
        const std::string_view strategy=argv[2];
        studio::ensure(strategy=="--rebind"||strategy=="--recreate","Unexpected timing mode");
        mode=strategy=="--rebind"?Run::Rebind:Run::Recreate;
    }
    studio::Device d;
    d.init({},mode==Run::Validate,UINT32_MAX,14,true);
    const bool enabled=d.raySupport&&d.raySupport->queries;
    if(enabled)run(d,argv[1],mode);
    else std::cout<<"Inline ray queries unsupported on this device\n";
    d.destroy();
    studio::ensure(!d.validationErrors&&!d.validationWarnings,"Ray query validation diagnostics");
    return enabled?0:77;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';
    return 1;
}
