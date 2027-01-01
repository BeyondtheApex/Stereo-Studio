#include "renderer/Plan.hpp"
#include "renderer/Session.hpp"
#include "renderer/Table.hpp"
#include "gpu/Device.hpp"
#include "../QueueGate.hpp"
#include "../TestFrame.hpp"
#include <array>
#include <bit>
#include <cstring>
#include <iostream>

namespace {
using namespace studio;
using namespace studio::render;
using namespace std::filesystem;
template<class F> void reject(F f){
    try{f();}catch(const std::exception&){return;}
    throw std::runtime_error("Missing renderer rejection");
}
void verify(std::string_view output,std::span<const std::byte> bytes,float depth){
    using Row=std::array<uint32_t,4>;
    using Hits=std::array<Row,4>;
    if(output=="depth"){
        const auto z=std::bit_cast<uint32_t>(depth);
        const Row values{z,~0u,~0u,z};
        ensure(bytes.size()==sizeof(values)&&!std::memcmp(bytes.data(),values.data(),bytes.size()),
               "Fragment observed the wrong acceleration version");
    }else if(output=="pixels"){
        const Row ids{17,~0u,~0u,91};
        ensure(bytes.size()==sizeof(ids)&&!std::memcmp(bytes.data(),ids.data(),bytes.size()),"Fragment query mismatch");
    }else{
        const auto z=std::bit_cast<uint32_t>(depth);
        const Row absent{~0u,~0u,~0u,~0u};
        Hits expected{{Row{17,0,z,0},absent,absent,Row{91,0,z,1}}};
        if(output=="rejected")expected.fill({42,42,42,42});
        ensure(bytes.size()==sizeof(expected)&&!std::memcmp(bytes.data(),expected.data(),bytes.size()),
               std::string(output)+" ray result mismatch");
    }
}
Input scalar(Device& d,uint32_t port,float value,uint64_t version){
    auto buffer=std::make_shared<Buffer>(d.buffer(4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,true));
    buffer->write(&value,sizeof(value));
    gpu::Producer p{d.graphQueue(),{VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_WRITE_BIT},version,7,buffer->identity};
    return {port,{buffer->handle,0,4,buffer->usage,{},buffer->identity},p,buffer};
}
struct Observers {
    Device& d;
    Session session;
    Unit preview,exposure;
    Event shoot;
    explicit Observers(Device& device,const Session::Prepared& program):
        d(device),session(d,program),preview(session.unit("preview")),exposure(session.unit("exposure")),
        shoot(session.event("shoot")){
        auto rays=program.rayRequirements();
        ensure(program.requiresAcceleration()&&rays.query&&rays.trace&&program.sources().empty(),
               "Acceleration inputs not isolated from host tables");
    }
    void advance(uint32_t sequence,const gpu::RayScene& scene,Select pick,uint32_t budget,uint64_t request=0){
        auto value=[&](Unit u,const char* name){
            return SceneValue{u,{session.plan(u).accelerationInput(name),scene.view(),pick}};
        };
        std::array inputs{value(preview,"surface"),value(preview,"lighting"),
                          value(exposure,"surface"),value(exposure,"lighting")};
        Signal event{shoot,request};
        Pulse pulse{{91,1,sequence,double(sequence)/60.,0},{},std::span(&event,request?1:0),true,budget,inputs};
        if(sequence==1){
            auto invalid=inputs;
            pulse.acceleration=invalid;
            invalid[1]=invalid[0];
            reject([&]{session.advance(pulse);});
            invalid[1]=inputs[1];
            invalid[1].scene.port=UINT32_MAX;
            reject([&]{session.advance(pulse);});
            invalid[1]=inputs[1];
            invalid[1].scene.view={};
            reject([&]{session.advance(pulse);});
            pulse.acceleration=std::span(inputs).first(1);
        }
        session.advance(pulse);
    }
    void check(Unit unit,uint64_t sequence,float depth){
        const auto& delivery=session.decision(unit);
        ensure(delivery.state==Delivery::Submitted&&delivery.receipt&&delivery.sample.sequence==sequence,
               "Wrong session acceleration sample");
        auto receipt=*delivery.receipt;
        STUDIO_VK(d.wait(receipt.point,10'000'000'000ull));
        ensure(session.ready(unit,receipt),"Pending session ray submission");
        for(auto name:{"query","direct","depth"})
            verify(name,session.read(unit,receipt,session.plan(unit).output(name)).value(),depth);
    }
};
void published(Device& d,const Plan& plan,const path& folder){
    using namespace gpu;
    const auto owner=d.computeQueue();
    const auto a=plan.accelerationInput("surface"),b=plan.accelerationInput("lighting");
    reject([&]{plan.accelerationInput("unused");});
    reject([&]{plan.input("surface");});
    ensure(plan.workCount()==3,"Imported views scheduled extra passes");
    PipelineCache cache(d);
    Executor renderer(cache,plan,2);
    Executor other(cache,plan,1);
    ensure(cache.size()==3&&other.costs().pipelineHits==3,"Cross-executor ray pipeline cache miss");
    cache.clear(); // Readers keep both the trace pipeline and SBT alive.
    Resources writer(d,1,owner);
    test::Frame build(d,owner);
    auto& graph=build.graph;
    std::array<VkAccelerationStructureInstanceKHR,2> instances{};
    for(uint32_t i=0;i<2;++i){
        auto& row=instances[i];
        for(uint32_t j=0;j<3;++j)row.transform.matrix[j][j]=1;
        row.transform.matrix[0][3]=4.f*i;
        row.mask=1u<<i;
        row.instanceCustomIndex=i?91:17;
    }
    using Vertex=std::array<float,16>; // Position first, same stride as standard/Records.slangh.
    const auto vertices=writer.buffer(3*sizeof(Vertex),bufferUsage(Use::BuildInput)|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    auto make=[&]{return std::make_unique<RayScene>(d,writer,3,uint32_t(sizeof(Vertex)),instances,RayGeometry::Deforming);};
    auto scene=make();
    reject([&]{scene->view();});
    reject([&]{renderer.execute(0);});
    uint64_t generation{};
    for(uint32_t round=0;round<4;++round){
        const float z=3.f+round;
        const std::array triangle{Vertex{-1,-1,z,1},Vertex{1,-1,z,1},Vertex{0,1,z,1}};
        graph.reset();
        writer.begin(graph,0);
        const auto stream=writer.bind(vertices);
        writer.upload(stream,std::as_bytes(std::span(triangle)));
        if(round==1)scene->update(graph,{stream,Use::BuildInput});
        else scene->build(graph,{stream,Use::BuildInput});
        reject([&]{scene->view();});
        test::QueueGate delayed(d);
        build.submit(writer,delayed.handle);
        Receipt first,second;
        try{
            const auto version=scene->publication();
            ensure(version.version==(round==3?1:round+1)&&version.ready==build.point,"Incorrect published version");
            if(round==3)ensure(generation!=version.generation,"Replacement hierarchy reused its allocation generation");
            generation=version.generation;
            auto snapshot=scene->view();
            std::array<AccelerationInput,2> input{{{b,snapshot},{a,snapshot,Select::Completed}}};
            auto bad=input;
            bad[1].port=b;
            reject([&]{renderer.execute(0,{},bad);});
            bad=input;
            bad[1].view={};
            reject([&]{renderer.execute(0,{},bad);});
            ensure(!renderer.execute(0,{},input),"Completed selection waited for or accepted a pending version");
            input[1].select=Select::Submitted;
            first=renderer.execute(0,{},input).value();
            second=other.execute(0,{},input).value();
            ensure(!renderer.ready(first)&&!other.ready(second)&&!writer.retire(0),"Missed AS dependency");
        }catch(...){delayed.signal();throw;}
        delayed.signal();
        build.finish(writer,0);
        ensure(scene->busy(),"A producer retired readers on another queue");
        graph.reset();writer.begin(graph,0);
        const Binding positions{writer.bind(vertices),Use::BuildInput};
        reject([&]{scene->update(graph,positions);});
        writer.cancel();
        auto check=[&](Executor& e,Receipt r){
            STUDIO_VK(d.wait(r.point,10'000'000'000ull));
            ensure(e.ready(r),"Reader failed to retire");
            verify("query",e.read(r,0).value(),z);
            verify("direct",e.read(r,1).value(),z);
            verify("depth",e.read(r,2).value(),z);
        };
        check(renderer,first);
        ensure(scene->busy(),"Retiring one consumer released another's hierarchy");
        if(round==2)scene=make(); // Drop owner while the other consumer still pins its lease.
        check(other,second);
        ensure(!scene->busy(),"Final consumer did not release the hierarchy");
    }
    for(const auto* e:{&renderer,&other}){
        const auto c=e->costs();
        ensure(c.hierarchyReads==8&&c.traces==4&&!c.hierarchyBuilds&&!c.resources.uploadBytes&&
               !c.resources.copiedBytes,"Extra transfer or local build during asynchronous trace");
    }
    std::cout<<"published queue_family="<<owner.family<<" versions=4 replacements=1 readers=2 traces=8"
             <<" compute_queries=8 fragment_queries=8 vertex_stride="<<sizeof(Vertex)<<'\n';
    Observers observation(d,Session::prepare(folder/"Observed.ir.json"));
    auto& group=observation.session;
    const auto preview=observation.preview,exposure=observation.exposure;
    observation.advance(1,*scene,Select::Completed,200);
    ensure(group.decision(preview).state==Delivery::Missing&&!scene->busy(),"Incomplete hierarchy input leaked");
    observation.advance(2,*scene,Select::Completed,199,1);
    observation.check(preview,2,6.f);
    ensure(group.decision(exposure).state==Delivery::Deferred&&scene->busy(),"Exposure lost its frozen hierarchy");
    graph.reset();writer.begin(graph,0);
    auto input=Binding{writer.bind(vertices),Use::BuildInput};
    reject([&]{scene->update(graph,input);});
    writer.cancel();
    // Drop the original producer. The frozen view must survive rebuilding
    // and refitting its replacement on an independent compute queue.
    scene=make();
    for(uint32_t i=0;i<3;++i){
        float z=9.f+i;
        const std::array triangle{Vertex{-1,-1,z,1},Vertex{1,-1,z,1},Vertex{0,1,z,1}};
        graph.reset();writer.begin(graph,0);
        auto stream=writer.bind(vertices);
        writer.upload(stream,std::as_bytes(std::span(triangle)));
        if(!i)scene->build(graph,{stream,Use::BuildInput});
        else scene->update(graph,{stream,Use::BuildInput});
        test::QueueGate delayed(d);
        build.submit(writer,delayed.handle);
        try{
            if(!i){
                observation.advance(3,*scene,Select::Completed,199);
                ensure(group.decision(preview).state==Delivery::NotReady&&
                    group.decision(exposure).state==Delivery::Deferred,"Selected pending scene prematurely");
            }
            observation.advance(4+i,*scene,Select::Submitted,200);
            const auto& live=group.decision(preview);
            const auto& frozen=group.decision(exposure);
            ensure(live.receipt&&!group.ready(preview,*live.receipt),"Missed asynchronous hierarchy dependency");
            ensure(frozen.iteration==i&&frozen.last==(i==2),"Incorrect exposure iteration");
        }catch(...){delayed.signal();throw;}
        delayed.signal();
        build.finish(writer,0);
        observation.check(preview,4+i,z);
        observation.check(exposure,2,6.f);
        ensure(!scene->busy(),"Retired preview pinned replacement geometry");
    }
    observation.advance(7,*scene,Select::Completed,199,2);
    observation.check(preview,7,11.f);
    ensure(scene->busy()&&group.cancel(exposure,2)&&!scene->busy(),"Cancelled exposure leaked hierarchy");
    auto live=group.costs(preview),frozen=group.costs(exposure);
    ensure(live.accepted==5&&frozen.accepted==3&&frozen.deferred==3&&frozen.cancelled==1,
           "Unbalanced preview and exposure submissions");
    for(auto& c:{live,frozen})ensure(c.executor.traces==c.accepted&&c.executor.hierarchyReads==2*c.accepted&&
        !c.executor.hierarchyBuilds&&!c.executor.resources.uploadBytes&&!c.executor.resources.copiedBytes,
        "Session copied or rebuilt a supplied hierarchy");
    std::cout<<"observed queue_family="<<owner.family<<" live=5 frozen=3 deferred=3 cancelled=1"
             <<" builds=1 refits=2 traces=8 compute_queries=8 fragment_queries=8\n";
    // Change TLAS transforms only. Cancelling must leave the earlier
    // publication usable, without rebuilding the shared bottom level.
    auto poses=std::array{instances[0].transform,instances[1].transform};
    poses[0].matrix[2][3]=poses[1].matrix[2][3]=2.f;
    auto invalid=poses;
    invalid[0].matrix[0][0]=0;
    auto before=scene->publication();
    graph.reset();writer.begin(graph,0);
    reject([&]{scene->refit(graph,std::span(poses).first(1));});
    reject([&]{scene->refit(graph,invalid);});
    scene->refit(graph,poses);
    reject([&]{scene->view();});
    writer.cancel();
    ensure(before.version==scene->view().publication().version,"Cancelled refit advanced the version");
    observation.advance(8,*scene,Select::Completed,199);
    observation.check(preview,8,11.f);
    graph.reset();writer.begin(graph,0);
    scene->refit(graph,poses);
    build.submit(writer);build.finish(writer,0);
    ensure(before.generation==scene->publication().generation&&before.version+1==scene->publication().version,
           "Refit replaced the hierarchy or failed to publish");
    observation.advance(9,*scene,Select::Completed,199);
    observation.check(preview,9,13.f);
    // The renderer accepts an independently published hierarchy only if all
    // referenced records are compatible with this plan's hit groups.
    instances[0].instanceShaderBindingTableRecordOffset=1;
    auto incompatible=make();
    graph.reset();writer.begin(graph,0);
    auto geometry=writer.bind(vertices);
    const std::array triangle{Vertex{-1,-1,3,1},Vertex{1,-1,3,1},Vertex{0,1,3,1}};
    writer.upload(geometry,std::as_bytes(std::span(triangle)));
    incompatible->build(graph,{geometry,Use::BuildInput});
    build.submit(writer);build.finish(writer,0);
    auto rejected=incompatible->view();
    ensure(renderer.inputReady({a,rejected}),"Ray queries do not dereference the SBT");
    reject([&]{renderer.inputReady({b,rejected});});
    std::array<AccelerationInput,2> invalidScene{{{a,rejected},{b,rejected}}};
    reject([&]{renderer.execute(0,{},invalidScene);});
    std::cout<<"tlas_only=1 cancellations=1 instances=2\n";
}
void streamed(Device& d,const Plan& plan){
    reject([&]{Table invalid(d,plan,"positions",12);});
    Table vertices(d,plan,"positions",16,1);
    Executor renderer(d,plan,1);
    for(uint32_t frame=1;frame<=4;++frame){
        const float z=3.f+frame;
        const std::array shape{-1.f,-1.f,z,1.f,1.f,-1.f,z,1.f,0.f,1.f,z,1.f};
        auto page=vertices.write({1,frame},std::as_bytes(std::span(shape))).value();
        const auto r=renderer.execute(0,std::span(&page.records,1)).value();
        STUDIO_VK(d.wait(r.point,10'000'000'000ull));
        verify("query",renderer.read(r,0).value(),z);
    }
    const auto c=renderer.costs();
    ensure(c.hierarchyBuilds==1&&c.hierarchyUpdates==3&&vertices.costs().uploadedBytes==4*48,
           "Unexpected mapped geometry work");
}
void cached(Device& d,const Plan& plan,const path& folder){
    PipelineCache cache(d);
    Executor original(cache,plan,1);
    ensure(cache.size()==1,"Expected one cached ray pipeline");
    for(auto name:{"Oversized.ir.json","Recursion.ir.json"}){
        auto bad=Plan::load(folder/name);
        reject([&]{Executor invalid(cache,bad,1);});
        ensure(cache.size()==1,"Invalid trace displaced a usable cache entry");
    }
    auto multi=Plan::load(folder/"Groups.ir.json");
    Executor changed(cache,multi,1);
    ensure(cache.size()==2&&changed.costs().pipelineBuilds==1,"SBT layout change reused the wrong pipeline");
    const auto r=changed.execute(0).value();
    STUDIO_VK(d.wait(r.point,10'000'000'000ull));
    verify("direct",changed.read(r,0).value(),3);
}
void culled(Device& d,const Plan& plan){
    ensure(!plan.workCount()&&!d.graphQueue().rayQuery&&!d.graphQueue().rayTracingPipeline,"Dead code requested rays");
    Executor e(d,plan,1);
    const auto r=e.execute(0).value();
    STUDIO_VK(d.wait(r.point,10'000'000'000ull));
    auto data=e.read(r,0).value();
    const auto& words=plan.description().resources.front().initial.value();
    ensure(data.size()==words.size()*4&&!std::memcmp(data.data(),words.data(),data.size()),"Dead graph copy mismatch");
    ensure(!e.costs().hierarchyBuilds&&!e.costs().pipelineBuilds,"Dead ray path built resources");
}
void run(Device& d,const Plan& plan,std::string_view name){
    auto requirements=plan.rayRequirements();
    const bool dynamic=name=="Dynamic"||name=="Rebuild";
    const bool indirect=name=="Known";
    const bool query=name!="Trace";
    const bool trace=indirect||name=="Trace";
    ensure(requirements.query==query&&requirements.trace==trace&&requirements.indirect==indirect,
           "Culled programs changed the device contract");
    ensure(plan.workCount()==(indirect?7:trace?2:3),"Wrong reachable ray operations");
    Executor executor(d,plan,2);
    if(dynamic)reject([&]{executor.execute(0);});
    for(uint32_t round=0;round<4;++round){
        std::array<Receipt,2> pending{};
        auto depth=[&](uint32_t slot){return dynamic?float(2+round*2+slot):3.f;};
        for(uint32_t slot=0;slot<2;++slot){
            if(dynamic){
                auto input=scalar(d,plan.input("depth"),depth(slot),round*2+slot+1);
                pending[slot]=executor.execute(slot,std::span(&input,1)).value();
            }else pending[slot]=executor.execute(slot).value();
        }
        for(auto r:pending){
            STUDIO_VK(d.wait(r.point,10'000'000'000ull));
            ensure(executor.ready(r),"Pending ray work");
            uint32_t i=0;
            for(const auto& out:plan.description().outputs)
                verify(out.name,executor.read(r,i++).value(),depth(r.slot));
        }
    }
    auto c=executor.costs();
    ensure(c.submissions==8&&c.hierarchyBuilds==(dynamic?(name=="Rebuild"?8:2):1)&&
           c.hierarchyReads==(dynamic?0:7)&&c.hierarchyUpdates==(name=="Dynamic"?6:0),"Unexpected AS lifetime");
    ensure(c.guardBuilds==(indirect?4:0)&&c.guardDispatches==(indirect?16:0)&&c.traces==(indirect?24:trace?8:0),
           "Unexpected guarded trace work");
    ensure(c.pipelineHits==(indirect?2:0)&&c.pipelineBuilds+c.pipelineHits==plan.workCount()-1&&
           c.descriptorWrites==(indirect?20:trace?4:dynamic?14:6),
           "Redundant ray pipeline or descriptor work");
    ensure(c.resources.uploadBytes==(dynamic?(8*128):(36+128+(indirect?8*128:0))),"Unexpected geometry upload");
    std::cout<<name<<" slots=2 frames="<<c.submissions<<" builds="<<c.hierarchyBuilds<<" updates="<<c.hierarchyUpdates
             <<" reads="<<c.hierarchyReads<<" trace="<<c.traces<<" guards="<<c.guardDispatches
             <<" uploads="<<c.resources.uploadBytes<<" descriptors="<<c.descriptorWrites<<'\n';
}
}
int main(int argc,char** argv)try{
    ensure(argc==3,"Expected renderer document and mode");
    const auto plan=Plan::load(argv[1]);
    const std::string_view mode=argv[2];
    auto requirements=plan.rayRequirements();
    if(mode=="--check"){
        std::cout<<"Admitted "<<plan.workCount()<<" steps "<<requirements.query<<requirements.trace<<requirements.indirect<<'\n';
        return 0;
    }
    DeviceBootstrap boot;
    const bool imported=mode=="Peer"||mode=="Dedicated";
    using Route=DeviceBootstrap::ComputeQueue;
    if(imported)boot.computeQueue=mode=="Peer"?Route::SameFamily:Route::Dedicated;
    boot.rayTracing=mode!="off"&&requirements.trace;
    Device d;
    d.init(boot,true,UINT32_MAX,14,mode!="off"&&requirements.query);
    auto queue=d.graphQueue();
    const bool supported=(!requirements.query||queue.rayQuery)&&(!requirements.trace||queue.rayTracingPipeline)&&
                         (!requirements.indirect||d.raySupport->indirect);
    const bool available=supported&&(!imported||d.computeQueue().handle);
    if(!supported)reject([&]{Executor executor(d,plan,2);});
    else if(imported){
        if(available)published(d,plan,path(argv[1]).parent_path());
    }
    else if(mode=="Culled")culled(d,plan);
    else if(mode=="Table")streamed(d,plan);
    else{
        run(d,plan,mode);
        if(mode=="Trace")cached(d,plan,path(argv[1]).parent_path());
    }
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Renderer ray validation diagnostics");
    return available||mode=="off"?0:77;
}catch(const std::exception& e){
    std::cerr<<"Ray plan: "<<e.what()<<'\n';
    return 1;
}
