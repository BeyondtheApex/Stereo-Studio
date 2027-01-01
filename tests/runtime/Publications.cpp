#include "gpu/graph/Publications.hpp"
#include <array>
#include <cstdio>
#include <optional>
#include <stdexcept>

namespace {
using namespace studio;
using namespace studio::gpu;
void check(bool ok){if(!ok)throw std::runtime_error("Unexpected publication");}
uint32_t failures=0;
template<class F> void rejects(F&& f){
    try{f();}catch(const std::exception&){++failures;return;}
    throw std::runtime_error("Accepted an invalid publication");
}
void horizons(){
    using namespace resources;
    constexpr Series source({12,4,2});
    const TickSample first{{12,4,2},4},late{{12,4,6},11};
    check(source.select({},first,4)==Selection::Fresh);
    check(source.select(first,first,4)==Selection::Unchanged);
    check(source.select(first,late,10)==Selection::Future);
    check(source.select(first,late,11)==Selection::Fresh);
    check(source.select(first,late,3)==Selection::OldEpoch);
    check(source.select(late,first,11)==Selection::OldEpoch);
    check(source.select(first,{{12,4,2},5},5)==Selection::OldEpoch);
    check(source.select(first,{{12,4,3},4},5)==Selection::OldEpoch);
    for(Version stale:std::array{Version{},Version{11,4,2},Version{12,5,2},Version{12,4,2,1}}){
        check(!source.usable({stale,4},4));
        check(source.select({stale,4},first,4)==Selection::OldEpoch);
        check(source.select(first,{stale,11},4)==Selection::OldEpoch);
    }
}
void host(){
    using namespace resources;
    const Version v{11,2,99};
    const std::array<uint32_t,3> a{1,3,5};
    const std::array<uint32_t,2> b{8,13};
    std::array<Segment<uint32_t>,3> ranges{{{0,a},{3,{}},{3,b}}};
    HostView<uint32_t> view{v,5,ranges};
    std::array<uint32_t,6> result{};
    auto bytes=std::as_writable_bytes(std::span(result));
    rejects([&]{view.write(bytes,{11,3,99});});
    rejects([&]{view.write(bytes,{12,2,99});});
    rejects([&]{view.write(bytes,{11,2,98});});
    rejects([&]{view.write(bytes.first(19),v);});
    for(auto first:{1u,4u,UINT32_MAX}){
        ranges[2].first=first;
        rejects([&]{view.write(bytes,v);});
    }
    ranges[2].first=3;
    view.count=6;
    rejects([&]{view.write(bytes,v);});
    check(result==std::array<uint32_t,6>{});
    view.count=5;
    check(view.layout().bytes()==20);
    view.write(bytes,v);
    check(result==std::array<uint32_t,6>{1,3,5,8,13,0});
    HostView<uint32_t>{v,0,{}}.write({},v);
    rejects([&]{HostView<uint32_t>{{},0,{}}.write({},{});});
    static_assert(!Rows{4,UINT32_MAX,UINT32_MAX}.fits(UINT32_MAX));
}
void published(){
    Queue q{reinterpret_cast<VkDevice>(1),reinterpret_cast<VkQueue>(2),0};
    Graph g(q),other(q);
    Publications table,foreign;
    auto raw=table.declare("sensor.points","xyz.v2",16);
    auto alias=table.declare("sensor.slice","xyz.v2",16);
    auto unknown=foreign.declare("sensor.points","xyz.v2",16);
    rejects([&]{table.declare("sensor.points","xyz.v2",16);});
    rejects([&]{table.declare("points","xyz.v2",15);});
    rejects([&]{table.declare("../bad","xyz.v2",16);});
    rejects([&]{table.resolve("sensor.points","xyz.v1");});
    rejects([&]{table.resolve("missing","xyz.v2");});
    auto port=table.resolve("sensor.points","xyz.v2");
    check(port==raw);
    const auto flags=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    BufferView root{reinterpret_cast<VkBuffer>(3),64,80,flags};
    Producer p{q,{VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT},99,11,2};
    auto bind=[&]{return g.buffer("positions",root,Owner::External,p);};
    Publication src{bind(),{11,2,99},{16,16,4},0};
    rejects([&]{(void)table.read(g,port);});
    rejects([&]{table.publish(g,unknown,src);});
    rejects([&]{table.publish(g,port,{src.id,{11,3,99},src.rows});});
    rejects([&]{table.publish(g,port,{src.id,{11,2,99,1},src.rows});});
    rejects([&]{table.publish(g,port,{src.id,src.version,src.rows,0,98,55});});
    rejects([&]{table.publish(g,port,{src.id,src.version,{16,16,5}});});
    rejects([&]{table.publish(g,port,{src.id,src.version,{16,4,4}});});
    rejects([&]{table.publish(g,port,{src.id,src.version,{1,16,4}});});
    rejects([&]{table.publish(g,port,{src.id,src.version,src.rows,16});});
    rejects([&]{table.publish(other,raw,src);});
    std::optional<Publications> reloaded(std::in_place);
    auto old=reloaded->declare("sensor.points","xyz.v2",16);
    auto fresh=reloaded.emplace().declare("sensor.points","xyz.v2",16);
    check(old!=fresh);
    rejects([&]{reloaded->publish(g,old,src);});
    reloaded->publish(g,fresh,src);
    rejects([&]{(void)reloaded->read(g,old);});
    table.publish(g,port,src);
    table.publish(g,alias,{src.id,src.version,{32,16,3}});
    rejects([&]{table.publish(g,raw,src);});
    rejects([&]{(void)table.read(other,port);});
    auto& a=table.read(g,alias);
    check(a.id.index==src.id.index&&a.rows.bytes()==48&&g.resources().size()==1);
    auto use=[&]{
        g.task("consumer",Kind::Compute,{{table.read(g,port).id,Use::StorageRead}},[](VkCommandBuffer){});
        g.compile();
    };
    use();
    g.reset();
    rejects([&]{(void)table.read(g,alias);});
    rejects([&]{table.publish(g,raw,src);});
    ++p.version;
    ++src.version.sequence;
    src.id=bind();
    table.publish(g,raw,src);
    use();
    check(g.stats().compilations==1&&g.stats().cacheHits==1);
}
}
int main(){
    try{
        horizons();
        host();
        published();
        std::printf("Host and GPU publications passed, rejected %u stale or invalid cases\n",failures);
        return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
