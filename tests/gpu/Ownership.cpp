// Two independent logical devices. Every transfer crosses an NT handle
// boundary and matching release/acquire operations on the same adapter.
#include "ExternalWriter.hpp"
#include "TestFrame.hpp"
#include <array>
#include <cstdio>
#include <cstring>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::test;
using interop::SharedBuffer;
constexpr uint64_t timeout=5'000'000'000;
using Payload=std::array<uint32_t,64>;

// The same resource shape may switch between an ordinary local lease and
// exclusive external ownership across reload. Compile both permutations.
void plan(Device& device,const std::shared_ptr<SharedBuffer>& link){
    Resources pool(device,1);
    Graph graph(device.graphQueue());
    auto local=link->publish({8,1,1},1);
    local.external=nullptr;local.queue=graph.queue();local.ready={};
    for(bool imported:{false,true,true,false}){
        graph.reset();pool.begin(graph,0);
        auto id=pool.external(link->view(),imported?link->publish({8,1,1},1):local,link);
        auto none=[](VkCommandBuffer){};
        graph.task("first",Kind::Compute,{{id,Use::StorageRead,8,16}},none);
        graph.task("last",Kind::Copy,{{id,Use::CopySrc,64,16}},none);
        graph.compile();
        auto head=graph.barriersBefore(0),tail=graph.finalBarriers();
        if(imported){
            constexpr auto all=VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
            ensure(head.size()==1&&head.front().ownership==Ownership::Acquire&&
                   head.front().dst.memory.stages==all&&graph.barriersBefore(1).empty()&&
                   tail.size()==1&&tail.front().ownership==Ownership::Release&&
                   tail.front().src.memory.stages==all&&tail.front().bytes.bytes==link->view().bytes,
                   "Mixed readers lost a stage, the final release or the matching range");
        }else ensure(tail.empty()&&!graph.synchronization().acquires,"Cached a foreign release for a local buffer");
        pool.cancel();
    }
    ensure(graph.stats().cacheHits==2&&graph.stats().compilations==2,"Wrong ownership cache key");
}

// Alternate two binary sets alongside one real imported timeline and one
// external return. Shrink back through the single-operation fast path.
struct BinarySets {
    Device& d;
    std::array<VkSemaphoreSubmitInfo,9> channels[2]{};
    void init(){
        VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for(auto& list:channels)for(auto& op:list){
            op.sType=VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
            op.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            STUDIO_VK(vkCreateSemaphore(d.dev,&info,nullptr,&op.semaphore));
        }
    }
    ~BinarySets(){
        for(auto& list:channels)for(auto& op:list)
            if(op.semaphore)vkDestroySemaphore(d.dev,op.semaphore,nullptr);
    }
};

