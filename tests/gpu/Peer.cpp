// A native producer uses an application queue, a private timeline, and a
// shared read lease. The graph knows nothing about the producer's commands.
#include "TestFrame.hpp"
#include "QueueGate.hpp"
#include "gpu/compute/Pipeline.hpp"
#include "gpu/graph/Publications.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::compute;
using namespace studio::gpu::test;

constexpr auto usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|
                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
constexpr uint64_t timeout=5'000'000'000;
constexpr uint32_t shader[]{
#include "test_compute_consume.inc"
};
constexpr std::array access{Use::StorageRead,Use::StorageWrite};
constexpr uint32_t words[]{2,2,0x3a44e17du,1013904223u};

struct Packet {
    Buffer buffer;
    std::shared_ptr<QueueGate> timeline;
    Producer from;
    BufferView view()const{return {buffer.handle,buffer.bytes-16,16,buffer.usage,{},buffer.identity};}
};
using Lease=std::shared_ptr<const Packet>;

class Writer {
    Device& device;
    const uint32_t tag;
    std::shared_ptr<QueueGate> timeline;
    std::array<VkCommandBuffer,3> commands{};
    std::array<Lease,3> retained;
    size_t issued{};
public:
    Writer(Device& d,uint32_t owner):device(d),tag(owner),timeline(std::make_shared<QueueGate>(d)){
        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool=d.temporary;alloc.commandBufferCount=uint32_t(commands.size());
        STUDIO_VK(vkAllocateCommandBuffers(d.dev,&alloc,commands.data()));
    }
    ~Writer(){
        if(issued&&!terminal(TimelinePoint{timeline->handle,issued}.wait(device.dev,timeout)))std::terminate();
        vkFreeCommandBuffers(device.dev,device.temporary,uint32_t(commands.size()),commands.data());
    }
    Lease publish(uint32_t value,VkSemaphore gate={}){
        auto& owner=retained.at(issued);
        auto cmd=commands[issued];
        auto next=std::make_shared<Packet>();
        const auto offset=std::max<VkDeviceSize>(16,device.props.limits.minStorageBufferOffsetAlignment);
        next->buffer=device.buffer(offset+16,usage);
        next->timeline=timeline;
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        STUDIO_VK(vkBeginCommandBuffer(cmd,&begin));
        vkCmdFillBuffer(cmd,next->buffer.handle,0,offset,0xdeadbeef);
        vkCmdFillBuffer(cmd,next->buffer.handle,offset,16,value);
        STUDIO_VK(vkEndCommandBuffer(cmd));
        VkCommandBufferSubmitInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        command.commandBuffer=cmd;command.deviceMask=1;
        VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        wait.semaphore=gate;wait.value=1;wait.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        auto done=wait;done.semaphore=timeline->handle;done.value=issued+1;
        VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        submit.commandBufferInfoCount=1;submit.pCommandBufferInfos=&command;
        if(gate){submit.waitSemaphoreInfoCount=1;submit.pWaitSemaphoreInfos=&wait;}
        submit.signalSemaphoreInfoCount=1;submit.pSignalSemaphoreInfos=&done;
        auto queue=device.producerQueue();
        {
            std::lock_guard lock(device.producerMutex());
            STUDIO_VK(vkQueueSubmit2(queue,1,&submit,{}));
        }
        ++issued;
        next->from={{device.dev,queue,device.family},
                    {VK_PIPELINE_STAGE_2_CLEAR_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT},
                    100+issued,tag,9,{done.semaphore,done.value}};
        owner=next;
        return owner;
    }
    void finish(){
        STUDIO_VK((TimelinePoint{timeline->handle,issued}.wait(device.dev,timeout)));
        for(auto& lease:retained)lease.reset();
    }
};

