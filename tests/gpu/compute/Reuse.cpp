// Reproduce slot write ordering with a host-delayed first submission.
// Keep all recorded command buffers alive for synchronization diagnostics.
#include "../QueueGate.hpp"
#include "../TestFrame.hpp"
#include "gpu/compute/Pipeline.hpp"
#include "gpu/graph/Transfers.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <utility>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::compute;
using namespace studio::gpu::test;
constexpr auto transfer=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr auto storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
constexpr uint32_t spirv[]{
#include "test_compute_consume.inc"
};
constexpr std::array access{Use::StorageRead,Use::StorageWrite};
constexpr uint32_t params[]{64,64,0x3a44e17du,1013904223u};

void publication(Device& device){
    auto native=device.buffer(64,transfer);
    auto image=device.image({4,4},VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT,1);
    Buffer read;
    Frame first(device),second(device);
    Resources pool(device,1);
    auto& g=first.graph;
    auto declare=[&]{
        pool.begin(g,0);
        auto current=gpu::bind(g,"Native",native);
        ensure(!g.resource(current).producer.writes.stages,"Unsubmitted buffer acquired a prior stage");
        pool.fill(current,42);
        auto color=gpu::bind(g,"Uncommitted color",image);
        g.task("Clear",Kind::Copy,{{color,Use::CopyDst}},[out=image.handle](VkCommandBuffer cmd){
            VkClearColorValue value{};
            value.float32[0]=value.float32[3]=1.0f;
            VkImageSubresourceRange full{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
            vkCmdClearColorImage(cmd,out,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&value,1,&full);
        });
        return g.generation();
    };
    auto failed=declare();
    g.cut("Fail recording",[](VkCommandBuffer){throw std::invalid_argument("Deliberate recording failure");});
    rejects([&]{first.record();},"Callback failure ignored");
    rejects([&]{g.submitted(failed);},"Failed commands published");
    pool.cancel();

    auto dropped=declare();
    first.record();
    ensure(g.recorded()&&image.layout==VK_IMAGE_LAYOUT_UNDEFINED,
           "Recording alone published a layout");
    pool.cancel();
    rejects([&]{g.submitted(dropped);},"Canceled stream accepted");

    auto live=declare();
    first.record();
    rejects([&]{g.submitted(dropped);},"Stale notification reached a new recording");
    ensure(image.layout==VK_IMAGE_LAYOUT_UNDEFINED,
           "Stale notification changed physical state");
    first.submitRecorded(pool);first.finish(pool,0);
    ensure(image.layout==VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
           "Publication did not match resources actually used");

    auto& next=second.graph;
    pool.begin(next,0);
    auto color=gpu::bind(next,"Committed color",image,Owner::History);
    auto bytes=readPixels(next,device,color,read,"Inspect color");
    second.submit(pool);second.finish(pool,0);
    ensure(!g.submitted(live)&&image.layout==VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
           "Duplicate notification reverted another graph's layout");
    read.invalidate();
    ensure(bytes==64,"Unexpected color extent");
    const auto* pixels=static_cast<const uint8_t*>(read.mapped);
    for(size_t i=0;i<bytes;i+=4)
        ensure(pixels[i]==255&&!pixels[i+1]&&!pixels[i+2]&&pixels[i+3]==255,"Missing committed color");

    next.reset();pool.begin(next,0);
    auto id=gpu::bind(next,"Old slot",native);
    pool.readback(id);
    rejects([&]{next.compile();},"Slot ordering allowed a read of discarded contents");
    pool.cancel();
    std::puts("publication failure=1 discarded=1 stale=1 duplicate=1 old_contents_rejected=1");
}

void windows(Device& device){
    Pipeline pipeline(device.dev,device.props.limits,Module{spirv,"consume",{64,1,1},access,sizeof(params)});
    constexpr uint32_t count=4;
    constexpr VkDeviceSize width=64*4;
    const auto stride=std::max(width,device.props.limits.minStorageBufferOffsetAlignment);
    const auto bytes=count*stride;
    auto source=device.buffer(66*4,storage,true);
    auto target=device.buffer(bytes,storage|transfer);
    Buffer moved;
    const auto identity=target.identity;
    std::array<uint32_t,66> words{64,64};
    for(uint32_t i=0;i<64;++i)words[i+2]=i*21u+9u;
    source.write(words.data(),sizeof(words));

    Frame first(device),middle(device),second(device);
    Resources pool(device,2);
    const auto unrelated=pool.buffer(64,transfer);
    QueueGate gate(device);
    uint32_t hazards{};
    auto run=[&](Frame& frame,const Buffer& allocation,uint32_t iteration){
        auto& graph=frame.graph;
        pool.begin(graph,0);
        auto input=gpu::bind(graph,"Payload",source,Owner::Upload);
        std::array<ReadTicket,count> tickets{};
        for(uint32_t k=0;k<count;++k){
            // Change the declaration order between uses of a physical slot.
            const uint32_t i=iteration==1?count-1-k:k;
            auto owner=i&1?Owner::Transient:Owner::Slot;
            auto id=gpu::bind(graph,"Native window",allocation,owner,i*stride,width);
            auto state=graph.resource(id).producer.writes;
            ensure(!state.stages&&!state.access,"Retired window inherited a prior scope");
            if(i<2){
                std::array bindings{Binding{input,access[0]},Binding{id,access[1]}};
                Dispatch op(pipeline,graph,bindings,params,Groups{1,1,1},&pool);
                op.add(graph,"Write storage",bindings);
            }else pool.fill(id,iteration*10+i);
            // The odd windows have a final copy reader. The even windows
            // end in a write, so the next submission must cover both cases.
            if(iteration||(i&1))tickets[i]=pool.readback(id);
        }
        graph.compile();
        uint32_t prior{};
        for(uint32_t i=0;i<graph.tasks().size();++i)
            for(const auto& t:graph.barriersBefore(i))
                if(graph.resources()[t.id].buffer.handle==allocation.handle&&t.hazards().writeAfterWrite)++prior;
        ensure(!prior,"Unnecessary barrier for a fence-retired buffer");
        hazards+=prior;
        return tickets;
    };
    auto verify=[&](std::array<ReadTicket,count> reads,uint32_t iteration){
        for(uint32_t i=0;i<count;++i){
            if(!iteration&&!(i&1))continue;
            auto data=pool.read(reads[i]);
            ensure(data.size()==width,"Unexpected window size");
            for(uint32_t j=0;j<64;++j){
                uint32_t word{};
                std::memcpy(&word,data.data()+4*j,4);
                auto expected=i<2?((words[2+j]^params[2])*1664525u)+params[3]:iteration*10+i;
                ensure(word==expected,"Wrong bytes after native window reuse");
            }
        }
    };
    auto early=run(first,target,0);
    first.submit(pool,gate.handle);
    bool blocked=false;
    try{
        pool.begin(middle.graph,1);pool.fill(pool.bind(unrelated),99);
        middle.record();
        blocked=!pool.retire(0);
    }catch(...){gate.signal();throw;}
    gate.signal();
    // The independent second submission is resolved when submitted.
    // Fence.cpp isolates the deferred-signal validation-layer diagnostic.
    middle.submitRecorded(pool);
    middle.finish(pool,1);first.finish(pool,0);
    ensure(blocked,"Timeline gate did not block the first slot");
    verify(early,0);

    moved=std::move(target);
    ensure(!target.handle&&!target.identity&&moved.identity==identity,"Move lost allocation identity");
    auto late=run(second,moved,1);
    second.submit(pool);second.finish(pool,0);verify(late,1);

    second.graph.reset();
    moved=device.buffer(bytes,storage|transfer);
    ensure(moved.identity!=identity,"Reallocation retained stale identity");
    rejects([&]{gpu::bind(second.graph,"Overflow",moved,Owner::Slot,bytes-4,8);},"Out-of-bounds window");
    auto fresh=run(second,moved,2);
    second.submit(pool);second.finish(pool,0);verify(fresh,2);
    ensure(!hazards&&first.submissions+middle.submissions+second.submissions==4,
           "Unexpected reuse cost");
    std::printf("windows=%u prior_writes=%u submissions=4\n",count,hazards);
}
}
int main(){
    try{
        studio::Device device;
        device.init({},true,UINT32_MAX,14);
        publication(device);windows(device);
        device.destroy();
        studio::ensure(!device.validationErrors&&!device.validationWarnings,"Native slot validation diagnostics");
        return 0;
    }catch(const std::exception& e){
        std::fprintf(stderr,"GPU slot reuse: %s\n",e.what());
        return 1;
    }
}
