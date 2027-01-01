// Known rays exercise the underlying storage, not only the graph metadata.
#include "../QueueGate.hpp"
#include "../TestFrame.hpp"
#include "gpu/compute/Pipeline.hpp"
#include "gpu/graph/RayScene.hpp"
#include <array>
#include <bit>
#include <cstring>
#include <iostream>
#include <optional>
#include <vector>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::compute;
using Row=std::array<uint32_t,4>;
using Hits=std::array<Row,4>;
using Vertex=std::array<float,4>;
constexpr uint32_t code[]{
#include "test_compute_inspectHierarchy.inc"
};
void verify(std::span<const std::byte> data,float z,std::optional<float> right={}){
    ensure(data.size()==sizeof(Hits),"Unexpected ray hit size");
    Hits hits;
    std::memcpy(&hits,data.data(),sizeof(hits));
    const auto distance=std::bit_cast<uint32_t>(z);
    const Row miss{~0u,~0u,~0u,~0u};
    ensure(hits==Hits{{Row{17,0,distance,0},miss,miss,Row{91,0,std::bit_cast<uint32_t>(right.value_or(z)),1}}},
           "Ray result does not match the published geometry");
}
void run(Device& device,Queue owner){
    constexpr std::array slots{Use::QueryAS,Use::StorageWrite};
    Module module{code,"inspectHierarchy",{4,1,1},slots};
    module.queries=device.raySupport.get();
    Pipeline pipeline(device.dev,device.props.limits,module);
    Resources writer(device,1,owner),readers(device,2);
    const bool secondary=owner.handle!=device.queue;
    std::array<VkAccelerationStructureInstanceKHR,2> instances{};
    for(uint32_t i=0;i<2;i++){
        auto& t=instances[i];
        for(uint32_t j=0;j<3;j++)t.transform.matrix[j][j]=1;
        t.transform.matrix[0][3]=i*4.f;
        t.instanceCustomIndex=i?91:17;
        t.mask=1u<<i;
    }
    const auto vertices=writer.buffer(3*sizeof(Vertex),bufferUsage(Use::BuildInput)|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const auto output=readers.buffer(sizeof(Hits),VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    auto scene=std::make_unique<RayScene>(device,writer,3,uint32_t(sizeof(Vertex)),instances,RayGeometry::Deforming);
    RayScene fixed(device,writer,3,sizeof(Vertex),instances);
    // Share a single vertex range across more than two full batches. The
    // two traced instances refer to the first and last destination BLAS.
    constexpr uint32_t meshes=131;
    std::vector<RayMesh> parts(meshes,RayMesh{3,sizeof(Vertex)});
    std::vector<VkAccelerationStructureInstanceKHR> many(1024,instances[0]);
    for(auto& item:many)item.mask=0;
    many[0]=instances[0];many[1]=instances[1];
    std::vector<uint32_t> targets(many.size());
    targets[1]=meshes-1;
    RayScene grouped(device,writer,parts,many,targets,RayGeometry::Deforming);
    test::Frame build(device,owner);
    auto& graph=build.graph;
    auto upload=[&](float z){
        graph.reset();
        writer.begin(graph,0);
        const auto stream=writer.bind(vertices);
        std::array triangle{Vertex{-1,-1,z},Vertex{1,-1,z},Vertex{0,1,z}};
        writer.upload(stream,std::as_bytes(std::span(triangle)));
        return Binding{stream,Use::BuildInput};
    };
    test::Frame a(device),b(device);
    if(secondary){
        test::rejects([&]{readers.begin(graph,0);},"Graphics pool used by an independent compute queue");
        test::rejects([&]{writer.begin(a.graph,0);},"Compute pool used by graphics");
    }
    auto stale=[&]{
        a.graph.reset();
        readers.begin(a.graph,0);
        test::rejects([&]{scene->read(a.graph,readers);},"Uncommitted hierarchy accepted");
        readers.cancel();
    };
    stale();
    auto input=upload(1);
    test::rejects([&]{scene->update(graph,input);},"Refit before build accepted");
    scene->build(graph,input);
    stale();
    build.record();
    writer.cancel();
    ensure(!scene->busy()&&!scene->publication().version,"Cancelled build was published");
    auto record=[&](test::Frame& frame,uint32_t slot,RayScene& source,std::optional<Dispatch>& dispatch){
        auto& g=frame.graph;
        g.reset();
        readers.begin(g,slot);
        auto id=source.read(g,readers);
        ensure(source.read(g,readers).index==id.index,"Duplicate readers created multiple roots");
        const auto dst=readers.bind(output);
        const std::array fields{Binding{id,slots[0]},Binding{dst,slots[1]}};
        dispatch.emplace(pipeline,g,fields,std::span<const uint32_t>{},Groups{1,1,1},&readers);
        dispatch->add(g,"Read submitted hierarchy");
        const auto ticket=readers.readback(dst);
        frame.record();
        const auto waits=g.dependencies();
        ensure(secondary?(waits.size()==1&&waits[0].semaphore==source.publication().ready.timeline&&
            waits[0].value==source.publication().ready.value&&
            waits[0].stageMask==VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT):waits.empty(),
            "Wrong cross-queue hierarchy wait");
        ensure(g.resource(id).producer.version==source.publication().version&&
               g.resource(id).producer.ready==source.publication().ready,"Wrong published hierarchy");
        return ticket;
    };
    std::optional<Dispatch> first,second;
    auto read=[&](RayScene& source,float z,std::optional<float> right={}){
        const auto ticket=record(a,0,source,first);
        a.submitRecorded(readers);
        a.finish(readers,0);
        verify(readers.read(ticket),z,right);
    };
    input=upload(1);
    scene->build(graph,input);
    test::QueueGate delayed(device);
    build.submit(writer,secondary?delayed.handle:VkSemaphore{});
    ensure(scene->publication().version==1&&scene->publication().ready==build.point,"Build version missing");
    // The writer's slot still owns the hierarchy. A separate reader can
    // submit without first waiting or consuming the writer's slot.
    if(secondary){
        bool blocked=false;
        ReadTicket ticket;
        try{
            ticket=record(a,0,*scene,first);
            if(owner.computeOnly){
                const auto& origin=a.graph.resources().front();
                auto invalid=origin.buffer;
                ensure(invalid.concurrent,"Cross-family backing must allow concurrent access");
                invalid.concurrent=false;
                Graph rejected(device.graphQueue());
                test::rejects([&]{rejected.external("exclusive",invalid,origin.producer);},
                              "Timeline accepted as a family ownership transfer");
                auto forged=origin.producer;
                forged.queue.family=device.family;
                test::rejects([&]{rejected.external("wrong family",invalid,forged);},
                              "Wrong peer family accepted");
                Graph compute(owner);
                const auto as=compute.external("read-only",origin.buffer,origin.producer);
                compute.task("invalid",Kind::Graphics,{{as,Use::QueryAS}},[](VkCommandBuffer){});
                test::rejects([&]{compute.compile();},"Graphics admitted on a compute-only queue");
            }
            auto future=build.point;
            ++future.value;
            ensure(!device.issued(future)&&device.wait(future,0)==VK_ERROR_INITIALIZATION_FAILED,
                   "Unknown future queue point resolved");
            a.submitRecorded(readers);
            blocked=!writer.retire(0)&&!readers.retire(0)&&build.point.timeline!=a.point.timeline&&
                    device.issued(build.point)&&device.issued(a.point);
        }catch(...){delayed.signal();throw;}
        delayed.signal();
        ensure(blocked,"The ray consumer bypassed its independent producer");
        a.finish(readers,0);
        verify(readers.read(ticket),1);
    }else read(*scene,1);
    build.finish(writer,0);
    input=upload(2);
    scene->update(graph,input);
    stale();
    build.record();
    writer.cancel();
    read(*scene,1);
    ensure(scene->publication().version==1,"Cancelled refit changed the version");
    for(uint32_t version=2;version<=6;++version){
        const float z=float(version);
        input=upload(z);
        if(version==4)scene->build(graph,input);
        else scene->update(graph,input);
        build.submit(writer);
        build.finish(writer,0);
        ensure(scene->publication().version==version,"Hierarchy version out of sequence");
        read(*scene,z);
    }
    for(bool update:{false,true}){
        const float depth=update?10.f:9.f;
        input=upload(depth);
        std::vector<RayStreams> streams(meshes,RayStreams{input,{}});
        if(update)grouped.update(graph,streams);
        else grouped.build(graph,streams);
        size_t batches=0,streamsSeen=0;
        VkDeviceSize end=0;
        for(const auto& task:graph.tasks()){
            if(task.kind!=Kind::Build)continue;
            const auto uses=graph.bindings(task);
            if(uses[0].resource.index!=input.resource.index)continue; // TLAS
            ++batches;
            for(auto& use:uses){
                if(use.use==Use::BuildInput)++streamsSeen;
                if(use.use==Use::BuildScratch)ensure(use.bytes==grouped.scratchBytes(),"Scratch budget changed");
                if(use.use==(update?Use::UpdateAS:Use::BuildAS)){
                    ensure(use.offset==end,"BLAS ranges overlap or have a gap");
                    end+=use.bytes;
                }
            }
        }
        ensure(batches&&streamsSeen==meshes&&end==grouped.bottomBytes(),"Incomplete BLAS batches");
        const auto alignment=device.raySupport->limits.minAccelerationStructureScratchOffsetAlignment;
        if(grouped.scratchBytes()>=2*scene->scratchBytes()+alignment)
            ensure(batches<=(meshes+1)/2,"Independent small builds remained serialized");
        build.submit(writer);
        build.finish(writer,0);
        read(grouped,depth);
        std::cout<<"blas="<<meshes<<" batches="<<batches<<" update="<<update<<'\n';
    }
    input=upload(12);
    fixed.build(graph,input);
    build.submit(writer);
    build.finish(writer,0);
    input=upload(19);
    test::rejects([&]{fixed.update(graph,input);},"Refit on fixed hierarchy accepted");
    writer.cancel();
    const auto uploads=writer.stats().uploadBytes;
    for(uint32_t i=0;i<4;++i)read(fixed,12);
    ensure(writer.stats().uploadBytes==uploads&&fixed.publication().version==1,
           "Static hierarchy was rebuilt or reuploaded");
    {
        // Two distinct BLAS, referenced in reverse order. Only primitive
        // zero intersects the test ray. Empty space separates the others.
        constexpr uint32_t count=3*2048;
        const auto geometry=writer.buffer(2*count*sizeof(Vertex),
            bufferUsage(Use::BuildInput)|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        const std::array meshesToPack{RayMesh{count,sizeof(Vertex)},RayMesh{count,sizeof(Vertex)}};
        constexpr std::array order{1u,0u};
        auto original=std::make_unique<RayScene>(device,writer,meshesToPack,instances,order,RayGeometry::Compactable);
        RayScene limited(device,writer,meshesToPack,instances,order,RayGeometry::Compactable,
                         RayBudget{original->storageBytes()});
        std::vector<Vertex> triangles(count*2);
        for(uint32_t i=0;i<triangles.size();i+=3){
            float x=float(i%count),z=i<count?5.f:9.f;
            triangles[i]={x-1,-1,z};triangles[i+1]={x+1,-1,z};triangles[i+2]={x,1,z};
        }
        auto begin=[&]{graph.reset();writer.begin(graph,0);};
        begin();
        test::rejects([&]{original->compact(graph);},"Compaction accepted missing sizes");
        test::rejects([&]{scene->compact(graph);},"Compaction accepted deforming geometry");
        test::rejects([&]{fixed.compact(graph);},"Compaction accepted an unqueried fixed build");
        const auto id=writer.bind(geometry);
        writer.upload(id,std::as_bytes(std::span(triangles)));
        constexpr VkDeviceSize bytes=count*sizeof(Vertex);
        const std::array streams{RayStreams{{id,Use::BuildInput,0,bytes}},RayStreams{{id,Use::BuildInput,bytes,bytes}}};
        test::rejects([&]{original->build(graph,streams,std::array{instances[0].transform,instances[1].transform});},
                      "Compactable hierarchy accepted replacement transforms");
        original->build(graph,streams);
        limited.build(graph,streams);
        test::rejects([&]{original->compact(graph);},"Compaction accepted unsubmitted sizes");
        build.submit(writer);
        build.finish(writer,0);
        read(*original,9.f,5.f);
        begin();
        const auto generation=original->publication().generation;
        {
            auto pinned=original->view();
            test::rejects([&]{original->compact(graph);},"Compaction accepted a retained reader");
        }
        ensure(!limited.compact(graph)&&!original->compact(graph,1)&&graph.resources().empty()&&graph.tasks().empty(),
               "Compaction exceeded its budget or dirtied the graph");
        auto cancelled=original->compact(graph);
        if(cancelled)build.record();
        writer.cancel();
        ensure(!original->busy()&&generation==original->publication().generation,"Cancelled copy lost the source");
        read(*original,9.f,5.f);
        if(cancelled){
            test::rejects([&]{cancelled->view();},"Cancelled copy was published");
            cancelled.reset();
            begin();
            auto packed=original->compact(graph);
            ensure(packed&&packed->storageBytes()<original->storageBytes()&&
                   packed->scratchBytes()==original->scratchBytes(),"Compaction changed its storage decision");
            test::rejects([&]{packed->view();},"Unsubmitted copy was published");
            std::cout<<"compact="<<original->storageBytes()<<"->"<<packed->storageBytes()<<'\n';
            original.reset(); // The submission must retain both allocations.
            build.submit(writer);
            build.finish(writer,0);
            ensure(packed->publication().generation!=generation&&packed->publication().version==1,
                   "Compacted publication reused the source generation");
            read(*packed,9.f,5.f);
            begin();
            auto fresh=streams;
            const auto next=writer.bind(geometry);
            writer.upload(next,std::as_bytes(std::span(triangles)));
            for(auto& stream:fresh)stream.positions.resource=next;
            test::rejects([&]{packed->build(graph,fresh);},"Rebuild accepted a compacted destination");
            test::rejects([&]{packed->compact(graph);},"Nested compaction accepted");
            writer.cancel();
        }else std::cout<<"compact=no storage benefit on this device\n";
    }
    // Start two independent readers. Replacing the owner must not release
    // the previous generation until the final read retires.
    test::QueueGate gate(device);
    gate.hold();
    const auto one=record(a,0,*scene,first);
    a.submitRecorded(readers);
    const auto two=record(b,1,*scene,second);
    b.submitRecorded(readers);
    gate.afterSubmit();
    input=upload(23);
    test::rejects([&]{scene->update(graph,input);},"In-flight hierarchy overwritten");
    writer.cancel();
    const auto bytes=writer.allocatorStats().allocationBytes,backing=scene->storageBytes();
    scene.reset();
    ensure(writer.allocatorStats().allocationBytes==bytes&&!readers.retire(0),"Reader lost a hierarchy");
    gate.release();
    a.finish(readers,0);
    verify(readers.read(one),6);
    ensure(writer.allocatorStats().allocationBytes==bytes,"First reader retired the second reader's geometry");
    b.finish(readers,1);
    verify(readers.read(two),6);
    ensure(writer.allocatorStats().allocationBytes+backing<=bytes,"Final hierarchy lease retained");
    std::cout<<"ray_versions=6 refits=4 rebuilds=2 static_reads=4 overlapping_readers=2 cancelled=2"
             <<" compute_family="<<owner.family<<" separate="<<secondary<<'\n';
}
}
int main(int argc,char** argv)try{
    studio::Device device;
    studio::DeviceBootstrap boot;
    using Route=studio::DeviceBootstrap::ComputeQueue;
    if(argc==2&&std::string_view(argv[1])=="--dedicated")boot.computeQueue=Route::Dedicated;
    else if(argc==2&&std::string_view(argv[1])=="--peer")boot.computeQueue=Route::SameFamily;
    else studio::ensure(argc==1,"Expected --peer or --dedicated");
    device.init(boot,true,UINT32_MAX,14,true);
    const auto owner=argc==1?device.graphQueue():device.computeQueue();
    const bool enabled=device.raySupport&&device.raySupport->queries&&owner.handle;
    if(enabled){
        studio::ensure((owner.family!=device.family)==(boot.computeQueue==Route::Dedicated),"Queue selection mismatch");
        run(device,owner);
    }
    device.destroy();
    studio::ensure(!device.validationErrors&&!device.validationWarnings,"Hierarchy validation diagnostics");
    return enabled?0:77;
}catch(const std::exception& error){
    std::cerr<<error.what()<<'\n';
    return 1;
}