// On an assertion failure, release the deferred producer before draining
// any consumer. Test-only blocking calls never enter a production callback.
struct Deferred {
    Writer& writer;
    QueueGate gate;
    bool open{};
    Deferred(Device& d,Writer& w):writer(w),gate(d){}
    void release(){
        gate.signal();
        open=true;
        writer.finish();
    }
    ~Deferred(){if(!open)release();}
};
Id borrow(Resources& pool,const Lease& packet){
    return pool.external(packet->view(),packet->from,packet,"Native packet");
}
std::optional<Id> ready(Resources& pool,const Lease& packet){
    return pool.tryExternal(packet->view(),packet->from,packet->from.ready,packet,"Ready packet");
}
void verify(Resources& pool,ReadTicket ticket,uint32_t value,size_t count=1){
    const auto data=pool.read(ticket);
    ensure(data.size()==count*sizeof(value),"Unexpected verification size");
    for(size_t i=0;i<count;++i){
        uint32_t actual{};
        std::memcpy(&actual,data.data()+i*sizeof(value),sizeof(value));
        ensure(value==actual,"Read a stale, foreign or incorrectly offset buffer");
    }
}
void dependency(const Graph& graph,const Lease& packet,VkPipelineStageFlags2 stages){
    if(!graph.queue().peer)return;
    for(const auto& wait:graph.dependencies())if(wait.semaphore==packet->from.ready.timeline){
        ensure(wait.value==packet->from.ready.value&&wait.stageMask==stages,
               "Incorrect release version or consumption stages");
        return;
    }
    throw std::runtime_error("Missing timeline dependency");
}
void negative(Device& device,const Lease& packet){
    auto q=device.graphQueue();
    Graph g(q);
    const auto view=packet->view();
    auto source=packet->from;
    auto invalid=[&](const Producer& p){
        rejects([&]{g.external("Bad import",view,p);},"Invalid producer or signal accepted");
        ensure(g.resources().empty(),"Rejected producer changed the graph");
    };
    auto wrong=source;wrong.queue.device={};invalid(wrong);
    wrong=source;++wrong.queue.family;invalid(wrong);
    wrong=source;wrong.queue.handle={};invalid(wrong);
    wrong=source;wrong.ready.timeline={};invalid(wrong);
    wrong=source;wrong.ready.value=0;invalid(wrong);
    wrong=source;wrong.version=0;invalid(wrong);
    if(q.peer){
        wrong=source;wrong.ready={};invalid(wrong);
        wrong.writes.stages|=VK_PIPELINE_STAGE_2_HOST_BIT;
        wrong.writes.access|=VK_ACCESS_2_HOST_WRITE_BIT;
        invalid(wrong);
        ensure(q.acceptsProducer(source.queue,{},{VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_WRITE_BIT}),
               "A host-only declaration incorrectly required a GPU signal");
        auto fabricated=q;fabricated.peer=q.handle;
        Graph other(fabricated);
        Resources pool(device,1);
        rejects([&]{pool.begin(other,0);},"Resource pool accepted an unknown peer");
    }
    Resources pool(device,1);
    pool.begin(g,0);
    auto signal=source.ready;++signal.value;
    rejects([&]{pool.tryExternal(view,source,signal,packet);},"Mismatched readiness accepted");
    // An aliasing shared_ptr can be non-null without retaining anything.
    const std::shared_ptr<const void> empty(std::shared_ptr<int>{},packet.get());
    rejects([&]{pool.external(view,source,empty);},"Accepted an empty ownership group");
    rejects([&]{pool.tryExternal(view,source,source.ready,empty);},"Queried without a retained owner");
    ensure(g.resources().empty(),"Empty ownership group changed the graph");
    auto frameRoot=g.external("Frame root",view,source);
    ensure(g.external("Same frame root",view,source).index==frameRoot.index,"Frame root duplicated");
    rejects([&]{borrow(pool,packet);},"A frame-owned root changed its retirement protocol");
    pool.cancel();
    pool.begin(g,0);
    auto id=borrow(pool,packet);
    rejects([&]{g.external("Unpinned alias",view,source);},"Bypassed pooled lease comparison");
    ensure(ready(pool,packet).value().index==id.index,"Ready consumer duplicated the pool root");
    {
        // A matching address or control block alone proves nothing.
        std::shared_ptr<const void> foreign(std::make_shared<int>(),packet.get());
        std::shared_ptr<const void> other(packet,&packet->timeline);
        rejects([&]{pool.external(view,source,foreign);},"Same address hid a different lease");
        rejects([&]{pool.tryExternal(view,source,source.ready,other);},"Different object in same lease reused");
        ensure(foreign.use_count()==1&&packet.use_count()==3,"Rejected aliases retained");
    }
    auto conflict=[&](BufferView b,Producer p){
        rejects([&]{pool.external(b,p,packet,"Conflict");},"Conflicting root reused");
        ensure(g.resources().size()==1,"Conflicting root had a side effect");
    };
    wrong=source;++wrong.origin;conflict(view,wrong);
    wrong=source;++wrong.generation;conflict(view,wrong);
    wrong=source;++wrong.version;conflict(view,wrong);
    wrong=source;++wrong.ready.value;conflict(view,wrong);
    wrong=source;wrong.writes.stages=VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;conflict(view,wrong);
    wrong=source;wrong.writes.access=VK_ACCESS_2_MEMORY_WRITE_BIT;conflict(view,wrong);
    auto different=view;++different.identity;conflict(different,source);
    different=view;different.usage^=VK_BUFFER_USAGE_TRANSFER_SRC_BIT;conflict(different,source);
    different=view;different.offset-=4;conflict(different,source);
    different=view;different.bytes-=4;conflict(different,source);
    const auto derived=g.resolve({id,Use::StorageRead,4,8});
    ensure(derived.handle==view.handle&&derived.offset==view.offset+4&&
           derived.bytes==8&&derived.identity==view.identity,"Incorrect native subrange");
    rejects([&]{g.resolve({id,Use::StorageRead,12,8});},"Oversized native subrange");
    ensure(packet.use_count()==2,"Conflict or repeated request leaked a pin");
    pool.cancel();
    ensure(packet.use_count()==1,"Cancellation did not release exactly one pin");
    rejects([&]{g.resource(id);},"Cancelled root survived reset");
}

