// Compare equal payloads, preserving holes and the final contents of three
// independently retired slots. Timing is opt-in and never a test threshold.
#include "gpu/Device.hpp"
#include "gpu/graph/Commands.hpp"
#include "gpu/graph/Resources.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string_view>
#include <vector>

namespace {
using namespace studio;
using namespace studio::gpu;
using Json=nlohmann::json;
using Bytes=std::vector<std::byte>;
using Clock=std::chrono::steady_clock;
double ms(Clock::time_point t){return std::chrono::duration<double,std::milli>(Clock::now()-t).count();}
constexpr uint32_t slotCount=3;
struct Times {
    Device& d;
    VkQueryPool pool{};
    Times(Device& d,bool measure):d(d){
        if(!measure)return;
        ensure(d.timestampBits,"The graphics queue has no timestamps");
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType=VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount=2*slotCount;
        STUDIO_VK(vkCreateQueryPool(d.dev,&info,nullptr,&pool));
    }
    ~Times(){if(pool)vkDestroyQueryPool(d.dev,pool,nullptr);}
    Times(const Times&)=delete;
    void mark(Graph& graph,uint32_t i,uint32_t end){
        if(!pool)return;
        graph.cut(end?"Copies complete":"Start copies",[queries=pool,i,end](VkCommandBuffer cmd){
            if(!end)vkCmdResetQueryPool(cmd,queries,2*i,2);
            vkCmdWriteTimestamp2(cmd,VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,queries,2*i+end);
        });
    }
    void sample(Json& row,uint32_t i){
        if(!pool)return;
        uint64_t ticks[2]{};
        STUDIO_VK(vkGetQueryPoolResults(d.dev,pool,2*i,2,sizeof(ticks),ticks,8,VK_QUERY_RESULT_64_BIT));
        const auto mask=UINT64_MAX>>(64-d.timestampBits);
        row["copyGpuMs"]=double((ticks[1]-ticks[0])&mask)*d.props.limits.timestampPeriod/1e6;
    }
};
Json stats(const Json& frames,size_t skip){
    Json out;
    for(auto key:{"packMs","recordSubmitMs","waitMs","cpuMs","copyGpuMs"}){
        std::vector<double> values;
        for(size_t i=skip;i<frames.size();i++)if(frames.at(i).contains(key))values.push_back(frames.at(i).at(key));
        if(values.empty())continue;
        std::ranges::sort(values);
        auto at=[&](double p){return values.at(size_t(std::ceil(values.size()*p))-1);};
        out[key]={{"n",values.size()},{"p50",at(.50)},{"p99",at(.99)},{"max",values.back()}};
    }
    return out;
}
constexpr uint32_t segments=256,chunk=64,bytes=segments*chunk;
constexpr uint32_t capacity=2*bytes;
enum class Mode { Linear, Adjacent, Sparse, Batched };
using Regions=std::vector<VkBufferCopy>;

Regions ranges(Mode mode){
    if(mode==Mode::Linear)return {{0,0,bytes}};
    Regions out;
    for(uint32_t i=0;i<segments;i++){
        const auto start=i*chunk;
        auto offset=mode==Mode::Adjacent?start:2*start;
        if(!out.empty()&&out.back().dstOffset+out.back().size==offset)
            out.back().size+=chunk;
        else out.push_back({start,offset,chunk});
    }
    return out;
}
// Existing host API, one copy command. Declare all true write ranges so
// graph hazards, uninitialized holes and subsequent reads remain visible.
void batch(Graph& g,Id target,Buffer& staging,std::span<const std::byte> data,const Regions& rs){
    staging.write(data.data(),data.size());
    auto source=g.buffer("Packed staging",{staging.handle,0,bytes,staging.usage},Owner::Upload);
    std::vector<Binding> uses{{source,Use::CopySrc}};
    for(auto& r:rs)uses.push_back({target,Use::CopyDst,r.dstOffset,r.size});
    auto a=g.resolve(uses.front());
    auto b=g.resolve({target,Use::CopyDst});
    ensure(!a.offset&&!b.offset,"Probe requires whole allocations");
    g.task("Sparse ranges",Kind::Copy,uses,[src=a.handle,dst=b.handle,rs](VkCommandBuffer cmd){
        vkCmdCopyBuffer(cmd,src,dst,uint32_t(rs.size()),rs.data());
    });
}
// A different word for every source location and submission. The reference
// below computes destination offsets independently of the range builder.
void pattern(Bytes& data,unsigned frame){
    for(uint32_t j=0;j<bytes;j+=4){
        const uint32_t word=(frame<<16)|(j/4);
        std::memcpy(data.data()+j,&word,4);
    }
}
Json trial(Device& d,Mode mode,bool measure){
    constexpr unsigned warmup=4;
    const unsigned iterations=(measure?64:4)+slotCount;
    Times times(d,measure);
    Resources pool(d,slotCount);
    auto usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    auto dest=pool.buffer(bytes,usage,Owner::Persistent);
    std::array<Buffer,slotCount> staging;
    if(mode==Mode::Batched)for(auto& b:staging)b=d.buffer(bytes,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,true);
    Commands commands(d,d.graphQueue(),slotCount);
    Json samples=Json::array();
    Bytes data(bytes),expected(capacity);
    unsigned busy=0;
    auto wait=[&](uint32_t i){
        auto start=Clock::now();
        STUDIO_VK(d.wait(commands.pending(i),10'000'000'000ull));
        auto elapsed=ms(start);
        ensure(commands.retire(i)&&pool.retire(i),"Copy retirement");
        return elapsed;
    };
    // Deliberately grow a live allocation. The lower half contains 0x5a,
    // the new upper half 0xa5. Untouched holes must preserve those bytes.
    for(uint32_t i=0;i<2;i++){
        ensure(commands.begin(i),"Cannot begin growth test");
        auto& g=commands.graph();
        pool.begin(g,i);
        if(i==0)pool.fill(pool.bind(dest),0x5a5a5a5a);
        else pool.fill(pool.migrate(dest,capacity),0xa5a5a5a5,bytes,bytes);
        pool.submitted(commands.commit("capacity"));
        wait(i);
    }
    ensure(pool.stats().migrations==1&&pool.stats().migratedBytes==bytes,"Migration lost bytes");
    std::fill_n(expected.begin(),bytes,std::byte{0x5a});
    std::fill_n(expected.begin()+bytes,bytes,std::byte{0xa5});
    std::array<ReadTicket,slotCount> tickets{};
    uint32_t nodes=0;
    auto finish=[&](unsigned frame){
        auto i=frame%slotCount;
        auto elapsed=wait(i);
        times.sample(samples.at(frame),i);
        if(frame>=iterations+warmup-slotCount){
            auto read=pool.read(tickets[i]);
            pattern(data,frame);
            const auto stride=(mode==Mode::Sparse||mode==Mode::Batched)?chunk*2:chunk;
            for(uint32_t j=0;j<segments;j++)
                std::memcpy(expected.data()+j*stride,data.data()+j*chunk,chunk);
            ensure(std::ranges::equal(read,expected),"Lost patch or overwritten in-flight copy");
        }
        return elapsed;
    };
    for(unsigned f=0;f<warmup+iterations;f++){
        auto i=f%slotCount;
        double delay=0;
        if(f>=slotCount){
            ensure(!commands.begin(i),"Prematurely reused staging");++busy;
            delay=finish(f-slotCount);
        }
        pattern(data,f);
        auto start=Clock::now();
        auto spans=ranges(mode);
        ensure(commands.begin(i),"Retry after retirement");
        auto& g=commands.graph();
        auto compiles=g.stats().compilations;
        pool.begin(g,i);
        auto target=pool.bind(dest);
        times.mark(g,i,0);
        if(mode==Mode::Batched)batch(g,target,staging[i],data,spans);
        else for(auto& r:spans)
            pool.upload(target,std::span(data).subspan(r.srcOffset,r.size),r.dstOffset);
        auto pack=ms(start);
        start=Clock::now();
        times.mark(g,i,1);
        if(f>=iterations+warmup-slotCount)tickets[i]=pool.readback(target);
        pool.submitted(commands.commit("fragmentation"));
        auto record=ms(start);
        if(f==warmup)nodes=g.stats().tasks-(measure?2:0);
        samples.push_back({{"packMs",pack},{"recordSubmitMs",record},{"waitMs",delay},
                           {"cpuMs",pack+record+delay},{"compilations",g.stats().compilations-compiles}});
    }
    for(unsigned f=warmup+iterations-slotCount;f<warmup+iterations;f++)finish(f);
    auto compiles=0ull;
    for(size_t i=warmup;i<samples.size()-slotCount;i++)compiles+=samples.at(i).at("compilations").get<uint64_t>();
    // Exclude the final three submissions with verification readbacks.
    samples.erase(samples.end()-slotCount,samples.end());
    ensure(nodes==(mode==Mode::Sparse?segments:1),"Unexpected copy node count");
    ensure(busy==warmup+iterations-slotCount,"Missing pending slot retry");
    return {{"summary",stats(samples,warmup)},{"changedBytes",bytes},{"stagingWriteBytes",bytes},
        {"inputRanges",mode==Mode::Linear?1:segments},{"mergedRanges",ranges(mode).size()},
        {"copyNodes",nodes},{"busyRetries",busy},{"verifiedSlots",slotCount},{"steadyCompiles",compiles},
        {"growths",pool.stats().growths},{"migratedBytes",pool.stats().migratedBytes}};
}
}

int main(int argc,char** argv)try{
    const bool measure=argc==3&&std::string_view(argv[1])=="--measure";
    ensure(argc==1||measure,"Usage: studio_upload_ranges [--measure report.json]");
    studio::Device d;
    d.init({},!measure,UINT32_MAX,14);
    Json report={{"device",d.props.deviceName},{"driver",d.props.driverVersion}};
    report["linear"]=trial(d,Mode::Linear,measure);
    report["coalesced"]=trial(d,Mode::Adjacent,measure);
    report["sparse"]=trial(d,Mode::Sparse,measure);
    report["batched"]=trial(d,Mode::Batched,measure);
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Range upload validation diagnostics");
    if(measure){
        std::ofstream file(argv[2],std::ios::binary);
        ensure(bool(file<<report.dump(2)<<'\n'),"Cannot write measurement");
    }
    std::cout<<"upload_ranges verified=4 changed_bytes="<<bytes<<" slots="<<slotCount<<'\n';
    return 0;
}catch(const std::exception& e){
    std::cerr<<"Upload ranges: "<<e.what()<<'\n';
    return 1;
}
