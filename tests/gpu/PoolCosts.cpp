// Isolate the cost of retaining physical storage. Both cases use the same
// graph, command buffer lifecycle, payload, synchronization and full readback.
#include "TestFrame.hpp"
#include "compute/Timer.hpp"
#include "runtime/Jobs.hpp"
#include <optional>
#include <thread>
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <vector>

namespace {
using namespace studio;
using namespace studio::gpu;
using namespace studio::gpu::test;
using Clock=std::chrono::steady_clock;
double us(Clock::time_point start,Clock::time_point end){
    return std::chrono::duration<double,std::micro>(end-start).count();
}
unsigned parse(const char* input,unsigned min,unsigned max){
    auto last=input+std::strlen(input);
    unsigned value{};
    auto [end,error]=std::from_chars(input,last,value);
    ensure(error==std::errc{}&&end==last&&value>=min&&value<=max,"Invalid benchmark parameter");
    return value;
}
struct Query {
    VkDevice device;
    VkQueryPool handle{};
    explicit Query(Device& d):device(d.dev){
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryCount=2;info.queryType=VK_QUERY_TYPE_TIMESTAMP;
        STUDIO_VK(vkCreateQueryPool(device,&info,nullptr,&handle));
    }
    ~Query(){vkDestroyQueryPool(device,handle,nullptr);}
    Query(const Query&)=delete;
};
// Both policies initialize the same ranges, fill the same holes, append
// an equal tail, and check every byte. The measured second submission contains
// the growth event. A third submission performs the identical untimed readback.
void growth(Device& d,bool migrate,bool prepare,unsigned bytes,unsigned measured,unsigned warm,unsigned runs){
    ensure(d.timestampBits&&d.timestampBits<=64&&runs&&bytes%(8*runs)==0,"Bad interval geometry");
    Timer timer(d);
    Jobs worker(1);
    AllocatorStats memorySample{};
    Frame frame(d);auto& graph=frame.graph;
    constexpr auto flags=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    const unsigned stride=bytes/runs,n=runs==1?stride:stride/2;
    std::vector<uint32_t> reference(2*bytes/4);
    std::puts("sample,initial_us,request_us,worker_us,remaining_us,growth_us,declare_us,compile_us,record_us,submit_us,wait_us,gpu_us,initial_bytes,peak_bytes,final_bytes,migrated_bytes,filled_bytes,barriers,batches,hits");
    for(unsigned i=0;i<measured+warm;++i){
        const auto marker=uint32_t(0xf1330033u+i);
        const auto first=Clock::now();
        Resources p(d,1);
        const auto index=p.buffer(migrate?bytes:bytes*2,flags,Owner::Persistent,"Expandable");
        graph.reset();p.begin(graph,0);
        auto base=p.bind(index);
        for(unsigned j=0;j<runs;++j)p.fill(base,marker+j,j*stride,n);
        frame.submit(p);
        uint64_t generation{};
        std::optional<jobs::Ticket<Growth>> job;
        const auto requestBegin=Clock::now();
        if(prepare){
            auto request=p.requestGrowth(index,bytes*2,UINT64_MAX);
            generation=request.generation();
            job=worker.trySubmit(generation,std::move(request));
            ensure(bool(job),"No room for growth in the benchmark executor");
        }
        const auto requestEnd=Clock::now();
        frame.finish(p,0);
        const auto initial=p.stats().allocatedBytes;
        const auto hits=graph.stats().cacheHits;
        const auto frameEnd=Clock::now();
        // A real caller can render with the old allocation until the job
        // is ready. Here we expose the full additional lead time separately.
        if(prepare){
            while(!job->ready()){
                ensure(Clock::now()-frameEnd < std::chrono::seconds(10),"Growth job timed out");
                std::this_thread::yield();
            }
        }
        const auto begin=Clock::now();
        graph.reset();p.begin(graph,0);
        timer.stamp(graph,false);
        double background{};
        Id id;
        if(prepare){
            auto ready=job->take(generation);
            background=double(ready.allocationNanos())/1000.;
            id=p.migrate(std::move(ready));
        }else id=migrate?p.migrate(index,bytes*2):p.bind(index);
        if(n<stride)for(unsigned j=0;j<runs;++j)p.fill(id,~marker,j*stride+n,stride-n);
        p.fill(id,marker^0x55555555u,bytes,bytes);
        timer.stamp(graph,true);
        const auto declared=Clock::now();
        graph.compile();
        const auto compiled=Clock::now();
        frame.record();
        const auto recorded=Clock::now();
        frame.submitRecorded(p);
        const auto submitted=Clock::now();
        frame.finish(p,0);
        const auto done=Clock::now();
        const auto elapsed=timer.readUs();
        const auto memory=p.stats();
        if(i+1==measured+warm)memorySample=p.allocatorStats();
        const auto commands=graph.stats();
        ensure(memory.migrations==uint64_t(migrate)&&memory.migratedBytes==(migrate?n*runs:0)&&
               memory.copiedBytes==memory.migratedBytes&&memory.filledBytes==2*bytes&&
               !memory.uploadBytes&&!memory.readbackBytes,"Unexpected growth traffic");
        graph.reset();p.begin(graph,0);
        auto ticket=p.readback(p.bind(index));
        frame.submit(p);frame.finish(p,0);
        auto read=p.read(ticket);
        std::fill(reference.begin(),reference.begin()+bytes/4,~marker);
        std::fill(reference.begin()+bytes/4,reference.end(),marker^0x55555555u);
        for(unsigned j=0;j<runs;++j)std::fill_n(reference.begin()+j*stride/4,n/4,marker+j);
        ensure(read.size()==2*bytes&&!std::memcmp(read.data(),reference.data(),read.size()),
               "Growth damaged retained bytes, gaps or tail");
        ensure(frame.submissions==3*(i+1),"Unexpected growth submission count");
        if(i<warm)continue;
        ensure(commands.cacheHits==hits+1,"Cold plan in timed growth event");
        std::printf("%u,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%llu,%llu,%llu,%llu,%llu,%u,%u,%llu\n",
            i-warm,us(first,frameEnd),prepare?us(requestBegin,requestEnd):0.,background,us(frameEnd,begin),
            us(begin,done),us(begin,declared),us(declared,compiled),us(compiled,recorded),
            us(recorded,submitted),us(submitted,done),elapsed,initial,memory.peakBytes,memory.allocatedBytes,
            memory.migratedBytes,memory.filledBytes,commands.bufferBarriers,commands.batches,commands.cacheHits-hits);
    }
    std::printf("vma,%llu,%llu,%llu,%llu\n",memorySample.blocks,memorySample.allocations,
                memorySample.blockBytes,memorySample.allocationBytes);
}
void run(Device& d,bool retain,unsigned bytes,unsigned measured,unsigned warm,unsigned layers){
    ensure(bytes%4==0&&d.timestampBits&&d.timestampBits<=64,"Expected whole words and timestamp support");
    Query times(d);
    Frame frame(d);auto& g=frame.graph;
    std::unique_ptr<Resources> pool;
    std::vector<uint32_t> reference(bytes/4);
    constexpr auto flags=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    Resources::Index source{},target{},array{};
    // A second producer may join this queue. Its image lifetime stays identical
    // in both policies, so only the four buffer allocations are varied.
    std::unique_ptr<Resources> images;
    uint64_t imageBytes=0;
    if(layers){
        images=std::make_unique<Resources>(d,1);
        array=images->image({16,16},VK_FORMAT_R8G8B8A8_UNORM,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT,layers,5);
        for(uint32_t width=16;width;width>>=1)imageBytes+=uint64_t(width)*width*layers*4;
    }
    auto mask=UINT64_MAX>>(64-d.timestampBits);
    auto declare=[&]{
        pool.reset();
        pool=std::make_unique<Resources>(d,1);
        source=pool->buffer(bytes,flags,Owner::Slot,"Input");
        target=pool->buffer(bytes,flags,Owner::Transient,"Output");
    };
    auto start=[&](VkCommandBuffer cmd){
        vkCmdResetQueryPool(cmd,times.handle,0,2);
        vkCmdWriteTimestamp2(cmd,VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,times.handle,0);
    };
    auto end=[&](VkCommandBuffer cmd){
        vkCmdWriteTimestamp2(cmd,VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,times.handle,1);
    };
    std::puts("sample,frame_us,manager_us,declare_us,compile_us,record_us,submit_us,wait_us,invalidate_us,gpu_us,allocations,reuses,capacity,peak,barriers,image_barriers,coalesced,transition_capacity,batches,hits");
    for(unsigned i=0;i<measured+warm;++i){
        auto marker=0xd1cebac0u+i;
        std::array<uint32_t,4> words{i,~i,marker^0x55555555u,marker^0xaaaaaaaau};
        auto data=std::as_bytes(std::span(words));
        auto before=Clock::now();
        g.reset();
        if(!retain||!pool)declare();
        auto managed=Clock::now();
        auto old=pool->stats();auto hits=g.stats().cacheHits;
        pool->begin(g,0);
        auto in=pool->bind(source),out=pool->bind(target);
        g.cut("Begin",start);
        ReadTicket pixels{};
        ResourceStats imageStart{};
        if(images){
            imageStart=images->stats();
            images->begin(g,0);
            auto id=images->bind(array);
            images->clearColor(id);
            pixels=images->readImage({id});
        }
        pool->fill(in,marker);
        pool->upload(in,data,16);
        pool->copy(in,out);
        auto ticket=pool->readback(out);
        g.cut("End",end);
        auto declared=Clock::now();
        g.compile();
        auto compiled=Clock::now();
        frame.record();
        auto recorded=Clock::now();
        frame.submitRecorded(*pool);
        if(images)images->submitted(frame.point);
        auto submitted=Clock::now();
        frame.finish(*pool,0);
        if(images)ensure(images->retire(0),"Image producer not retired");
        auto waited=Clock::now();
        auto read=pool->read(ticket);
        auto texels=images?images->read(pixels):std::span<const std::byte>{};
        auto done=Clock::now();

        // Validate every result outside the interval used for comparison.
        if(images){
            ensure(texels.size()==uint64_t(16)*16*layers*4,"Image size");
            for(auto value:texels)ensure(value==std::byte{},"Incorrect image output");
            auto& totals=images->stats();
            ensure(totals.filledBytes-imageStart.filledBytes==imageBytes&&
                   totals.readbackBytes-imageStart.readbackBytes==texels.size(),"Image workload changed");
        }
        std::fill(reference.begin(),reference.end(),marker);
        std::copy(words.begin(),words.end(),reference.begin()+4);
        ensure(read.size()==bytes&&!std::memcmp(read.data(),reference.data(),bytes),"Invalid GPU result");
        std::array<uint64_t,2> ticks{};
        STUDIO_VK(vkGetQueryPoolResults(d.dev,times.handle,0,2,sizeof(ticks),ticks.data(),sizeof(uint64_t),VK_QUERY_RESULT_64_BIT));
        auto gpu=double((ticks[1]-ticks[0])&mask)*d.props.limits.timestampPeriod/1000.0;
        if(i<warm)continue;
        auto& s=pool->stats();auto& gs=g.stats();
        ensure(s.uploadBytes-old.uploadBytes==16&&s.filledBytes-old.filledBytes==bytes&&
               s.copiedBytes-old.copiedBytes==bytes&&s.readbackBytes-old.readbackBytes==bytes,
               "Workload changed");
        ensure(gs.cacheHits-hits==1,"Unexpected graph cache miss");
        ensure(s.allocations-old.allocations==(retain?0:4)&&s.reuses-old.reuses==(retain?4:0),
               "Unexpected physical storage count");
        std::printf("%u,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%llu,%llu,%llu,%llu,%u,%u,%u,%llu,%u,%llu\n",
                    i-warm,us(before,done),us(before,managed),us(managed,declared),us(declared,compiled),
                    us(compiled,recorded),us(recorded,submitted),us(submitted,waited),us(waited,done),gpu,
                    s.allocations-old.allocations,s.reuses-old.reuses,s.allocatedBytes,s.peakBytes,
                    gs.bufferBarriers+gs.imageBarriers,gs.imageBarriers,gs.coalesced,gs.transitionCapacity,
                    gs.batches,gs.cacheHits-hits);
    }
    auto s=pool->allocatorStats();
    std::printf("vma,%llu,%llu,%llu,%llu\n",s.blocks,s.allocations,s.blockBytes,s.allocationBytes);
}
}
int main(int argc,char** argv){
    try{
        studio::ensure(argc==5||argc==6,"Expected retain|recreate|reserve|migrate|prepared bytes frames warmup [layers or runs]");
        auto policy=std::string_view(argv[1]);
        const bool sizing=policy=="reserve"||policy=="migrate"||policy=="prepared";
        studio::ensure(sizing||policy=="retain"||policy=="recreate","Invalid policy");
        auto bytes=parse(argv[2],32,64*1024*1024),frames=parse(argv[3],1,8192),warm=parse(argv[4],1,1024);
        studio::Device d;
        d.init({},false,UINT32_MAX,14);
        if(sizing)growth(d,policy!="reserve",policy=="prepared",bytes,frames,warm,argc==6?parse(argv[5],1,1024):1);
        else run(d,policy=="retain",bytes,frames,warm,argc==6?parse(argv[5],0,d.props.limits.maxImageArrayLayers):0);
        return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"GPU cost probe: %s\n",e.what());return 1;}
}
