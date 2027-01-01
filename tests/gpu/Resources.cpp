#include "TestFrame.hpp"
#include "QueueGate.hpp"
#include "gpu/graph/Transfers.hpp"
#include "gpu/Allocations.hpp"
#include "bridge/compute/Execution.hpp"
#include <array>
#include <vulkan/utility/vk_format_utils.h>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <thread>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::test;
constexpr auto usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
constexpr uint32_t sentinel=0xabcd4321;
void readbackBindings(Device& d){
    constexpr auto modes=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    constexpr auto download=VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    constexpr VkDeviceSize capacity=256,bytes=3*2*2*sizeof(uint32_t);
    constexpr uint32_t first=0x3377aa44,second=0x55112288;
    auto a=d.image({3,2},VK_FORMAT_R32_UINT,modes,2);
    auto b=d.image({3,2},VK_FORMAT_R32_UINT,modes,2);
    auto left=d.buffer(capacity,download,true,true),right=d.buffer(capacity,download,true,true);
    auto small=d.buffer(4,download,true,true),unmapped=d.buffer(capacity,download);
    const auto original=small.identity;
    std::array<uint32_t,capacity/4> marker{};
    marker.fill(sentinel);
    Resources pool(d,1);
    Frame frame(d);
    auto& g=frame.graph;
    for(bool swapSource:{true,false}){
        left.write(marker.data(),capacity);right.write(marker.data(),capacity);
        g.reset();pool.begin(g,0);
        const auto primary=gpu::bind(g,"Primary",a),side=gpu::bind(g,"Side",b);
        VkClearColorValue value{};
        value.uint32[0]=first;pool.clearColor(primary,value);
        value.uint32[0]=second;pool.clearColor(side,value);
        // Both images are valid transfer sources before either read.
        g.task("Readable",Kind::Copy,{{primary,Use::CopySrc},{side,Use::CopySrc}},[](VkCommandBuffer){});
        const auto bound=gpu::bind(g,"Already declared",small);
        const auto start=uint32_t(g.tasks().size());
        rejects([&]{readPixels(g,d,primary,small,"Grow");},"Replaced a referenced destination");
        rejects([&]{readPixels(g,d,primary,unmapped,"Unmapped");},"Unmapped readback");
        rejects([&]{readPixels(g,d,bound,right,"Non-image");},"Buffer as image");
        ensure(small.identity==original&&g.tasks().size()==start,"Rejected readback changed the graph");
        ensure(readPixels(g,d,primary,left,"Read primary")==bytes,"Wrong primary size");
        ensure(readPixels(g,d,side,right,"Read side")==bytes,"Wrong side size");
        // Keep every allocation and layout cell live. Changing a C++
        // wrapper after declaration must not redirect the recorded copy.
        if(swapSource)std::swap(a,b);else std::swap(left,right);
        g.compile();
        for(uint32_t i:{start,start+2}){
            const auto target=g.bindings(g.tasks()[i])[1].resource;
            const auto host=g.barriersBefore(i+1);
            ensure(g.resource(target).buffer.bytes==bytes&&host.size()==1&&host[0].id==target.index&&
                   host[0].bytes.offset==0&&host[0].bytes.bytes==bytes&&
                   host[0].dst.memory.access==VK_ACCESS_2_HOST_READ_BIT,"Exposed stale readback capacity");
        }
        frame.submit(pool);frame.finish(pool,0);
        left.invalidate();right.invalidate();
        auto* l=static_cast<const uint32_t*>(left.mapped);
        auto* r=static_cast<const uint32_t*>(right.mapped);
        if(!swapSource)std::swap(l,r);
        for(size_t i=0;i<marker.size();++i)
            ensure(l[i]==(i<bytes/4?first:sentinel)&&r[i]==(i<bytes/4?second:sentinel),"Readback drift or stale tail");
    }
    std::printf("readback_swaps=2 active_bytes=%llu capacity=%llu\n",uint64_t(bytes),uint64_t(capacity));
}
void physicalUsage(Device& d){
    const auto queueInfo=d.graphQueue();
    ensure(!d.raySupport&&!queueInfo.accelerationStructure&&!queueInfo.rayQuery&&!queueInfo.rayTracingPipeline,
           "Default device enabled optional tracing");
    Resources pool(d,1);
    rejects([&]{pool.buffer(128,bufferUsage(Use::BuildInput));},"Missing address storage admission guard");
    rejects([&]{d.buffer(128,VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR);},"Inactive AS storage accepted");
    Graph g(queue(d));
    Buffer source=d.buffer(128,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,true);
    Buffer moved=std::move(source);
    ensure(!source.usage&&moved.usage==VK_BUFFER_USAGE_TRANSFER_SRC_BIT,"Usage lost during buffer move");
    auto id=studio::gpu::bind(g,"Transfer-only",moved,Owner::Upload);
    rejects([&]{g.resolve({id,Use::StorageRead});},"Missing physical SSBO flag");
    rejects([&]{g.resolve({id,Use::Indirect});},"Missing physical indirect flag");
    rejects([&]{moved.invalidate(64,65);},"Overlarge invalidation");
    rejects([&]{moved.invalidate(128);},"Invalidation after last byte");
    auto image=d.image({8,8},VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    auto layer=studio::gpu::bind(g,"Transfer-only image",image);
    rejects([&]{g.imageRange({layer,Use::Sample});},"Missing physical sampled image flag");
}
void initial(Device& device){
    Frame frame(device);auto& graph=frame.graph;
    Resources pool(device,1);
    auto x=pool.buffer(256,usage);
    pool.begin(graph,0);
    auto id=pool.bind(x);
    pool.fill(id,sentinel);
    const std::array<uint32_t,4> words{9,8,7,6};
    pool.upload(id,std::as_bytes(std::span(words)),32);
    pool.copy(id,id,16,32,96);
    auto ticket=pool.readback(id);
    rejects([&]{pool.read(ticket);},"Read before publication");
    frame.submit(pool);
    rejects([&]{pool.read(ticket);},"Read before retirement");
    frame.finish(pool,0);
    auto data=pool.read(ticket);
    std::array<uint32_t,64> values{};
    ensure(data.size()==sizeof(values),"Unexpected readback length");
    std::memcpy(values.data(),data.data(),data.size());
    for(size_t i=0;i<values.size();++i){
        auto expected=(i>=8&&i<12)||(i>=24&&i<28)?words[i%4]:sentinel;
        ensure(values[i]==expected,"Incorrect copy or out-of-range write");
    }
    ensure(graph.stats().bufferBarriers==6&&graph.stats().coalesced==2&&pool.stats().allocatedBytes,
           "Byte barrier coalescing or allocation statistics");
}
void expect(std::span<const std::byte> bytes,uint32_t value,size_t count){
    ensure(bytes.size()==count*4,"Incorrect readback size");
    for(size_t offset=0;offset<bytes.size();offset+=4){
        uint32_t word{};
        std::memcpy(&word,bytes.data()+offset,4);
        ensure(word==value,"GPU retained the wrong word");
    }
}
// Both pools use slot zero and the same command buffer. Their entry
// ordinals and graph generation coincide, but staging ownership does not.
void readTickets(Device& d){
    Resources left(d,1),right(d,1);
    Frame frame(d);
    auto& graph=frame.graph;
    constexpr auto flags=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    const auto values=left.buffer(16,usage);
    const auto pixels=right.image({2,2},VK_FORMAT_R32_UINT,flags);
    auto declare=[&]{
        left.begin(graph,0);
        const auto id=left.bind(values);
        left.fill(id,11);
        return left.readback(id);
    };
    auto canceled=declare();
    rejects([&]{left.tryRead(canceled);},"Polled an unsubmitted readback");
    left.cancel();
    rejects([&]{left.tryRead(canceled);},"Polled a canceled readback");
    auto old=declare();
    frame.submit(left);frame.finish(left,0);
    expect(left.tryRead(old).value(),11,4);
    graph.reset();

    const auto buffer=declare();
    right.begin(graph,0);
    const auto image=right.bind(pixels);
    VkClearColorValue color{};
    color.uint32[0]=22;
    right.clearColor(image,color);
    const auto texels=right.readImage({image});
    ensure(buffer.slot==texels.slot&&buffer.generation==texels.generation&&buffer.entry==texels.entry&&
           buffer.allocation&&texels.allocation&&buffer.allocation!=texels.allocation&&
           buffer.allocation==old.allocation&&buffer.generation!=old.generation,"No staging reuse or ticket overlap");
    // This lease is a witness for the second pool's retirement. A rejected
    // foreign poll must not release it even after the shared fence signals.
    auto source=std::make_shared<Buffer>(d.buffer(16,usage,true));
    const std::array<uint32_t,4> words{33,33,33,33};
    source->write(words.data(),sizeof(words));
    auto ext=right.external({source->handle,0,16,usage},{queue(d),
        {VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_WRITE_BIT},1},source);
    const auto extra=right.readback(ext);
    std::weak_ptr<Buffer> pin=source;
    source.reset();
    QueueGate gate(d);
    try{
        frame.submit(left,gate.handle);
        right.submitted(frame.point);
        rejects([&]{right.tryRead(buffer);},"Foreign pending ticket accepted");
        rejects([&]{left.tryRead(old);},"Earlier generation polled a reused allocation");
        ensure(!left.tryRead(buffer)&&!right.tryRead(texels)&&!pin.expired(),"Read or released a blocked slot");
        rejects([&]{right.read(texels);},"Strict read accepted a pending operation");
    }catch(...){gate.signal();throw;}
    gate.signal();
    // Bounded loop only for this test. A runtime consumer polls once.
    const auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(!left.tryRead(buffer)){
        ensure(std::chrono::steady_clock::now()<limit,"GPU readback never became available");
        std::this_thread::yield();
    }
    expect(left.read(buffer),11,4);
    rejects([&]{right.tryRead(buffer);},"Foreign ticket retired another pool");
    ensure(!pin.expired(),"Rejected ticket released an external lease");
    expect(right.tryRead(texels).value(),22,4);
    ensure(pin.expired(),"Successful poll did not retire its external lease");
    expect(right.tryRead(extra).value(),33,4);
    expect(right.read(texels),22,4);
    rejects([&]{right.read(buffer);},"Read a buffer ticket as an image");
    rejects([&]{left.read(texels);},"Read an image ticket as a buffer");
    rejects([&]{left.tryRead(canceled);},"Canceled ticket became readable");
    auto other=texels;
    other.entry=extra.entry;
    rejects([&]{right.tryRead(other);},"Mismatched staging entry");
    ensure(frame.submissions==2&&left.stats().readbackBytes==32&&right.stats().readbackBytes==32,
           "Unexpected readback work");
    std::puts("readback pools=2 submissions=2 verified=64 foreign_rejected=1");
}
void inflight(Device& d){
    Frame a(d),b(d);
    Resources pool(d,2);
    rejects([&]{pool.buffer(0,usage);},"Empty allocation");
    rejects([&]{pool.buffer(UINT64_MAX-1,usage);},"Over device limit");
    const auto slot=pool.buffer(16,usage);
    const auto fixed=pool.buffer(16,usage,Owner::Static);
    const auto kept=pool.buffer(32,usage,Owner::Persistent);
    const auto history=pool.buffer(16,usage,Owner::History);
    std::array<uint32_t,4> words{8,8,8,8};
    auto data=std::as_bytes(std::span(words));
    auto imported=std::make_shared<Buffer>(d.buffer(16,usage,true));
    imported->write(words.data(),16);
    std::weak_ptr<Buffer> lease=imported;
    pool.begin(a.graph,0);
    auto ext=pool.external({imported->handle,0,16,usage},
        {queue(d),{VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_WRITE_BIT},1,4},imported,"Borrowed input");
    imported.reset();
    auto first=pool.bind(slot),immutable=pool.bind(fixed),persist=pool.bind(kept);
    ensure(pool.needsInitialization(fixed)&&pool.needsInitialization(kept),"Missing first initialization");
    pool.upload(immutable,data);
    pool.copy(ext,persist,16,0,16);
    pool.fill(pool.bind(history),42);
    pool.fill(first,12);
    auto old=pool.readback(first);
    rejects([&]{pool.grow(slot,64);},"Active growth");
    QueueGate gate(d);
    ReadTicket larger{},statics{},state{},previous{};
    try{
        a.submit(pool,gate.handle);
        ensure(!pool.retire(0)&&!lease.expired(),"Early slot release");
        rejects([&]{pool.begin(b.graph,0,a.point);},"Reused blocked slot");
        rejects([&]{pool.begin(b.graph,0,{a.point.timeline,a.point.value+1});},"Wrong slot point");
        rejects([&]{pool.grow(kept,64);},"Implicitly discarding persistent bytes");
        ensure(pool.grow(slot,64)&&!pool.grow(slot,32),"Capacity growth");
        pool.begin(b.graph,1);
        ensure(!pool.needsInitialization(fixed)&&!pool.needsInitialization(kept),"Lost cross-frame content");
        auto second=pool.bind(slot);
        auto view=b.graph.resolve({second,Use::CopyDst});
        ensure(view.bytes==64&&view.handle!=a.graph.resource(first).buffer.handle,"Premature storage reuse");
        pool.fill(second,35);
        larger=pool.readback(second);
        const auto stable=b.graph.resource(pool.bind(fixed)).buffer.identity;
        ensure(view.identity && view.identity!=a.graph.resource(first).buffer.identity &&
               stable && stable==a.graph.resource(immutable).buffer.identity,"Wrong pooled buffer allocation lifetime");
        statics=pool.readback(pool.bind(fixed));
        state=pool.readback(pool.bind(kept),16,16);
        previous=pool.readback(pool.bind(history));
        pool.fill(pool.bind(history),43);
        b.submit(pool);
    }catch(...){gate.signal();throw;}
    gate.signal();
    b.finish(pool,1);
    expect(pool.read(larger),35,16);
    expect(pool.read(statics),8,4);
    expect(pool.read(state),8,4);
    expect(pool.read(previous),42,4);
    ensure(!lease.expired(),"Lease escaped its slot before retirement");
    a.finish(pool,0);
    ensure(lease.expired(),"Lease survived retirement");
    expect(pool.read(old),12,4);

    a.graph.reset();pool.begin(a.graph,0);
    rejects([&]{pool.read(old);},"Stale ticket after reacquisition");
    auto grown=pool.bind(slot);
    pool.fill(grown,52);
    auto latest=pool.readback(grown),latestHistory=pool.readback(pool.bind(history));
    a.submit(pool);a.finish(pool,0);
    expect(pool.read(latest),52,16);
    expect(pool.read(latestHistory),43,4);
    ensure(pool.stats().growths>=2&&pool.stats().peakBytes>=pool.stats().allocatedBytes,"Growth accounting");

    a.graph.reset();pool.begin(a.graph,0);
    pool.upload(pool.bind(fixed),data);
    rejects([&]{a.graph.compile();},"Immutable buffer overwritten");
    pool.cancel();
    pool.begin(a.graph,0);
    pool.readback(pool.bind(kept),16,0);
    rejects([&]{a.graph.compile();},"Uninitialized persistent prefix");
    pool.cancel();
    pool.begin(a.graph,0);
    auto rollback=pool.bind(kept);
    pool.fill(rollback,5);
    a.record();
    pool.cancel();
    pool.begin(a.graph,0);
    pool.readback(pool.bind(kept),16,0);
    rejects([&]{a.graph.compile();},"Canceled recording published data");
    pool.cancel();
}
enum class Migration { Gated, Restore, DeferredRestore, RetainCommands };
void migrations(Device& d,Migration mode){
    const bool delayed=mode!=Migration::Restore;
    Frame origin(d),b(d),c(d);
    Resources pool(d,3);
    const auto x=pool.buffer(64,usage,Owner::Persistent);
    const auto history=pool.buffer(16,usage,Owner::History);
    const auto limited=pool.buffer(16,VK_BUFFER_USAGE_TRANSFER_DST_BIT,Owner::Persistent);
    const auto immutable=pool.buffer(16,usage,Owner::Static);
    const auto local=pool.buffer(16,usage);
    rejects([&]{pool.migrate(x,128);},"Migration outside a frame");
    pool.begin(origin.graph,0);
    rejects([&]{pool.migrate(x,128);},"Migration before initial allocation");
    auto first=pool.bind(x);
    auto original=origin.graph.resource(first).buffer.identity;
    pool.fill(first,11,0,16);
    pool.fill(first,22,48,16);
    pool.fill(pool.bind(history),33);
    pool.fill(pool.bind(limited),44);
    pool.fill(pool.bind(immutable),55);
    const auto saved=pool.readback(first,16);
    QueueGate gate(d);
    ReadTicket prior{},before{},after{},added{},last{},kept{};
    uint64_t finalIdentity{};
    try{
        if(!delayed)gate.signal();
        origin.submit(pool,gate.handle);
        rejects([&]{pool.grow(x,128);},"Shared growth must be explicit");
        pool.begin(b.graph,1);
        rejects([&]{pool.migrate(x,64);},"No capacity increase");
        rejects([&]{pool.migrate(x,UINT64_MAX);},"Oversized migration");
        rejects([&]{pool.migrate(limited,64);},"Did not request transfer source");
        rejects([&]{pool.migrate(immutable,64);},"Immutable buffer growth");
        rejects([&]{pool.migrate(local,64);},"Slot migration");
        auto middle=pool.migrate(x,128);
        auto second=b.graph.resource(middle).buffer;
        ensure(middle.index==pool.bind(x).index&&second.bytes==128&&second.identity!=original,
               "Unstable logical binding after migration");
        rejects([&]{pool.migrate(x,256);},"Second migration in same graph");
        auto nextHistory=pool.migrate(history,32);
        prior=pool.readback(nextHistory,16);
        pool.fill(nextHistory,66,16,16);
        pool.fill(middle,77,96,16);
        b.submit(pool);
        pool.begin(c.graph,2);
        auto largest=pool.migrate(x,256);
        finalIdentity=c.graph.resource(largest).buffer.identity;
        ensure(finalIdentity!=second.identity&&finalIdentity!=original,"Old migration allocation recycled");
        before=pool.readback(largest,16);
        after=pool.readback(largest,16,48);
        added=pool.readback(largest,16,96);
        pool.fill(largest,88,128,16);
        last=pool.readback(largest,16,128);
        kept=pool.readback(pool.bind(history),16,16);
        c.submit(pool);
        if(delayed)ensure(!pool.retire(0)&&!pool.retire(1)&&!pool.retire(2),"Premature migration retirement");
    }catch(...){if(delayed)gate.signal();throw;}
    if(delayed)gate.signal();
    const auto peak=pool.stats().allocatedBytes;
    c.finish(pool,2);
    const auto middle=pool.stats().allocatedBytes;
    b.finish(pool,1);
    origin.finish(pool,0);
    expect(pool.read(saved),11,4);expect(pool.read(prior),33,4);
    expect(pool.read(before),11,4);expect(pool.read(after),22,4);
    expect(pool.read(added),77,4);expect(pool.read(last),88,4);expect(pool.read(kept),66,4);
    const auto live=pool.stats().allocatedBytes;
    ensure(peak>middle&&middle>live&&pool.stats().peakBytes==peak&&pool.stats().migrations==3&&
           pool.stats().migratedBytes==96&&pool.stats().copiedBytes==96,"Migration lifetime or traffic");
    std::printf("migration delayed=%u submissions=%u allocations=%llu peak=%llu live=%llu copies=%llu bytes=%llu\n",
        unsigned(delayed),origin.submissions+b.submissions+c.submissions,pool.stats().allocations,peak,live,
        pool.stats().migrations,pool.stats().migratedBytes);
    // The gated run checks the three simultaneously pending migrations.
    // Repeat with resolved submissions for rollback and physical readback
    // reuse. Fence.cpp covers the layer's unresolved-fence diagnostic.
    if(mode==Migration::Gated)return;

    // Keep the original command buffer alive when investigating older
    // validation builds that dereference it while reporting an error.
    Frame retained(d);
    auto& a=mode==Migration::RetainCommands?retained:origin;

    a.graph.reset();pool.begin(a.graph,0);
    auto unsubmitted=pool.migrate(x,512);
    pool.fill(unsubmitted,99);
    a.record();pool.cancel();
    ensure(pool.stats().allocatedBytes==live&&pool.stats().migrations==3&&pool.stats().copiedBytes==96,
           "Canceled migration published or leaked");
    for(auto offset:{16,256}){
        pool.begin(a.graph,0);
        pool.readback(pool.migrate(x,512),16,offset);
        rejects([&]{a.graph.compile();},"Migration allowed read of a hole or new tail");
        pool.cancel();
    }
    pool.begin(a.graph,0);
    auto restored=pool.bind(x);
    auto view=a.graph.resource(restored).buffer;
    ensure(view.bytes==256&&view.identity==finalIdentity,"Migration rollback did not restore allocation");
    rejects([&]{pool.migrate(x,512);},"Existing graph binding invalidated");
    auto restoredTicket=pool.readback(restored,16);
    a.submit(pool);a.finish(pool,0);
    expect(pool.read(restoredTicket),11,4);
}
void retiredCopies(Device& d){
    // No unrelated submission stands between the two writes. The first
    // command stays alive so validation can report both accesses.
    Frame first(d),second(d);
    Resources pool(d,1);
    const auto slot=pool.buffer(64,usage,Owner::Slot,"Retired slot");
    const auto scratch=pool.buffer(64,usage,Owner::Transient,"Retired transient");
    const auto kept=pool.buffer(64,usage,Owner::Persistent,"Retired persistent");
    const auto previous=pool.buffer(64,usage,Owner::History,"Retired history");
    const std::array cases{slot,scratch,kept,previous};
    pool.begin(first.graph,0);
    uint32_t words[16]{};
    for(auto index:cases){
        auto id=pool.bind(index);
        pool.fill(id,11,0,32);
        pool.upload(id,std::as_bytes(std::span(words)).first(32),32);
    }
    first.submit(pool);
    first.finish(pool,0);
    pool.begin(second.graph,0);
    std::array<ReadTicket,4> copied{};
    for(uint32_t i=0;i<cases.size();++i){
        auto result=pool.bind(cases[i]);
        pool.fill(result,31+i);
        copied[i]=pool.readback(result);
    }
    second.submit(pool);
    second.finish(pool,0);
    const auto dependencies=second.graph.synchronization();
    // Persistent and History retain their producer. Slot and Transient
    // discard the old data. HOST_READ is a read, not a synthetic write.
    ensure(dependencies.writeAfterWrite==2&&dependencies.readAfterWrite==8&&
           !dependencies.unclassified,"Missing reuse or readback memory dependency");
    std::printf("retired policies=%zu raw=%u waw=%u buffers=%u\n",cases.size(),dependencies.readAfterWrite,
                dependencies.writeAfterWrite,dependencies.buffers);
    for(uint32_t i=0;i<cases.size();++i)expect(pool.read(copied[i]),31+i,16);
}
// A single device allocation hosts many disjoint pairs of imported views.
// Recording must resolve the absolute base again even when the plan is hot.
void rotatingWindows(Device& d){
    constexpr uint32_t windows=64,page=256,total=windows*page;
    auto ring=d.buffer(total,usage);
    Frame frame(d);auto& g=frame.graph;
    Resources p(d,1);
    p.begin(g,0);
    auto all=g.buffer("whole ring",{ring.handle,0,total,ring.usage,{},ring.identity});
    p.fill(all,sentinel);
    frame.submit(p);frame.finish(p,0);

    constexpr std::array<ByteRange,1> initialized{{{0,page/2}}};
    const auto plans=g.stats().compilations,hits=g.stats().cacheHits;
    for(uint32_t i=0;i<windows;++i){
        const auto window=(i*37)%windows;
        const auto offset=VkDeviceSize(window)*page;
        g.reset();p.begin(g,0);
        auto bindWindow=[&](const char* name,VkDeviceSize start){
            return g.buffer(name,{ring.handle,start,page/2,ring.usage,initialized,ring.identity},Owner::Persistent);
        };
        auto first=bindWindow("input",offset);
        rejects([&]{bindWindow("overlap",offset+page/2-1);},"Cached physical overlap");
        auto second=bindWindow("output",offset+page/2);
        const auto value=uint32_t(0x43210000u+window);
        p.fill(first,value,16,32);
        p.copy(first,second,32,16,48);
        const auto ticket=p.readback(second,32,48);
        frame.submit(p);frame.finish(p,0);
        expect(p.read(ticket),value,8);
    }
    const auto compiled=g.stats().compilations-plans,cached=g.stats().cacheHits-hits;
    ensure(compiled==1&&cached==windows-1,"Missed equivalent ring views");
    constexpr std::array<ByteRange,1> entire{{{0,total}}};
    g.reset();p.begin(g,0);
    auto id=g.buffer("verify ring",{ring.handle,0,total,ring.usage,entire,ring.identity},Owner::Persistent);
    auto check=p.readback(id);
    frame.submit(p);frame.finish(p,0);
    auto bytes=p.read(check);
    ensure(bytes.size()==total,"Unexpected ring extent");
    for(uint32_t offset=0;offset<total;offset+=4){
        const auto local=offset%page;
        const auto changed=(local>=16&&local<48)||(local>=176&&local<208);
        const auto expected=changed?0x43210000u+offset/page:sentinel;
        uint32_t value{};
        std::memcpy(&value,bytes.data()+offset,4);
        ensure(value==expected,"Stale window crossed into an unrelated byte range");
    }
    std::printf("ring windows=%u verified_bytes=%u direct_readbacks=%u plans=%llu hits=%llu submissions=%u\n",
                windows,total,windows,compiled,cached,frame.submissions);
}
void allocationLimits(Device& d){
    Resources pool(d,1);
    const auto before=pool.allocatorStats();
    constexpr auto format=VK_FORMAT_R32G32B32A32_SFLOAT;
    constexpr auto transfer=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkPhysicalDeviceMaintenance3Properties cap{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&cap};
    vkGetPhysicalDeviceProperties2(d.gpu,&props);
    ensure(cap.maxMemoryAllocationSize&&d.maxMemoryAllocationSize==cap.maxMemoryAllocationSize,
           "Wrong physical allocation limit");
    // No bind. These are declarations and memory requirement queries only.
    // For example, a base level may fit but the second mip or tiling may not.
    VkImageFormatProperties limits{};
    STUDIO_VK(vkGetPhysicalDeviceImageFormatProperties(d.gpu,format,VK_IMAGE_TYPE_2D,
                                                       VK_IMAGE_TILING_OPTIMAL,transfer,0,&limits));
    constexpr VkExtent2D extent{4096,4096};
    const auto w=extent.width;
    if(limits.maxExtent.width>=w&&limits.maxExtent.height>=w&&limits.maxArrayLayers>=8&&limits.maxMipLevels>=2){
        for(auto layers:{7u,8u})for(auto mips:{1u,2u}){
            auto ci=allocation::imageInfo(extent,format,transfer,layers,mips,VK_SAMPLE_COUNT_1_BIT);
            VkDeviceImageMemoryRequirements request{VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS};
            request.pCreateInfo=&ci;
            VkMemoryRequirements2 result{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
            vkGetDeviceImageMemoryRequirements(d.dev,&request,&result);
            const auto n=result.memoryRequirements.size;
            auto declare=[&]{pool.image(extent,format,transfer,layers,mips);};
            if(n&&n<=cap.maxMemoryAllocationSize)declare();
            else rejects(declare,"Image exceeds physical allocation size");
            std::printf("layers=%u mips=%u required=%llu allocation_limit=%llu\n",
                        layers,mips,n,cap.maxMemoryAllocationSize);
        }
    }
    // Exercise the direct creation paths with tiny inputs on any GPU.
    // Only this test owns the device. Restore the reported cap afterwards.
    auto ci=allocation::imageInfo({8,8},format,transfer,2,1,VK_SAMPLE_COUNT_1_BIT);
    const auto bytes=allocation::bytes(d,ci);
    d.maxMemoryAllocationSize=bytes;
    pool.image({8,8},format,transfer,2);
    d.maxMemoryAllocationSize=bytes-1;
    rejects([&]{pool.image({8,8},format,transfer,2);},"Image one byte over cap");
    rejects([&]{d.image({8,8},format,transfer,2);},"Direct image one byte over cap");
    rejects([&]{d.arrayImage({8,8},format,transfer,2);},"Direct array one byte over cap");
    // Same admission for a public compute program before the first frame.
    wire::ComputePlan program;
    auto& texture=program.images.emplace().emplace_back();
    texture.name="source";texture.width=8;texture.height=8;texture.layers=2;
    texture.mips=texture.samples=1;texture.format=wire::TexelFormat::Rgba32f;
    wire::TextureClear clear{};
    clear.name="fill";clear.target.resource=texture.name;clear.target.layers=2;
    program.steps.push_back({clear});
    compute::Asset asset(std::move(program),{});
    auto load=[&]{
        compute::Execution execution(d,asset,1);
        ensure(!execution.stats().allocations,"Public plan bound storage during admission");
    };
    d.maxMemoryAllocationSize=cap.maxMemoryAllocationSize;
    ci.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    d.maxMemoryAllocationSize=allocation::bytes(d,ci);
    load();
    --d.maxMemoryAllocationSize;
    rejects(load,"Public texture bypassed physical allocation cap");
    d.maxMemoryAllocationSize=1;
    rejects([&]{d.buffer(64,usage);},"Direct buffer over cap");
    d.maxMemoryAllocationSize=cap.maxMemoryAllocationSize;
    const auto after=pool.allocatorStats();
    ensure(!pool.stats().allocations&&before.allocations==after.allocations&&
           before.allocationBytes==after.allocationBytes,"Image admission allocated memory");
}
void images(Device& d){
    Frame frame(d);
    auto& g=frame.graph;
    Resources p(d,1);
    constexpr VkExtent2D full{8,6};
    constexpr auto rgba=VK_FORMAT_R8G8B8A8_UNORM;
    constexpr auto transfer=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    constexpr auto flags=transfer|VK_IMAGE_USAGE_SAMPLED_BIT;
    auto array=p.image(full,rgba,flags,3,3,VK_SAMPLE_COUNT_1_BIT,Owner::Persistent,"Layers");
    auto converted=p.image({4,3},VK_FORMAT_B8G8R8A8_UNORM,flags);
    auto msaa=p.image(full,rgba,transfer|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,1,1,VK_SAMPLE_COUNT_4_BIT);
    auto resolved=p.image(full,rgba,transfer|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    auto depth=p.image(full,VK_FORMAT_D32_SFLOAT,transfer|VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    rejects([&]{p.image(full,rgba,flags,1,2,VK_SAMPLE_COUNT_4_BIT);},"Multisample mip chain");
    rejects([&]{p.image(full,VK_FORMAT_D24_UNORM_S8_UINT,flags);},"Unsupported stencil");
    rejects([&]{p.image(full,rgba,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);},"Color depth mismatch");
    rejects([&]{p.image(full,rgba,flags,d.props.limits.maxImageArrayLayers+1);},"Layer limit");
    p.begin(g,0);
    auto id=p.bind(array);
    std::array<uint32_t,48> red{};
    red.fill(0xff0000ff);
    auto data=std::as_bytes(std::span(red));
    p.uploadImage({id,0,0,1,{0,1},{8,4}},data.first(128));
    rejects([&]{g.compile();},"Partial first write covered a full mip");
    p.cancel();

    p.begin(g,0);id=p.bind(array);
    auto out=p.bind(converted),samples=p.bind(msaa),single=p.bind(resolved),z=p.bind(depth);
    auto all=p.view({id,Use::Sample},VK_IMAGE_VIEW_TYPE_2D_ARRAY);
    const VkImageSubresourceRange secondMip{VK_IMAGE_ASPECT_COLOR_BIT,1,1,2,1};
    Binding one{id,Use::Sample,0,VK_WHOLE_SIZE,secondMip};
    auto layer=p.view(one,VK_IMAGE_VIEW_TYPE_2D);
    auto arrayOne=p.view(one,VK_IMAGE_VIEW_TYPE_2D_ARRAY);
    ensure(all&&all!=layer&&layer!=arrayOne&&p.view(one,VK_IMAGE_VIEW_TYPE_2D)==layer,"Cached layer views");
    rejects([&]{p.view({id,Use::Sample},VK_IMAGE_VIEW_TYPE_2D);},"Multilayer 2D view");
    rejects([&]{p.uploadImage({id},data);},"Short image upload");
    rejects([&]{p.clearColor(z);},"Depth color clear");
    rejects([&]{p.readImage({samples});},"Read before resolve");
    Buffer external;
    rejects([&]{readPixels(g,d,samples,external,"MSAA");},"Mapped image before resolve");
    ensure(!external.handle,"Rejected readback allocated a destination");
    rejects([&]{p.clearDepth(z,1.5f);},"Depth range");
    rejects([&]{p.readImage({id,0,0,1,{7,2},{2,1}});},"Crop bounds");
    rejects([&]{p.copyImage({id,0,0,1},{id,0,0,1});},"Overlapping image copy");
    rejects([&]{p.copyImage({id,0,0,1},{out});},"Incompatible copy format");
    rejects([&]{p.resolveImage({single},{samples});},"Resolve direction");
    p.clearColor(id,{{0,1,0,1}});
    p.uploadImage({id,0,0,1},data);
    p.copyImage({id,0,0,1,{3,1},{2,3}},{id,0,1,1,{2,1},{2,3}});
    p.clearColor(id,{{0,0,1,1}},secondMip);
    p.blitImage({id,0,0,1},{out},VK_FILTER_NEAREST);
    p.clearColor(samples,{{0,0,1,1}});
    p.resolveImage({samples},{single});
    p.clearDepth(z,0.25f);
    auto first=p.readImage({id,0,0,1});
    auto crop=p.readImage({id,0,1,1});
    auto last=p.readImage({id,1,2,1});
    auto blue=p.readImage({single}),bgra=p.readImage({out}),depthValue=p.readImage({z});
    const auto fullBase=uint32_t(g.tasks().size());
    ensure(readPixels(g,d,id,external,"All base layers")==3*data.size(),"External mip footprint");
    auto layers=g.imageRange(g.bindings(g.tasks()[fullBase])[0]);
    ensure(!layers.baseMipLevel&&layers.levelCount==1&&layers.layerCount==3,"External mip range");
    frame.submit(p);frame.finish(p,0);
    expect(p.read(first),0xff0000ff,48);
    std::array<uint32_t,48> copied{};
    auto result=p.read(crop);
    ensure(result.size()==sizeof(copied),"Layer byte count");
    std::memcpy(copied.data(),result.data(),result.size());
    for(uint32_t y=0;y<6;++y)for(uint32_t x=0;x<8;++x){
        auto value=x>=2&&x<4&&y>=1&&y<4?0xff0000ffu:0xff00ff00u;
        ensure(copied[y*8+x]==value,"Image copy changed unrelated texels");
    }
    external.invalidate();
    const auto* exported=static_cast<const uint8_t*>(external.mapped);
    ensure(!std::memcmp(exported,red.data(),data.size())&&
           !std::memcmp(exported+data.size(),copied.data(),data.size()),"Layered readback mismatch");
    expect(p.read(last),0xffff0000,12);
    expect(p.read(blue),0xffff0000,48);
    expect(p.read(bgra),0xffff0000,12);
    expect(p.read(depthValue),std::bit_cast<uint32_t>(0.25f),48);
    ensure(g.stats().imageBarriers>0&&g.stats().coalesced>=8&&p.stats().resolvePixels==48&&p.stats().blitPixels==12,
           "Image coalescing or transfer counters");
    auto before=p.stats();
    g.reset();p.begin(g,0);
    id=p.bind(array);
    one.resource=id;
    ensure(p.view(one,VK_IMAGE_VIEW_TYPE_2D)==layer,"Layer view cache across frames");
    auto persisted=p.readImage({id,1,2,1});
    auto untouched=p.readImage({id,2,1,1});
    frame.submit(p);frame.finish(p,0);
    expect(p.read(persisted),0xffff0000,12);
    expect(p.read(untouched),0xff00ff00,2);
    ensure(p.stats().views==before.views&&p.stats().allocations==before.allocations,"Resource retention");
    auto stats=p.allocatorStats();
    ensure(stats.blockBytes>=stats.allocationBytes&&stats.allocationBytes>=p.stats().allocatedBytes,"VMA accounting");
}
void formats(Device& d){
    Frame frame(d);auto& graph=frame.graph;
    Resources p(d,1);
    constexpr auto base=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
    constexpr VkExtent2D extent{16,8};
    struct FormatCase {VkFormat format;bool storage;};
    constexpr FormatCase formats[]{
        {VK_FORMAT_R8G8B8A8_UNORM,true},{VK_FORMAT_B8G8R8A8_UNORM,false},{VK_FORMAT_R8G8B8A8_SRGB,false},
        {VK_FORMAT_R16G16B16A16_SFLOAT,true},{VK_FORMAT_R32G32B32A32_SFLOAT,true},
        {VK_FORMAT_R32_UINT,true},{VK_FORMAT_R32_SFLOAT,true},{VK_FORMAT_D32_SFLOAT,false}};
    std::array<Resources::Index,std::size(formats)> slots{};
    for(size_t i=0;i<slots.size();++i){
        auto [f,storage]=formats[i];
        auto usage=base|(f==VK_FORMAT_D32_SFLOAT?VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT:VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        if(storage)usage|=VK_IMAGE_USAGE_STORAGE_BIT;
        slots[i]=p.image(extent,f,usage,2,1,VK_SAMPLE_COUNT_1_BIT,Owner::Static);
    }
    p.begin(graph,0);
    p.clearColor(p.bind(slots[0]),{},VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1});
    rejects([&]{graph.compile();},"Immutable image missing layer accepted");
    p.cancel();
    p.begin(graph,0);
    for(size_t i=0;i<slots.size();++i){
        auto id=p.bind(slots[i]);auto [f,storage]=formats[i];
        size_t bytes=vkuFormatTexelBlockSize(f)*extent.width*extent.height*2;
        p.uploadImage({id},std::vector<std::byte>(bytes,std::byte{0x3c}));
        ensure(p.view({id,Use::Sample},VK_IMAGE_VIEW_TYPE_2D_ARRAY),"Missing sampled view");
        if(storage)ensure(p.view({id,Use::StorageRead},VK_IMAGE_VIEW_TYPE_2D_ARRAY),"Missing storage view");
        auto usage=graph.resource(id).image.usage;
        VkImageFormatProperties props{};
        STUDIO_VK(vkGetPhysicalDeviceImageFormatProperties(d.gpu,f,VK_IMAGE_TYPE_2D,VK_IMAGE_TILING_OPTIMAL,usage,0,&props));
        std::printf("format=%d flags=0x%x extent=%ux%u layers=%u mips=%u samples=0x%x transfer=%zu\n",
            int(f),usage,props.maxExtent.width,props.maxExtent.height,props.maxArrayLayers,props.maxMipLevels,props.sampleCounts,bytes);
    }
    frame.submit(p);frame.finish(p,0);
    graph.reset();p.begin(graph,0);
    std::array<ReadTicket,std::size(formats)> tickets{};
    for(size_t i=0;i<slots.size();++i){
        ensure(!p.needsInitialization(slots[i]),"Immutable initialization lost");
        tickets[i]=p.readImage({p.bind(slots[i])});
    }
    frame.submit(p);frame.finish(p,0);
    for(size_t i=0;i<slots.size();++i){
        auto data=p.read(tickets[i]);
        ensure(data.size()==vkuFormatTexelBlockSize(formats[i].format)*extent.width*extent.height*2,
               "Format byte range mismatch");
        for(auto b:data)ensure(b==std::byte{0x3c},"Format round trip changed payload");
    }
    ensure(!p.stats().filledBytes&&p.stats().readbackBytes==p.stats().uploadBytes,"Canceled command in transfer counters");
    graph.reset();p.begin(graph,0);
    p.clearColor(p.bind(slots[0]));
    rejects([&]{graph.compile();},"Static image overwritten");
    p.cancel();
}
void layeredBarriers(Device& d){
    Frame frame(d);
    Resources p(d,1);
    constexpr VkImageUsageFlags usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    auto index=p.image({16,16},VK_FORMAT_R8G8B8A8_UNORM,usage,64,5);
    for(unsigned i=0;i<3;++i){
        auto& graph=frame.graph;
        graph.reset();p.begin(graph,0);
        auto id=p.bind(index);
        auto value=i%2?VkClearColorValue{{1,0,0,1}}:VkClearColorValue{{0,1,0,1}};
        p.clearColor(id,value);
        const auto ticket=p.readImage({id});
        frame.submit(p);frame.finish(p,0);
        expect(p.read(ticket),i%2?0xff0000ff:0xff00ff00,16*16*64);
        // First use has a single undefined layout. Later frames distinguish
        // the source layout of mip 0 from the transfer targets of mips 1..4.
        const auto& stats=graph.stats();
        const uint32_t expected=i?3:2;
        ensure(stats.imageBarriers==expected&&stats.coalesced==384-expected&&stats.bufferBarriers==1&&
               stats.transitionCapacity<=2*(expected+1),
               "Coalescing crossed a layout or failed to cover equal mip spans");
    }
}
}
int main(int argc,char** argv){
    try{
        studio::Device d;
        d.init({},true,UINT32_MAX,14);
        if(argc==1){
            readbackBindings(d);physicalUsage(d);initial(d);readTickets(d);inflight(d);
            migrations(d,Migration::Gated);migrations(d,Migration::Restore);
            retiredCopies(d);rotatingWindows(d);allocationLimits(d);images(d);formats(d);layeredBarriers(d);
        }else{
            const std::string_view mode=argv[1];
            studio::ensure(argc==2&&(mode=="--deferred-rollback"||mode=="--retain-commands"),
                           "Expected --deferred-rollback or --retain-commands");
            migrations(d,mode=="--deferred-rollback"?Migration::DeferredRestore:Migration::RetainCommands);
        }
        studio::ensure(!d.validationErrors&&!d.validationWarnings,"Vulkan validation diagnostics");
        return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"GPU resources: %s\n",e.what());return 1;}
}
