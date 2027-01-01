#include "gpu/graph/Graph.hpp"
#include <array>
#include <chrono>
#include <string_view>
#include <cstdio>
#include <stdexcept>
using namespace studio::gpu;
namespace {
void check(bool value,const char* reason){if(!value)throw std::runtime_error(reason);}
template<class F>void rejects(F f,const char* reason){
    try{f();}catch(const std::invalid_argument&){return;}
    throw std::runtime_error(reason);
}
template<class T>T handle(uintptr_t id){return reinterpret_cast<T>(id);}
constexpr auto noop=[](VkCommandBuffer){};
constexpr auto usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
BufferView slice(){return {handle<VkBuffer>(9),64,192,usage};}
void bytes(){
    Graph g;
    rejects([&]{g.buffer("missing usage",{handle<VkBuffer>(8),0,128});},"Implicit buffer usage");
    check(bufferUsage(Use::StorageRead)==VK_BUFFER_USAGE_STORAGE_BUFFER_BIT&&
          bufferUsage(Use::Indirect)==VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT&&
          bufferUsage(Use::StorageWrite)==bufferUsage(Use::StorageUpdate)&&
          imageUsage(Use::Sample)==VK_IMAGE_USAGE_SAMPLED_BIT,"Access to usage mapping");
    rejects([&]{bufferUsage(Use::Depth);},"Image-only access in buffer usage");
    rejects([&]{imageUsage(Use::Index);},"Buffer-only access in image usage");
    auto a=g.buffer("test",slice());
    auto resolved=g.resolve({a,Use::StorageRead,32});
    check(resolved.offset==96&&resolved.bytes==160&&resolved.usage==usage,"relative offset or usage");
    rejects([&]{g.resolve({a,Use::StorageRead,0,0});},"empty range");
    rejects([&]{g.resolve({a,Use::StorageRead,192});},"offset at end");
    rejects([&]{g.resolve({a,Use::StorageRead,64,UINT64_MAX-1});},"overflow");
    rejects([&]{g.resolve({a,Use::Indirect,1,12});},"indirect alignment");
    rejects([&]{g.resolve({a,Use::CopySrc});},"transfer without usage");
    rejects([&]{g.resolve({a,Use::Sample});},"image on buffer");
    rejects([&]{g.task("overlap",Kind::Compute,{{a,Use::StorageRead,0,40},{a,Use::StorageWrite,36,4}},noop);},
            "overlapping task bindings");
    g.task("init",Kind::Copy,{{a,Use::CopyDst,0,32},{a,Use::CopyDst,64,32}},noop);
    g.task("valid",Kind::Compute,{{a,Use::StorageRead,8,16},{a,Use::StorageUpdate,64,16}},noop);
    g.task("shared read",Kind::Compute,{{a,Use::StorageRead,0,16},{a,Use::StorageRead,8,24}},noop);
    g.task("hole",Kind::Compute,{{a,Use::StorageRead,0,96}},noop);
    rejects([&]{g.compile();},"partial write initialized gap");
    g.reset();
    rejects([&]{g.resolve({a,Use::StorageRead});},"stale view");
    auto test=[&](VkDeviceSize start){
        g.reset();
        auto id=g.buffer("cover",slice());
        g.task("first",Kind::Copy,{{id,Use::CopyDst,0,96}},noop);
        g.task("second",Kind::Copy,{{id,Use::CopyDst,start}},noop);
        g.task("all",Kind::Compute,{{id,Use::StorageRead},{id,Use::StorageRead,0,48}},noop);
        g.compile();
    };
    test(96);test(96);test(64);
    check(g.stats().compilations==2&&g.stats().cacheHits==1,"interval key");
    rejects([&]{test(97);},"range-specific cache did not reject gap");
    g.reset();
    auto r=g.buffer("readback",slice(),Owner::Readback);
    g.task("written",Kind::Copy,{{r,Use::CopyDst,16,32}},noop);
    g.task("exported",Kind::Copy,{{r,Use::HostRead,16,16}},noop);
    rejects([&]{g.compile();},"missing half of host export");
    g.reset();
    r=g.buffer("partial export",slice(),Owner::Readback);
    g.task("written",Kind::Copy,{{r,Use::CopyDst,16,32}},noop);
    g.task("exported",Kind::Copy,{{r,Use::HostRead,16,32}},noop);
    g.compile();
    const auto exported=g.barriersBefore(1);
    check(exported.size()==1&&exported[0].bytes.offset==16&&exported[0].bytes.bytes==32&&
          exported[0].dst.memory.stages==VK_PIPELINE_STAGE_2_HOST_BIT&&
          exported[0].dst.memory.access==VK_ACCESS_2_HOST_READ_BIT&&
          exported[0].hazards().readAfterWrite&&!exported[0].hazards().writeAfterWrite,
          "readback export must cover host visibility without an unrelated future write");
    g.reset();
    r=g.buffer("empty readback",slice(),Owner::Readback);
    g.task("export",Kind::Copy,{{r,Use::HostRead}},noop);
    rejects([&]{g.compile();},"Export initialized its own readback");
}
void descriptorPadding(){
    Graph g;
    auto validate=[&](uint32_t prefix,VkDeviceSize base){
        g.reset();
        auto v=slice();v.offset=base;
        const auto id=g.buffer("raw",v);
        Binding command{id,Use::StorageRead,32,12,{},prefix};
        const auto payload=g.resolve(command);
        check(payload.offset==base+32&&payload.bytes==12,"prefix expanded the shader input");
        g.task("generate",Kind::Compute,{{id,Use::StorageWrite,0,64}},noop);
        g.task("validate",Kind::Compute,{command},noop);
        g.compile();
        const auto b=g.barriersBefore(1);
        check(b.size()==1&&b[0].bytes.offset==32-prefix&&b[0].bytes.bytes==12+prefix&&
              b[0].hazards().readAfterWrite,"storage descriptor visibility does not match prefix");
    };
    for(auto prefix:{0u,4u,8u,12u,16u,32u}){
        validate(prefix,64);
        validate(prefix,256);
    }
    check(g.stats().compilations==6&&g.stats().cacheHits==6,"descriptor prefix missing from cache key");
    g.reset();
    const auto id=g.buffer("sparse",slice(),Owner::Persistent);
    Binding read{id,Use::StorageRead,12,12,{},12};
    rejects([&]{g.resolve({id,Use::StorageWrite,12,12,{},4});},"write with read padding");
    rejects([&]{g.resolve({id,Use::StorageRead,4,12,{},8});},"prefix before imported range");
    rejects([&]{g.task("conflict",Kind::Compute,{read,{id,Use::StorageWrite,0,4}},noop);},
            "prefix overlaps simultaneous write");
    g.task("partial fill",Kind::Copy,{{id,Use::CopyDst,0,4},{id,Use::CopyDst,12,12}},noop);
    g.task("validate",Kind::Compute,{read},noop);
    g.compile();
    auto batch=g.barriersBefore(1);
    auto ranges=g.initialized(id);
    check(batch.size()==2&&batch[0].bytes.offset==0&&batch[0].bytes.bytes==4&&
          batch[1].bytes.offset==12&&batch[1].bytes.bytes==12,"lost sparse padding barrier");
    check(ranges.size()==2&&ranges[0].bytes==4&&ranges[1].offset==12&&ranges[1].bytes==12,
          "padding initialized a gap");
    g.reset();
    read.resource=g.buffer("overwrite padding",slice());
    g.task("payload",Kind::Copy,{{read.resource,Use::CopyDst,12,12}},noop);
    g.task("validate",Kind::Compute,{read},noop);
    g.task("overwrite",Kind::Copy,{{read.resource,Use::CopyDst,0,12}},noop);
    g.compile();
    batch=g.barriersBefore(2);
    check(batch.size()==1&&batch[0].hazards().writeAfterRead,"missing overwrite dependency on padding");
    g.reset();
    read.resource=g.buffer("partial",slice());
    g.task("missing word",Kind::Copy,{{read.resource,Use::CopyDst,0,20}},noop);
    g.task("validate",Kind::Compute,{read},noop);
    rejects([&]{g.compile();},"padding excused uninitialized command payload");
}
void persistent(){
    Graph g;
    auto v=slice();
    std::array<ByteRange,2> ready{{{0,64},{80,32}}};
    v.initialized=ready;
    rejects([&]{g.buffer("slot",v);},"slot pretends previous contents");
    auto id=g.buffer("kept",v,Owner::Persistent);
    g.task("use",Kind::Compute,{{id,Use::StorageRead,0,64},{id,Use::StorageUpdate,80,32}},noop);
    g.task("close gap",Kind::Copy,{{id,Use::CopyDst,64,16}},noop);
    g.compile();
    auto ranges=g.initialized(id);
    check(ranges.size()==1&&ranges.front().offset==0&&ranges.front().bytes==112,"merge adjacent writes");
    g.reset();
    ready[1]={81,32};
    id=g.buffer("kept",v,Owner::Persistent);
    g.task("use",Kind::Compute,{{id,Use::StorageRead,0,64},{id,Use::StorageUpdate,80,32}},noop);
    g.task("close gap",Kind::Copy,{{id,Use::CopyDst,64,16}},noop);
    rejects([&]{g.compile();},"uninitialized byte through persistent cache");
}
void reuse(){
    Graph g;
    Producer prior{};
    prior.writes={VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT};
    for(auto owner:{Owner::Slot,Owner::Transient,Owner::Initialize}){
        for(auto recycled:{false,true}){
            g.reset();
            auto id=g.buffer("target",slice(),owner,recycled?prior:Producer{});
            g.task("copy",Kind::Copy,{{id,Use::CopyDst}},noop);
            g.compile();
            const auto before=g.barriersBefore(0);
            check(before.size()==unsigned(recycled)&&(!recycled||before[0].hazards().writeAfterWrite),
                  "reuse inherited incorrect scope");
        }
        g.reset();
        auto id=g.buffer("reused bytes",slice(),owner,prior);
        g.task("read stale",Kind::Compute,{{id,Use::StorageRead}},noop);
        rejects([&]{g.compile();},"recycled bytes marked initialized");
    }
    g.reset();
    rejects([&]{g.buffer("persistent",slice(),Owner::Persistent,prior);},"unexpected slot reuse metadata");
    prior.writes.access=VK_ACCESS_2_TRANSFER_READ_BIT;
    rejects([&]{g.buffer("invalid scope",slice(),Owner::Slot,prior);},"recycled write without write access");
}
void observation(){
    Graph g;
    rejects([&]{g.barriersBefore(0);},"diagnostics before compile");
    rejects([&]{g.synchronization();},"missing plan reported as an empty plan");
    for(uint32_t frame=0;frame<2;++frame){
        g.reset();
        auto view=slice();
        view.handle=handle<VkBuffer>(9+frame);view.identity=100+frame;
        auto id=g.buffer("span",view);
        g.task("upload",Kind::Copy,{{id,Use::CopyDst}},noop);
        g.task("left storage",Kind::Compute,{{id,Use::StorageRead,0,64}},noop);
        g.task("left indirect",Kind::Graphics,{{id,Use::Indirect,0,64}},noop);
        g.task("split update",Kind::Compute,{{id,Use::StorageUpdate,32,64}},noop);
        g.task("overwrite",Kind::Compute,{{id,Use::StorageWrite,32,64}},noop);
        g.cut("stamp",noop);
        g.compile();
        auto r=g.synchronization();
        auto life=g.lifetimes()[id.index];
        check(life.first==0&&life.last==4&&g.barriersBefore(0).empty()&&g.barriersBefore(2).empty()&&
              g.barriersBefore(5).empty(),"incorrect resource lifetime or batch");
        auto first=g.barriersBefore(1);
        check(first.size()==1&&first[0].id==id.index&&first[0].bytes.offset==0&&first[0].bytes.bytes==64&&
              first[0].dst.memory.stages==(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT)&&
              first[0].hazards().readAfterWrite,"scope of later indirect reader was lost");
        auto update=g.barriersBefore(3);
        check(update.size()==2&&update[0].bytes.offset==32&&update[0].bytes.bytes==32&&
              update[0].hazards().writeAfterRead&&!update[0].hazards().readAfterWrite&&
              update[1].bytes.offset==64&&update[1].bytes.bytes==32&&
              update[1].hazards().readAfterWrite&&update[1].hazards().writeAfterWrite,
              "mixed producer attribution failed");
        check(r.batches==3&&r.buffers==4&&!r.images&&r.readAfterWrite==2&&r.writeAfterRead==2&&
              r.writeAfterWrite==2&&!r.layoutChanges&&!r.unclassified,"hazard summary");
        rejects([&]{g.barriersBefore(6);},"out-of-bounds barrier ordinal");
    }
    check(g.stats().cacheHits==1,"diagnostic invalidated the cache");
}
struct WindowCost {
    uint64_t plans{},hits{};
    double ns{};
};
WindowCost windows(uint32_t count,uint32_t samples){
    Graph g;
    constexpr uint32_t warmup=192;
    using Clock=std::chrono::steady_clock;
    Clock::time_point start{};
    for(uint32_t i=0;i<warmup+samples;++i){
        if(i==warmup)start=Clock::now();
        const auto base=VkDeviceSize((i*37)%count)*512;
        g.reset();
        const auto storage=handle<VkBuffer>(73);
        const auto data=g.buffer("window",{storage,base,384,usage});
        const auto commands=g.buffer("indirect",{storage,base+384,128,usage});
        g.task("generate",Kind::Compute,{{data,Use::StorageWrite,32,128},{commands,Use::StorageWrite}},noop);
        g.task("modify",Kind::Compute,{{data,Use::StorageUpdate,64,64},{data,Use::StorageWrite,208,56}},noop);
        g.task("consume",Kind::Graphics,{{data,Use::StorageRead,32,128},{commands,Use::Indirect,4,12}},noop);
        g.compile();
    }
    auto ns=std::chrono::duration<double,std::nano>(Clock::now()-start).count()/samples;
    const auto batch=g.barriersBefore(2);
    const auto lastBase=VkDeviceSize(((warmup+samples-1)*37)%count)*512;
    const auto actual=g.resolve(g.bindings(g.tasks()[2]).back());
    check(batch.size()==4&&batch[3].bytes.offset==4&&batch[3].bytes.bytes==12&&
          actual.offset==lastBase+388&&actual.bytes==12,"stale absolute offset in a compiled plan");
    std::printf("windows=%u samples=%u warmup=%u plans=%llu hits=%llu ns=%.3f\n",count,samples,warmup,
                (unsigned long long)g.stats().compilations,(unsigned long long)g.stats().cacheHits,ns);
    return {g.stats().compilations,g.stats().cacheHits,ns};
}
void aliasChecks(){
    Graph g;
    constexpr uint32_t n=64;
    for(uint32_t i=0;i<n;++i){
        g.reset();
        const VkDeviceSize start=256+512*i;
        const auto storage=handle<VkBuffer>(11);
        const auto a=g.buffer("first",{storage,start,192,usage});
        rejects([&]{g.buffer("overlap front",{storage,start-1,2,usage});},"prefix overlap");
        rejects([&]{g.buffer("overlap end",{storage,start+191,2,usage});},"suffix overlap");
        rejects([&]{g.buffer("enclosing",{storage,start-1,194,usage});},"enclosing import");
        auto b=g.buffer("adjacent",{storage,start+192,128,usage});
        rejects([&]{g.resolve({a,Use::StorageRead,191,2});},"crossed view boundary");
        rejects([&]{g.task("overlap",Kind::Compute,{{a,Use::StorageWrite,0,64},
            {a,Use::StorageRead,63,2}},noop);},"single byte read-write collision");
        auto misaligned=g.buffer("misaligned",{storage,start+321,128,usage});
        rejects([&]{g.task("bad command",Kind::Graphics,{{misaligned,Use::Indirect,0,12}},noop);},
                "absolute indirect alignment skipped");
        g.task("write adjacent",Kind::Compute,{{a,Use::StorageWrite,0,64},{a,Use::StorageWrite,64,64},
            {b,Use::StorageWrite,16,32}},noop);
        g.task("read overlapping",Kind::Compute,{{a,Use::StorageRead,32,64},{a,Use::StorageRead,48,64},
            {b,Use::StorageRead,16,32}},noop);
        g.compile();
        const auto batch=g.barriersBefore(1);
        check(batch.size()==2&&batch[0].bytes.offset==32&&batch[0].bytes.bytes==80&&
              batch[1].bytes.offset==16&&batch[1].bytes.bytes==32,"incorrect coalesced window");
    }
    std::printf("alias_groups=%u accepted_tasks=%u rejected=%u\n",n,n*2,n*6);
}
uint32_t holes(Owner owner){
    Graph g;
    std::array<ByteRange,8> ready{};
    for(uint32_t i=0;i<ready.size();++i)ready[i]={i*128,64};
    auto a=g.buffer("mixed",{handle<VkBuffer>(12),512,2048,usage,ready},owner);
    for(const auto range:ready)g.task("fill gap",Kind::Copy,{{a,Use::CopyDst,range.offset+64,64}},noop);
    g.task("fill tail",Kind::Copy,{{a,Use::CopyDst,1024,1024}},noop);
    g.task("consume",Kind::Compute,{{a,Use::StorageRead}},noop);
    g.compile();
    uint32_t count{};
    for(uint32_t i=0;i<9;++i)count+=uint32_t(g.barriersBefore(i).size());
    const auto read=g.barriersBefore(9);
    const auto initialized=g.initialized(a);
    check(read.size()==16&&initialized.size()==1&&initialized[0].bytes==2048,"partitions during first fill");
    for(const auto& transition:read)check(transition.hazards().readAfterWrite,"reader dependency lost");
    std::printf("history=%d runs=8 holes=9 initial_barriers=%u reader_barriers=%zu\n",
                int(owner==Owner::History),count,read.size());
    return count;
}
void largeTable(){
    Graph graph;
    std::array<VkImageLayout,4200> layouts{};
    std::vector<Binding> bindings;
    auto add=[&](size_t index,size_t storage){
        return graph.image("sample",{handle<VkImage>(1+index),&layouts.at(storage),
            VK_FORMAT_R8G8B8A8_UNORM,{4,4},VK_IMAGE_ASPECT_COLOR_BIT,1,1,1,
            VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT});
    };
    for(size_t i=0;i<4100;i++)bindings.push_back({add(i,4100-i),Use::Sample});
    rejects([&]{add(1,4198);},"duplicate handle in large import");
    rejects([&]{add(4101,1);},"duplicate layout in large import");
    check(add(4101,4198).index==4100,"rejected imports reserved a handle or layout");
    for(size_t i:{0u,7u,16u,129u,1024u,4099u,4101u})
        rejects([&]{add(i,4199);},"image lookup lost an entry after growth");
    bindings.push_back(bindings.front());
    graph.validateBindings(bindings);
    bindings.back().use=Use::CopyDst;
    rejects([&]{graph.validateBindings(bindings);},"overlap hidden by table lookup");
    bindings.back()={bindings[4096].resource,Use::CopyDst};
    rejects([&]{graph.validateBindings(bindings);},"overlap hidden by collision");
    graph.reset();
    auto next=add(1,1);
    check(next.index==0,"image lookup survived reset");
    rejects([&]{graph.validateBindings(bindings);},"stale table epoch");
    // Buffer and image handles live in different Vulkan namespaces. Mix
    // them during growth and vary only the high bits of image handles.
    Graph mixed;
    for(size_t i=0;i<256;++i){
        auto buffer=slice();
        const auto id=(i+1)<<16;
        buffer.handle=handle<VkBuffer>(id);
        mixed.buffer("buffer",buffer);
        ImageView view{handle<VkImage>(id),&layouts[i],VK_FORMAT_R8G8B8A8_UNORM,{4,4},
                       VK_IMAGE_ASPECT_COLOR_BIT,1,1,1,VK_IMAGE_USAGE_SAMPLED_BIT};
        check(mixed.image("image",view).index==2*i+1,"mixed image import");
        view.layout=&layouts.back();
        view.handle=handle<VkImage>(1u<<16);
        rejects([&]{mixed.image("first",view);},"duplicate in a mixed graph");
    }
}
void images(){
    Graph g;
    std::array<VkImageLayout,6> layouts{};
    ImageView v{handle<VkImage>(42),layouts.data(),VK_FORMAT_R8G8B8A8_UNORM,{16,8},
        VK_IMAGE_ASPECT_COLOR_BIT,2,3,1,VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT,layouts};
    auto missing=v;missing.usage=0;
    rejects([&]{g.image("missing usage",missing);},"Implicit image usage");
    auto id=g.image("array",v);
    auto alias=v;alias.handle=handle<VkImage>(43);alias.layers=1;
    alias.layouts=std::span(layouts).subspan(2,3);alias.layout=alias.layouts.data();
    rejects([&]{g.image("alias",alias);},"Overlapping image layout storage");
    auto area=[&](uint32_t mip,uint32_t layer,Use u){
        return Binding{id,u,0,VK_WHOLE_SIZE,{v.aspect,mip,1,layer,1}};
    };
    auto several=area(1,0,Use::Sample);
    several.subresources.layerCount=VK_REMAINING_ARRAY_LAYERS;
    several.subresources.levelCount=VK_REMAINING_MIP_LEVELS;
    auto actual=g.imageRange(several);
    check(actual.layerCount==2&&actual.levelCount==2,"remaining ranges");
    rejects([&]{g.imageRange(area(3,0,Use::Sample));},"mip bounds");
    rejects([&]{g.imageRange(area(0,2,Use::Sample));},"layer bounds");
    rejects([&]{g.imageRange(area(0,0,Use::StorageRead));},"missing storage usage");
    rejects([&]{g.imageRange({id,Use::StorageRead,0,VK_WHOLE_SIZE,{},4});},"image with read padding");
    rejects([&]{g.imageRange({id,Use::CopyDst,1});},"image byte offset");
    auto written=several;written.use=Use::CopyDst;
    rejects([&]{g.task("alias",Kind::Copy,{written,area(2,1,Use::CopyDst)},noop);},"overlapping writes");
    auto first=area(1,0,Use::CopyDst),second=area(2,1,Use::CopyDst);
    g.task("corners",Kind::Copy,{first,second},noop);
    g.task("read all",Kind::Graphics,{several,area(2,1,Use::Sample)},noop);
    rejects([&]{g.compile();},"missed uninitialized mip");
    g.reset();id=g.image("array",v);
    g.task("write",Kind::Copy,{area(1,0,Use::CopyDst),area(2,1,Use::CopyDst)},noop);
    g.task("read",Kind::Graphics,{area(1,0,Use::Sample),area(2,1,Use::Sample),area(2,1,Use::Sample)},noop);
    g.compile();
    auto r=g.synchronization();
    check(r.images==4&&r.layoutChanges==4&&r.layoutOnly==2&&r.readAfterWrite==2&&!r.unclassified,
          "image barriers must distinguish initial layout transitions from hazards");
    const auto batch=g.barriersBefore(1);
    check(batch.size()==2&&batch[0].subresources.baseMipLevel==1&&batch[0].subresources.baseArrayLayer==0&&
          batch[1].subresources.baseMipLevel==2&&batch[1].subresources.baseArrayLayer==1,
          "image barrier subresources");
    layouts[5]=VK_IMAGE_LAYOUT_GENERAL;
    rejects([&]{g.compile();},"changed second layer after compile");
    g.reset();v.layouts={};id=g.image("whole",v);
    rejects([&]{g.imageRange(area(0,1,Use::CopyDst));},"slice without layout state");
}
}
int main(int argc,char** argv){
    try{
        bool timing=argc==2&&std::string_view(argv[1])=="--timing";
        check(argc==1||timing,"expected no arguments or --timing");
        bytes();descriptorPadding();persistent();reuse();observation();images();largeTable();aliasChecks();
        const auto persistentHoles=holes(Owner::Persistent),historyHoles=holes(Owner::History);
        const uint32_t samples=timing?12288:128;
        for(uint32_t count:{1u,3u,64u}){
            auto result=windows(count,samples);
            if(!timing)check(result.plans==1&&result.hits==191+samples,"window missed the shared plan");
        }
        if(!timing)check(!persistentHoles&&!historyHoles,"empty range inherited another range's scope");
        return 0;
    }
    catch(std::exception& e){std::fprintf(stderr,"GPU ranges: %s\n",e.what());return 1;}
}
