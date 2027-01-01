#include "Visibility.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>

namespace studio::gpu::compute {
namespace {
using U=std::uint32_t;
constexpr U classifyCode[]{
#include "classifyVisibility.inc"
};
constexpr U prefixCode[]{
#include "prefixVisibility.inc"
};
constexpr U scatterCode[]{
#include "scatterVisibility.inc"
};
constexpr U lanes=64;
constexpr auto read=Use::StorageRead,write=Use::StorageWrite,update=Use::StorageUpdate;
constexpr std::array classifyAccess{read,read,write,write};
constexpr std::array prefixAccess{update,write,write};
constexpr std::array scatterAccess{read,read,read,write};
using Words=std::array<U,4>;

void require(bool condition,const char* message){
    if(!condition)throw std::invalid_argument(message);
}
} // namespace

VisibilityKernels::VisibilityKernels(VkDevice device,const VkPhysicalDeviceLimits& limits,VkPipelineCache cache):
    classify(device,limits,{classifyCode,"classifyVisibility",{lanes,1,1},classifyAccess,16},cache),
    prefix(device,limits,{prefixCode,"prefixVisibility",{128,1,1},prefixAccess,16},cache),
    scatter(device,limits,{scatterCode,"scatterVisibility",{lanes,1,1},scatterAccess,16},cache){}

namespace {
struct Wiring {
    std::array<Binding,4> classify;
    std::array<Binding,3> prefix;
    std::array<Binding,4> scatter;
    explicit Wiring(const VisibilityBindings& v):
        classify{v.spheres,v.planes,v.masks,v.blocks},
        prefix{v.blocks,v.command,v.status},
        scatter{v.masks,v.blocks,v.command,v.visible}{
        require(v.spheres.use==read&&v.planes.use==read&&v.masks.use==write&&v.blocks.use==write&&
                v.visible.use==write&&v.command.use==write&&v.status.use==write,"visibility access mismatch");
        prefix[0].use=update;
        for(size_t i=0;i<3;++i)scatter[i].use=read;
    }
};
U blockCount(U count){return count?count/lanes+U(count%lanes!=0):1;}
} // namespace

VisibilityStorage visibilityStorage(const VisibilityLimits& v){
    require(v.capacity&&v.vertices&&v.firstVertex<=UINT32_MAX-v.vertices,"invalid visibility draw capacity");
    require(v.views&&v.views<=32,"expected one to 32 visibility frusta");
    if(v.uniformRadius)require(std::isfinite(*v.uniformRadius)&&*v.uniformRadius>=0,"invalid sphere radius");
    const auto count=VkDeviceSize(std::max(1u,v.count));
    return {16*count,96ull*v.views,4*count,16ull*blockCount(v.count),8ull*v.capacity,16,4};
}

struct Visibility::State {
    Dispatch classify,prefix,scatter;
};

Visibility::Visibility(const VisibilityKernels& kernels,const Graph& graph,const VisibilityBindings& v,
                       const VisibilityLimits& limits){
    const auto shape=visibilityStorage(limits);
    const Wiring inputs(v);
    std::array<BufferView,7> ranges{};
    size_t n=0;
    auto exact=[&](Binding binding,VkDeviceSize bytes){
        auto view=graph.resolve(binding);
        require(view.bytes==bytes,"visibility view size mismatch");
        for(size_t i=0;i<n;++i){
            const auto& other=ranges[i];
            require(view.handle!=other.handle||view.offset>=other.offset+other.bytes||
                    other.offset>=view.offset+view.bytes,"overlapping visibility storage");
        }
        ranges[n++]=view;
    };
    exact(v.spheres,shape.spheres);
    exact(v.planes,shape.planes);
    exact(v.masks,shape.masks);
    exact(v.blocks,shape.blocks);
    exact(v.visible,shape.visible);
    exact(v.command,shape.command);
    exact(v.status,shape.status);
    const auto groups=blockCount(limits.count);
    const Words classify{limits.count,limits.views,std::bit_cast<U>(limits.uniformRadius.value_or(-1.0f)),0};
    const Words prefix{groups,limits.capacity,limits.vertices,limits.firstVertex};
    const Words scatter{limits.count,limits.capacity,0,0};
    state=std::make_shared<State>(State{
        Dispatch(kernels.classify,graph,inputs.classify,classify,Groups{groups,1,1}),
        Dispatch(kernels.prefix,graph,inputs.prefix,prefix,Groups{1,1,1}),
        Dispatch(kernels.scatter,graph,inputs.scatter,scatter,
                 Groups{blockCount(std::max(limits.count,limits.capacity)),1,1})});
}
void Visibility::add(Graph& graph)const{
    require(bool(state),"missing visibility state");
    state->classify.add(graph,"Test sphere visibility");
    state->prefix.add(graph,"Prefix visible blocks");
    state->scatter.add(graph,"Scatter stable visible instances");
}
void Visibility::add(Graph& graph,const VisibilityBindings& fresh)const{
    require(bool(state),"missing visibility state");
    const Wiring inputs(fresh);
    state->classify.add(graph,"Test sphere visibility",inputs.classify);
    state->prefix.add(graph,"Prefix visible blocks",inputs.prefix);
    state->scatter.add(graph,"Scatter stable visible instances",inputs.scatter);
}
} // namespace studio::gpu::compute