// Two logical devices on the same adapter still do not share handles.
// Reject the claim before querying a timeline belonging to the other device.
void rejectForeignDevice(Device& device){
    Device another;
    another.init({},true,UINT32_MAX,14);
    {
        Writer writer(another,37);
        auto foreign=writer.publish(11);
        writer.finish();
        Graph graph(device.graphQueue());
        Resources pool(device,1);
        pool.begin(graph,0);
        rejects([&]{ready(pool,foreign);},"Polled a foreign logical device");
        rejects([&]{borrow(pool,foreign);},"Imported a foreign logical device");
        ensure(graph.resources().empty()&&foreign.use_count()==1,"Pinned a foreign allocation");
        pool.cancel();
    }
    another.destroy();
    ensure(!another.validationErrors&&!another.validationWarnings,"Foreign device validation diagnostics");
}

void interrupted(Device& device){
    Writer writer(device,55);
    auto packet=writer.publish(77);
    writer.finish();
    Frame f(device);
    {
        Resources reader(device,1);
        reader.begin(f.graph,0);
        (void)reader.readback(borrow(reader,packet),4);
        f.record();
    }
    rejects([&]{f.graph.compile();},"Recompiled a destroyed pool's dangling resources");
    TimelinePoint notIssued{};
    ensure(device.submit({"orphan",f.cmd,&f.graph},notIssued)==VK_ERROR_INITIALIZATION_FAILED&&!notIssued,
           "Accepted a destroyed pool's recorded commands");
    f.graph.reset();

    Resources a(device,1),b(device,1);
    auto both=[&]{
        a.begin(f.graph,0);b.begin(f.graph,0);
        auto id=borrow(a,packet);
        std::shared_ptr<const void> other(std::make_shared<int>(),packet.get());
        rejects([&]{b.external(packet->view(),packet->from,other);},"Second pool hid a foreign owner");
        auto alias=ready(b,packet).value();
        ensure(alias.index==id.index&&alias.epoch==id.epoch&&borrow(b,packet).index==id.index&&
               f.graph.resources().size()==1&&packet.use_count()==3&&other.use_count()==1,
               "Expected one root and one pin in each acquiring pool");
        return std::pair{id,alias};
    };
    auto discarded=both();
    a.cancel();
    ensure(f.graph.resources().empty()&&packet.use_count()==2,"Cancellation released another pool's pin");
    rejects([&]{f.graph.resource(discarded.second);},"Alias survived cancellation");
    // A late cancellation for the old recording cannot discard the
    // lease registry of a newer recording in the same graph object.
    a.begin(f.graph,0);
    auto replacement=borrow(a,packet);
    b.cancel();
    ensure(replacement.epoch!=discarded.first.epoch&&ready(a,packet).value().index==replacement.index&&
           packet.use_count()==2,"A stale reader displaced a new lease");
    a.cancel();
    ensure(packet.use_count()==1,"Canceled slots did not each return one pin");

    auto [id,alias]=both();
    auto left=a.readback(id,4),right=b.readback(alias,4);
    // The first observer alone cannot finalize another pool's lease.
    QueueGate hold(device);
    try{
        f.submit(a,hold.handle);
        rejects([&]{f.graph.reset();},"Discarded one of two issued owners");
        b.cancel();
        f.graph.reset();
        ensure(!a.retire(0)&&!b.retire(0)&&packet.use_count()==3,"Released blocked readers");
    }catch(...){hold.signal();throw;}
    hold.signal();
    f.finish(a,0);
    ensure(packet.use_count()==2&&b.retire(0)&&packet.use_count()==1,
           "Each owner must release exactly its own pin");
    verify(a,left,77);verify(b,right,77);

    // Destroy only the graph between a successful queue submit and any
    // notification. No metadata can be reconstructed. The actual reader
    // must nevertheless survive until its exact completion point.
    Frame command(device);
    auto graph=std::make_unique<Graph>(device.graphQueue());
    a.begin(*graph,0);
    auto result=a.readback(borrow(a,packet),4);
    std::weak_ptr<const Packet> pinned=packet;
    packet.reset();
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool=device.temporary;alloc.commandBufferCount=1;
    STUDIO_VK(vkAllocateCommandBuffers(device.dev,&alloc,&command.cmd));
    VkCommandBufferBeginInfo start{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    STUDIO_VK(vkBeginCommandBuffer(command.cmd,&start));
    graph->record(command.cmd);
    STUDIO_VK(vkEndCommandBuffer(command.cmd));
    QueueGate gate(device);
    QueueBatch batch{"interrupted",command.cmd,graph.get()};
    batch.wait.semaphore=gate.handle;batch.wait.value=1;
    batch.wait.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    STUDIO_VK(device.submit(batch,command.point,command.fence));
    command.pending=true;
    try{
        graph.reset();
        a.cancel();
        ensure(!pinned.expired()&&!a.retire(0),"Lost an unacknowledged submission");
        rejects([&]{a.begin(f.graph,0);},"Orphan restored unknown resource state");
    }catch(...){gate.signal();throw;}
    gate.signal();
    command.finish(a,0);
    verify(a,result,77);
    ensure(pinned.expired(),"Lost submission never retired");
    rejects([&]{a.begin(f.graph,0);},"Reused a pool with unknown resource state");
    std::printf("interrupted destroyed_before=1 partial_ack=1 destroyed_after=1 shared_pools=2 canceled_pins=2 retired_pins=2\n");
}

void exercise(Device& device){
    const bool split=device.producerQueue()!=device.queue;
    ensure(split==(&device.queueMutex!=&device.producerMutex()),"Producer mutex disagrees with actual queue");
    Writer a(device,37),b(device,38);
    auto first=a.publish(11),independent=b.publish(44);
    a.finish();b.finish();
    negative(device,first);
    Pipeline pipeline(device.dev,device.props.limits,Module{shader,"consume",{64,1,1},access,sizeof(words)});
    Resources pool(device,1);
    auto output=pool.buffer(8,usage);
    Publications publications;
    const auto values=publications.declare("producer.values","packet.u32",4);
    const auto reference=publications.declare("producer.reference","packet.u32",4);
    const auto input=publications.resolve("producer.values","packet.u32");
    std::optional<Dispatch> dispatch;
    Frame frame(device);
    auto& graph=frame.graph;
    auto begin=[&]{graph.reset();pool.begin(graph,0);};
    Lease second;
    for(unsigned turn=0;turn<3;++turn){
        // Use the same graph shape while handles and timeline values change.
        // Only turn zero blocks a future version on the other queue.
        std::optional<Deferred> block;
        if(!turn){
            block.emplace(device,a);
            second=a.publish(22,block->gate.handle);
        }
        begin();
        if(!turn)ensure(!ready(pool,second)&&graph.resources().empty(),"Pending poll imported future data");
        const auto& current=turn?second:first;
        auto id=ready(pool,current).value();
        auto distinct=borrow(pool,independent);
        (void)borrow(pool,turn?first:second); // Unused, including the delayed version.
        auto alias=borrow(pool,current);
        ensure(alias.index==id.index&&graph.resources().size()==3,"Imported a duplicate root");
        auto describe=[](Id root,const Producer& from)->Publication{
            return {root,{from.origin,from.generation,from.version},{8,4,2}};
        };
        rejects([&]{publications.publish(graph,values,describe(id,independent->from));},
                "A publication from another owner matched the slot");
        publications.publish(graph,values,describe(id,current->from));
        publications.publish(graph,reference,describe(distinct,independent->from));
        const auto& bound=publications.read(graph,input);
        const auto& separate=publications.read(graph,reference);
        ensure(bound.rows.count==words[0]&&bound.version.sequence==current->from.version,
               "The authored row view or content version changed");
        const std::array ports{Binding{bound.id,Use::StorageRead},Binding{pool.bind(output),Use::StorageWrite}};
        if(!dispatch)dispatch.emplace(pipeline,graph,ports,words,Groups{1,1,1},&pool);
        else ensure(dispatch->rebind(graph,ports,pool)==unsigned(turn==1),"Stale or redundant descriptor update");
        dispatch->add(graph,"Consume producer output");
        auto calculated=pool.readback(ports[1].resource);
        auto echo=pool.readback(alias,4,bound.rows.firstByte);
        auto other=pool.readback(separate.id,4,separate.rows.firstByte);
        frame.record();
        ensure(graph.dependencies().size()==(split?2:0),"Expected one wait per active foreign timeline");
        dependency(graph,current,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT);
        dependency(graph,independent,VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT);
        if(split&&!turn){
            QueueBatch invalid{"bad-alias",frame.cmd,&graph};
            invalid.signal.semaphore=current->from.ready.timeline;
            invalid.signal.value=99;
            invalid.signal.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            TimelinePoint rejected{};
            const auto latest=device.latest();
            ensure(device.submit(invalid,rejected)==VK_ERROR_INITIALIZATION_FAILED&&!rejected&&
                   device.latest()==latest&&!graph.completion(),"Invalid submission published a result");
        }
        frame.submitRecorded(pool);
        if(!turn){
            const auto status=device.wait(frame.point,split?timeout:0);
            ensure((status==VK_SUCCESS||(!split&&status==VK_TIMEOUT))&&
                   second->from.ready.query(device.dev)==VK_NOT_READY,"Unused future version blocked the active peer");
            block->release();
        }
        frame.finish(pool,0);
        const auto source=turn?22u:11u;
        verify(pool,calculated,((source^words[2])*1664525u)+words[3],2);
        verify(pool,echo,source);verify(pool,other,44);
    }
    ensure(graph.stats().cacheHits==2,"A rotating signal invalidated the compiled graph");
    {
        Deferred block(device,a);
        auto third=a.publish(33,block.gate.handle);
        begin();
        // Reverse declaration order must not lower the selected timeline value.
        auto late=pool.readback(borrow(pool,third),4);
        auto early=pool.readback(borrow(pool,second),4);
        frame.submit(pool);
        ensure(graph.dependencies().size()==size_t(split),"Duplicate waits on one timeline");
        dependency(graph,third,VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT);
        ensure(device.wait(frame.point,0)==VK_TIMEOUT&&!pool.retire(0),"Reader missed a pending dependency");
        block.release();
        frame.finish(pool,0);
        verify(pool,early,22);verify(pool,late,33);
    }
    {
        // Cancellation is not allowed to release an already submitted root.
        QueueGate gate(device);
        std::weak_ptr<const Packet> observed=first;
        begin();
        auto last=pool.readback(borrow(pool,first),4);
        first.reset();
        struct Rollback {
            Resources& pool;
            void submitted(TimelinePoint){pool.cancel();}
        } interrupted{pool};
        bool held=false;
        try{
            frame.submit(interrupted,gate.handle);
            held=!observed.expired()&&!pool.retire(0);
        }catch(...){gate.signal();throw;}
        gate.signal();
        ensure(held,"Rollback released submitted input");
        frame.finish(pool,0);
        verify(pool,last,11);
        ensure(observed.expired(),"Retired consumer retained the lease");
    }
    const auto& stats=pool.stats();
    ensure(frame.submissions==5&&!stats.uploadBytes&&!stats.copiedBytes&&stats.readbackBytes==60,
           "Unexpected staging, copy or submit");
    std::printf("peer split=%u publishers=2 releases=4 readers=5 cache_hits=2 verifies=60 uploads=0 copies=0\n",
                unsigned(split));
}
}
int main()try{
    for(bool request:{false,true}){
        studio::Device d;
        d.init({},true,UINT32_MAX,14,false,request);
        uint32_t count=0;
        vkGetPhysicalDeviceQueueFamilyProperties(d.gpu,&count,nullptr);
        std::vector<VkQueueFamilyProperties> props(count);
        vkGetPhysicalDeviceQueueFamilyProperties(d.gpu,&count,props.data());
        const bool available=props.at(d.family).queueCount>=2;
        studio::ensure(bool(d.graphQueue().peer)==(request&&available),"Failed queue selection");
        if(request&&!available)std::printf("peer unavailable, checking fallback only\n");
        if(request)rejectForeignDevice(d);
        exercise(d);
        interrupted(d);
        d.destroy();
        studio::ensure(!d.validationErrors&&!d.validationWarnings,"Queue transfer validation diagnostics");
    }
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Peer test failed %s\n",e.what());return 1;
}
