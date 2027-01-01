#include "gpu/graph/Graph.hpp"
#include "gpu/Device.hpp"
#include <array>
#include <cstdlib>
#include <new>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <vector>
using namespace studio::gpu;
// Single-threaded CPU test only. No allocator interposition in the player.
static thread_local size_t allocations{};
void* operator new(size_t size) {
    if(void* ptr=std::malloc(size?size:1)){++allocations;return ptr;}
    throw std::bad_alloc();
}
void operator delete(void* ptr) noexcept{std::free(ptr);}
void operator delete(void* ptr,size_t) noexcept{std::free(ptr);}
namespace {
void check(bool value,const char* reason){if(!value)throw std::runtime_error(reason);}
template<class F>void rejects(F f,const char* reason){
    try{f();}catch(const std::exception&){return;}
    throw std::runtime_error(reason);
}
template<class T>T handle(uintptr_t id){return reinterpret_cast<T>(id);}
constexpr auto noop=[](VkCommandBuffer){};
Queue queue{handle<VkDevice>(100),handle<VkQueue>(101),2};
Producer external{queue,{VK_PIPELINE_STAGE_2_COPY_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT},17};
constexpr VkBufferUsageFlags mockUsage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|
    VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|
    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR|
    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR;
BufferView buffer(uint32_t id){return {handle<VkBuffer>(id),0,8192,mockUsage};}
ImageView image(uint32_t id,VkImageLayout& layout){
    return {handle<VkImage>(id),&layout,VK_FORMAT_R16G16B16A16_SFLOAT,{1280,720},VK_IMAGE_ASPECT_COLOR_BIT,2,1,1,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
}
void frame(Graph& g,uint32_t slot,bool record,bool capture,VkImageLayout& layout){
    g.reset();
    auto a=g.buffer("producer",buffer(1),Owner::External,external);
    auto b=g.buffer("vertices",buffer(2+slot));
    auto c=g.image("stereo",image(20+slot,layout));
    auto d=g.buffer("indirect",buffer(7+slot));
    g.task("skin",Kind::Compute,{{a,Use::StorageRead},{b,Use::StorageWrite}},noop);
    g.task("cull",Kind::Compute,{{a,Use::StorageRead},{d,Use::StorageWrite}},noop);
    if(record)g.cut("deformed",noop);
    g.task("scene",Kind::Graphics,{{b,Use::Vertex},{d,Use::Indirect},{c,Use::Color}},noop);
    if(capture){
        auto output=g.buffer("readback",buffer(13+slot),Owner::Readback);
        g.task("copy",Kind::Copy,{{c,Use::CopySrc},{output,Use::CopyDst}},noop);
        g.task("export",Kind::Copy,{{output,Use::HostRead}},noop);
    }
    g.compile();
}
void sampledAliases(){
    Graph g(queue);
    std::array<VkImageLayout,6> layouts{};
    auto im=image(55,layouts[0]);
    im.layers=3;im.mips=2;im.layouts=layouts;
    im.usage|=VK_IMAGE_USAGE_STORAGE_BIT;
    const auto id=g.image("layers",im);
    Binding pair{id,Use::StorageWrite,0,VK_WHOLE_SIZE,{VK_IMAGE_ASPECT_COLOR_BIT,1,1,1,2}};
    Binding single{id,Use::Sample,0,VK_WHOLE_SIZE,{VK_IMAGE_ASPECT_COLOR_BIT,1,1,2,1}};
    g.task("produce",Kind::Compute,{pair},noop);
    rejects([&]{g.task("read and write",Kind::Compute,{pair,single},noop);},"sampled writer alias");
    pair.use=Use::StorageRead;
    rejects([&]{g.task("dual layout",Kind::Compute,{pair,single},noop);},"incompatible image layouts");
    pair.use=Use::Sample;
    g.task("array and slice",Kind::Compute,{single,pair},noop);
    g.task("reverse ports",Kind::Compute,{pair,single},noop);
    g.compile();
    check(g.tasks().size()==3&&g.barriersBefore(2).empty(),"Duplicate sampled transition");
    uint32_t cells=0;
    for(const auto& t:g.barriersBefore(1)){
        check(t.hazards().readAfterWrite&&t.dst.layout==VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
              "Missing sampled producer edge");
        cells+=t.subresources.layerCount*t.subresources.levelCount;
    }
    check(cells==2,"Double counted sampled overlap");
}
void meshContracts(){
    auto capable=queue;capable.meshShader=true;
    auto dedicated=capable;dedicated.computeOnly=true;
    auto run=[](Queue q,Use geometry){
        Graph g(q);
        auto a=g.buffer("visible",buffer(1));
        auto b=g.buffer("grid",buffer(2));
        g.task("compact",Kind::Compute,{{a,Use::StorageWrite},{b,Use::StorageWrite}},noop);
        g.task("mesh",Kind::Mesh,{{a,geometry},{b,Use::Indirect}},noop);
        g.compile();
        VkPipelineStageFlags2 stages{};
        for(auto& edge:g.barriersBefore(1)){
            check(edge.hazards().readAfterWrite,"Missing mesh producer");
            stages|=edge.dst.memory.stages;
        }
        constexpr auto expected=VK_PIPELINE_STAGE_2_PRE_RASTERIZATION_SHADERS_BIT|
            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT|VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
        check((stages&expected)==expected,"Missing mesh shader or indirect destination scope");
    };
    run(capable,Use::StorageRead);
    rejects([&]{run(queue,Use::StorageRead);},"Disabled mesh queue");
    rejects([&]{run(dedicated,Use::StorageRead);},"Dedicated mesh queue");
    rejects([&]{run(capable,Use::Vertex);},"Fixed-function inputs on mesh queue");
}
void rayContracts(){
    auto capable=queue;
    capable.accelerationStructure=capable.rayQuery=true;
    auto query=[](Queue q,Use use){
        Graph g(q);
        auto as=g.buffer("hierarchy",buffer(8),Owner::Static);
        g.task("query",Kind::Compute,{{as,use}},noop);
        g.compile();
    };
    rejects([&]{query(queue,Use::QueryAS);},"Inline query accepted without support");
    rejects([&]{query(capable,Use::TraceAS);},"Trace pipeline enabled by inline queries");
    query(capable,Use::QueryAS);
    auto onlyBuild=capable;onlyBuild.rayQuery=false;
    rejects([&]{query(onlyBuild,Use::QueryAS);},"Build support alone enabled a query");
    rejects([&]{
        Graph g(capable);
        auto vertices=g.buffer("vertices",buffer(1),Owner::Static);
        g.task("build",Kind::Build,{{vertices,Use::BuildInput}},noop);
        g.compile();
    },"Geometry without a device address was accepted");
    rejects([&]{
        Graph g(capable);
        auto v=buffer(1);v.usage|=VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        auto scratch=g.buffer("scratch",v,Owner::Transient);
        g.task("build",Kind::Build,{{scratch,Use::BuildScratch}},noop);
        g.task("read scratch",Kind::Compute,{{scratch,Use::StorageRead}},noop);
        g.compile();
    },"Reused scratch memory treated as initialized payload");
}
void costs(){
    constexpr auto text="Preparing a draw before the frame has retired is invalid";
    constexpr size_t n=4096;
    void(*volatile converted)(bool,const std::string&)=studio::ensure;
    auto start=allocations;
    for(size_t i=0;i<n;++i)converted(true,text);
    const auto legacy=allocations-start;
    start=allocations;
    for(size_t i=0;i<n;++i)studio::ensure(true,text);
    const auto direct=allocations-start;
    check(!direct,"Literal diagnostics allocated on success");
    try{studio::ensure(false,std::string(text));check(false,"Temporary diagnostic omitted");}
    catch(const std::runtime_error& e){check(std::string_view(e.what())==text,"Invalid diagnostic");}
    Graph g(queue);
    VkImageLayout layout=VK_IMAGE_LAYOUT_UNDEFINED;
    frame(g,0,true,true,layout);
    frame(g,1,true,false,layout);
    start=allocations;
    for(uint32_t i=0;i<n;++i)frame(g,i%3,true,i%5==0,layout);
    const auto schedule=allocations-start;
#if !defined(_DEBUG) && !defined(_GLIBCXX_DEBUG)
    check(!schedule,"Unexpected host allocations for hot graph declarations");
#endif
    std::printf("checks n=%zu string_allocations=%zu literal_allocations=%zu schedule_allocations=%zu\n",n,legacy,direct,schedule);
}
void suite(){
    Graph g(queue);
    VkImageLayout layout=VK_IMAGE_LAYOUT_UNDEFINED;
    frame(g,0,true,true,layout);
    check(g.tasks().size()==6&&g.tasks()[2].kind==Kind::Boundary&&g.tasks().back().kind==Kind::Copy,"producer or observable order");
    check(g.lifetimes()[2].first==3&&g.lifetimes()[2].last==4,"stereo lifetime");
    check(g.lifetimes()[0].first==0&&g.lifetimes()[0].last==1,"producer lifetime");
    const auto stale=g.bindings(g.tasks().front()).front().resource;
    frame(g,1,true,true,layout);
    check(g.stats().cacheHits==1,"cache should rebind handles");
    layout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    frame(g,2,true,true,layout);
    check(g.stats().compilations==2,"initial layout must affect key");
    layout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    // Reject changes made by an untracked participant before Vulkan recording.
    // No Vulkan command is submitted on this invalid path.
    rejects([&]{g.compile();},"layout mutated after compile");
    frame(g,0,false,false,layout);
    check(g.tasks().size()==3&&g.tasks().back().kind==Kind::Graphics,"uncaptured task order");
    g.reset();
    rejects([&]{g.task("stale",Kind::Compute,{{stale,Use::StorageRead}},noop);},"stale id accepted");
    auto a=g.buffer("a",buffer(1));
    rejects([&]{g.buffer("b",{buffer(1).handle,128,512,mockUsage});},"overlapping ranges accepted");
    rejects([&]{g.task("dup",Kind::Compute,{{a,Use::StorageRead},{a,Use::StorageWrite}},noop);},"ambiguous alias");
    rejects([&]{g.task("bad",Kind::Compute,{{a,Use::StorageRead}},noop);g.compile();},"uninitialized read accepted");
    g.reset();
    auto wrong=external;wrong.queue.family++;
    rejects([&]{g.buffer("foreign",buffer(1),Owner::External,wrong);},"foreign queue accepted");
    wrong=external;wrong.version=0;
    rejects([&]{g.buffer("no version",buffer(1),Owner::External,wrong);},"unversioned producer");
    wrong=external;wrong.writes.access=VK_ACCESS_2_TRANSFER_READ_BIT;
    rejects([&]{g.buffer("no write",buffer(1),Owner::External,wrong);},"read declared as write");
    rejects([&]{g.buffer("unowned",buffer(1),Owner::Slot,external);},"unowned producer");
    auto invalid=image(37,layout);invalid.samples=3;
    rejects([&]{g.image("invalid samples",invalid);},"bad sample count");
    invalid.samples=4;invalid.mips=2;
    rejects([&]{g.image("mip MSAA",invalid);},"MSAA with mip levels");
    a=g.buffer("external",buffer(1),Owner::External,external);
    rejects([&]{g.task("bad write",Kind::Compute,{{a,Use::StorageWrite}},noop);g.compile();},"producer lease write");
    g.reset();
    a=g.buffer("read",buffer(2),Owner::Readback);
    rejects([&]{g.task("missing export",Kind::Copy,{{a,Use::CopyDst}},noop);g.compile();},"missing host export");
    g.reset();
    a=g.buffer("exported",buffer(2),Owner::Readback);
    g.task("copy",Kind::Copy,{{a,Use::CopyDst}},noop);
    g.task("export",Kind::Copy,{{a,Use::HostRead}},noop);
    g.task("overwrite",Kind::Copy,{{a,Use::CopyDst}},noop);
    rejects([&]{g.compile();},"overwrite after host export accepted");
    auto start=std::chrono::steady_clock::now();
    constexpr auto n=3000u;
    for(uint32_t i=0;i<n;i++)frame(g,i%3,true,i%5==0,layout);
    auto elapsed=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();
    std::printf("%s n=%u us=%.3f plans=%llu hits=%llu\n","sync",n,elapsed/n,
        (unsigned long long)g.stats().compilations,(unsigned long long)g.stats().cacheHits);
}
}
int main(){
    try{
        costs();
        sampledAliases();
        rayContracts();
        meshContracts();
        suite();
        return 0;
    }catch(std::exception& e){std::fprintf(stderr,"GPU contract: %s\n",e.what());return 1;}
}