void exercise(Device& from,Device& to){
    ExternalWriter writer(from,sizeof(Payload)),idle(from,sizeof(Payload));
    const auto& src=writer.link;
    auto import=[&](const auto& value){
        return SharedBuffer::receive(to,value,src->exportHandles());
    };
    for(int i=0;i<4;++i){
        auto invalid=src->description();
        if(i==0)invalid.deviceUUID[1]^=1;
        if(i==1)invalid.driverUUID[3]^=1;
        if(i==2)invalid.allocationBytes+=4;
        if(i==3)invalid.memoryTypeIndex=32;
        bool rejected=false;
        try{import(invalid);}
        catch(const std::runtime_error& e){
            const auto why=i<2?"different device or driver":"Mismatched shared allocation";
            rejected=std::strstr(e.what(),why);
        }
        ensure(rejected,"Mismatched external allocation accepted");
    }
    auto link=import(src->description());
    plan(to,link);
    auto unready=SharedBuffer::receive(to,idle.link->description(),idle.link->exportHandles());
    Resources pool(to,1),rival(to,1);
    auto sink=pool.buffer(8,VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    BinarySets binary{to};
    binary.init();
    constexpr unsigned widths[]={9,9,9,9,2,2,1,1,0};
    std::span<const VkSemaphoreSubmitInfo> prior;
    Frame frame(to),race(to);
    auto& graph=frame.graph;
    const auto view=link->view();
    auto cold=link->publish({77,3,1},1);
    pool.begin(graph,0);
    ensure(!pool.tryExternal(view,cold,cold.ready,link)&&graph.resources().empty(),
           "A future point became visible");
    rejects([&]{graph.external("not pinned",view,cold);},"Imported without a pin");
    auto bad=cold;bad.queue=from.graphQueue();
    rejects([&]{pool.external(view,bad,link);},"Accepted a foreign raw queue");
    auto shortView=view;shortView.bytes-=4;
    rejects([&]{pool.external(shortView,cold,link);},"Acquired a different range from the release");
    pool.cancel();

    constexpr unsigned count=24;
    for(uint32_t i=0;i<count;++i){
        const uint64_t value=3*i+2;
        Payload payload{};
        for(uint32_t n=0;n<payload.size();++n)payload[n]=0x300u+0x10000u*i+n;
        writer.send(std::as_bytes(std::span(payload)),value);
        const auto source=link->publish({77,3,i+1},value);
        const auto future=unready->publish({88,2,1},1);
        graph.reset();
        pool.begin(graph,0);
        if(i==0){
            // The producer skipped point 1. Its payload is already version 2.
            // Reading it as version 1 would signal an incorrect ownership return.
            ensure(source.ready.wait(to.dev,5'000'000'000)==VK_SUCCESS,"Producer timeout");
            uint64_t observed{};
            ensure(!pool.tryExternal(view,cold,cold.ready,link,"stale",&observed)&&observed==value&&
                   graph.resources().empty()&&!link->issued(),"Superseded version admitted");
        }
        auto root=pool.external(view,source,link,"update");
        ensure(root.index==pool.external(view,source,link,"alias").index,"Duplicate ownership transfer");
        auto unused=pool.external(unready->view(),future,unready,"future (unused)");
        auto head=pool.readback(root,4,4);
        auto tail=pool.readback(root,8,sizeof(Payload)-8);
        pool.copy(root,pool.bind(sink),8,0,0);
        frame.record();
        auto sync=graph.synchronization();
        auto waits=graph.dependencies(),signals=graph.returns();
        ensure(waits.size()==1&&waits[0].semaphore==source.ready.timeline&&waits[0].value==value&&
               waits[0].stageMask==VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT&&signals.size()==1&&
               signals[0].semaphore==link->returned(value).timeline&&signals[0].value==value&&
               signals[0].stageMask==VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT&&
               sync.acquires==1&&sync.releases==1&&graph.lifetimes()[unused.index].first==~0u,
               "Missing ownership transfer or dependency on an unused source");
        const auto life=graph.lifetimes()[root.index];
        auto check=[&](auto list,Ownership expected){
            unsigned seen=0;
            for(auto& edge:list)if(edge.id==root.index){
                ensure(edge.ownership==expected&&!edge.bytes.offset&&edge.bytes.bytes==sizeof(Payload),
                       "Ownership did not cover the complete released interval");
                ++seen;
            }
            ensure(seen==1,"Wrong first/last reader barrier placement");
        };
        check(graph.barriersBefore(life.first),Ownership::Acquire);
        check(life.last+1==graph.tasks().size()?graph.finalBarriers():graph.barriersBefore(life.last+1),
              Ownership::Release);

        // A second recorder took the same lease before either submitted.
        // Discarding it must not mint a return. Submitting it after the
        // first recorder committed must fail before reaching Vulkan.
        race.graph.reset();
        rival.begin(race.graph,0);
        (void)rival.readback(rival.external(view,source,link),4);
        if(i%3!=0)race.record();
        if(i%3==2)rival.cancel();
        if(!i){
            QueueBatch conflict{"alias",frame.cmd,&graph};
            conflict.signal=graph.returns().front();
            TimelinePoint point{};
            ensure(to.submit(conflict,point)==VK_ERROR_INITIALIZATION_FAILED&&!point&&
                   !graph.completion()&&!source.external->issued(),"Rejected batch mutated ownership");
            const auto before=to.latest();
            for(auto op:{waits.front(),signals.front()})for(bool asWait:{true,false}){
                op.value=0; // The handle alone must still conflict with the graph.
                QueueBatch overlap{"binary-graph-alias",frame.cmd,&graph};
                if(asWait)overlap.binaryWaits={&op,1};else overlap.binarySignals={&op,1};
                ensure(to.submit(overlap,point)==VK_ERROR_INITIALIZATION_FAILED&&!point&&to.latest()==before&&
                       !graph.completion()&&!source.external->issued(),"Binary operation reused a graph timeline");
            }
        }
        ensure(link->returned(value).query(to.dev)==VK_NOT_READY,"Unsubmitted version was returned");
        const auto width=i<std::size(widths)?widths[i]:0;
        auto next=std::span{binary.channels[i%2]}.first(width);
        frame.submitRecorded(pool,{},{},prior,next);
        prior=next;
        ensure(graph.completion().value==frame.point.value&&graph.dependencies().size()==1&&
               graph.returns().size()==1&&graph.returns().front().value==value,
               "Additional operations overwrote graph dependencies");
        if(i%3==0){
            rejects([&]{race.record();},"Recording accepted a version after its return");
            ensure(!race.graph.recorded()&&race.graph.returns().empty(),"Failed recording exported a signal");
            rival.cancel();
        }else if(i%3==1){
            TimelinePoint point{};
            ensure(to.submit({"duplicate",race.cmd,&race.graph},point)==VK_ERROR_INITIALIZATION_FAILED&&!point,
                   "A second recorder reused exclusive ownership");
            rival.cancel();
        }
        frame.finish(pool,0);
        STUDIO_VK(src->returned(value).wait(from.dev,timeout));
        auto a=pool.read(head),b=pool.read(tail);
        ensure(a.size()==4&&b.size()==8&&!std::memcmp(a.data(),payload.data()+1,4)&&
               !std::memcmp(b.data(),payload.data()+payload.size()-2,8),"Stale or incorrect external payload");
        ensure(source.external->issued()==value&&unready->returned(1).query(to.dev)==VK_NOT_READY,
               "An unread publication changed ownership");
    }
    writer.finish();
    ensure(graph.stats().cacheHits>=count-1,"Changing signal values recompiled the task graph");
    std::printf("external_device passes=%u returned=%u cache_hits=%llu verified_bytes=%u unused=0 aliases=1\n",
                count,count,graph.stats().cacheHits,count*12);
}
}
int main()try{
    studio::Device from,to;
    from.init({},true,UINT32_MAX,14);
    to.init({},true,UINT32_MAX,14);
    const bool supported=SharedBuffer::supported(from)&&SharedBuffer::supported(to);
    if(supported)exercise(from,to);
    to.destroy();from.destroy();
    studio::ensure(!from.validationErrors&&!from.validationWarnings&&!to.validationErrors&&!to.validationWarnings,
                   "Vulkan diagnostics in shared buffer test");
    if(!supported)std::puts("No compatible NT memory and timeline support");
    return supported?0:77;
}catch(const std::exception& e){
    std::fprintf(stderr,"Ownership: %s\n",e.what());
    return 1;
}
