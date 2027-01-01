#include "Inspection.hpp"
#include "gpu/DebugLabels.hpp"
#include <nlohmann/json.hpp>

namespace studio::render::detail {
namespace {
using namespace gpu;
using Json=nlohmann::json;
constexpr const char* kinds[]={"compute","graphics","copy","boundary","build","publish","trace","mesh"};
constexpr const char* owners[]={"slot","upload","static","history","external","output","readback",
                                "transient","persistent","initialize"};
constexpr const char* uses[]={"uniform","storageRead","storageWrite","storageUpdate","sample","vertex",
    "index","indirect","color","depth","copySrc","copyDst","hostRead","present","buildInput","buildAS",
    "readAS","buildScratch","queryAS","traceAS","inactiveSample","copyUpdate","updateAS","shaderTable","traceIndirect"};
static_assert(std::size(kinds)==size_t(Kind::Mesh)+1&&std::size(owners)==size_t(Owner::Initialize)+1&&
              std::size(uses)==size_t(Use::TraceIndirect)+1);

Json imageRange(VkImageSubresourceRange r){
    return {{"aspect",r.aspectMask},{"mip",r.baseMipLevel},{"levels",r.levelCount},
            {"layer",r.baseArrayLayer},{"layers",r.layerCount}};
}
Json scope(const Scope& s){
    return {{"stages",s.memory.stages},{"access",s.memory.access},{"layout",int(s.layout)}};
}
Json barriers(std::span<const Transition> edges){
    Json result=Json::array();
    for(const auto& t:edges){
        const auto h=t.hazards();
        Json edge={{"resource",t.id},{"src",scope(t.src)},{"dst",scope(t.dst)},
                   {"ownership",t.ownership==Ownership::Acquire?"acquire":t.ownership==Ownership::Release?"release":"local"},
                   {"raw",h.readAfterWrite},{"war",h.writeAfterRead},{"waw",h.writeAfterWrite}};
        if(t.bytes.bytes)edge["buffer"]={{"offset",t.bytes.offset},{"bytes",t.bytes.bytes}};
        else edge["image"]=imageRange(t.subresources);
        result.push_back(std::move(edge));
    }
    return result;
}
// Task/resource incidence, rather than a second hazard solver. A single
// coalesced Sync2 barrier may cover multiple readers or subresources.
Json topology(const Graph& graph,std::span<const Id> ids,const Plan::Data& plan){
    Json tasks=Json::array(),resources=Json::array();
    const auto life=graph.lifetimes();
    for(const auto& r:graph.resources()){
        const auto id=resources.size();
        Json v={{"id",id},{"name",r.name},{"owner",owners[size_t(r.owner)]},{"logical",Json::array()}};
        if(life[id].first!=UINT32_MAX){
            v["firstTask"]=life[id].first;
            v["lastTask"]=life[id].last;
        }
        if(r.buffer.handle)v["buffer"]={{"offset",r.buffer.offset},{"bytes",r.buffer.bytes},{"usage",r.buffer.usage}};
        else{
            const auto& im=r.image;
            v["image"]={{"width",im.extent.width},{"height",im.extent.height},{"layers",im.layers},
                        {"mips",im.mips},{"samples",im.samples},{"format",int(im.format)},{"usage",im.usage}};
        }
        resources.push_back(std::move(v));
    }
    for(size_t i=0;i<ids.size();++i)if(ids[i]&&ids[i].epoch==graph.generation()){
        const auto& r=plan.ir.resources[i];
        Json logical={{"index",i},{"name",r.name},{"external",r.external}};
        const auto& steps=plan.logicalSteps.at(i);
        if(steps.first!=UINT32_MAX){
            logical["firstStep"]=steps.first;
            logical["lastStep"]=steps.last;
        }
        resources.at(ids[i].index)["logical"].push_back(std::move(logical));
    }
    for(const auto& t:graph.tasks()){
        Json bindings=Json::array();
        for(const auto& b:graph.bindings(t)){
            Json binding={{"resource",b.resource.index},{"use",uses[size_t(b.use)]}};
            if(graph.resource(b.resource).buffer.handle)
                binding["buffer"]={{"offset",b.offset},{"bytes",graph.resolve(b).bytes}};
            else binding["image"]=imageRange(graph.imageRange(b));
            bindings.push_back(std::move(binding));
        }
        const auto i=uint32_t(tasks.size());
        tasks.push_back({{"id",i},{"name",t.name},{"kind",kinds[size_t(t.kind)]},{"bindings",std::move(bindings)},
                         {"barriersBefore",barriers(graph.barriersBefore(i))}});
    }
    const auto s=graph.synchronization();
    return {{"resources",std::move(resources)},{"tasks",std::move(tasks)},{"finalBarriers",barriers(graph.finalBarriers())},
        {"sync",{{"batches",s.batches},{"buffers",s.buffers},{"images",s.images},{"raw",s.readAfterWrite},
                 {"war",s.writeAfterRead},{"waw",s.writeAfterWrite},{"layoutChanges",s.layoutChanges},
                 {"layoutOnly",s.layoutOnly},{"acquires",s.acquires},{"releases",s.releases}}}};
}
Json counters(const Costs& c){
    const auto& r=c.resources;
    const auto& g=c.graph;
    return {{"submissions",c.submissions},{"draws",c.draws},{"dispatches",c.dispatches},{"traces",c.traces},
        {"copies",c.copies},{"guardDispatches",c.guardDispatches},{"descriptorWrites",c.descriptorWrites},
        {"pipelineBuilds",c.pipelineBuilds},{"pipelineHits",c.pipelineHits},
        {"hierarchyBytes",c.hierarchyBytes},{"extensions",{{"calls",c.extensions.calls},
            {"queueSubmissions",c.extensions.queueSubmissions},{"hostPrefixes",c.extensions.hostPrefixes},
            {"gpuWaits",c.extensions.gpuWaits},{"ownershipBarriers",c.extensions.ownershipBarriers},
            {"importedBytes",c.extensions.importedBytes},{"persistentBytes",c.extensions.persistentBytes}}},
        {"pool",{{"allocatedBytes",r.allocatedBytes},{"peakBytes",r.peakBytes},{"allocations",r.allocations},
            {"reuses",r.reuses},{"growths",r.growths},{"views",r.views},{"viewHits",r.viewHits},
            {"uploadBytes",r.uploadBytes},{"readbackBytes",r.readbackBytes},{"copiedBytes",r.copiedBytes}}},
        {"graph",{{"tasks",g.tasks},{"resources",g.resources},{"batches",g.batches},{"coalesced",g.coalesced},
            {"bufferBarriers",g.bufferBarriers},{"imageBarriers",g.imageBarriers},
            {"cacheHits",g.cacheHits},{"cacheEntries",g.cacheEntries},{"compilations",g.compilations}}}};
}
} // namespace

std::string inspectRecording(const Plan::Data& plan,std::span<const Pass> work,std::span<const gpu::Id> ids,
    const gpu::Graph& graph,std::span<const gpu::PassRange> ranges,const gpu::DebugLabels& labels,
    Receipt receipt,uint32_t timedSteps,const Costs& costs){
    const auto& options=*plan.ir.diagnostics;
    Json result={{"format","studio-renderer-inspection"},{"version",1},{"submission",costs.submissions},
        {"slot",receipt.slot},{"generation",receipt.generation},{"timelineValue",receipt.point.value},
        {"objectNames",options.labels&&labels.setName},{"passLabels",options.labels&&labels.begin&&labels.end},
        {"timedSteps",timedSteps}};
    if(options.resources)result["counters"]=counters(costs);
    if(options.graph||options.timing||options.labels){
        auto& passes=result["passes"]=Json::array();
        for(size_t i=0;i<work.size();++i){
            Json pass={{"work",i},{"step",work[i].index},{"name",work[i].name(plan.ir)}};
            if(options.graph){
                pass["firstTask"]=ranges[i].first;
                pass["taskCount"]=ranges[i].count;
                if(auto step=std::get_if<wire::RenderExternal>(&plan.ir.steps[work[i].index].value)){
                    auto& ext=pass["external"];
                    ext["module"]=step->extension.name;
                    ext["instance"]=step->instance;
                    ext["submitted"]=step->extension.execution==wire::RenderExecution::Submitted;
                    ext["views"]=Json::array();
                    for(const auto& b:step->bindings)if(b.id)ext["views"].push_back(*b.id);
                }
            }
            passes.push_back(std::move(pass));
        }
    }
    if(options.graph){
        auto& g=result["graph"]=topology(graph,ids,plan);
        // Acquisitions supply an input without adding a command. Do not
        // report them as dead passes merely because they have no timestamp.
        auto& omitted=g["nonExecutingSteps"]=Json::array();
        std::vector<bool> live(plan.ir.steps.size()),imported(plan.ir.steps.size());
        for(const auto i:plan.importedScenes)imported[i]=true;
        for(const auto& p:work)live[p.index]=true;
        for(uint32_t i=0;i<live.size();++i)if(!live[i]){
            const auto& step=plan.ir.steps[i].value;
            omitted.push_back({{"step",i},{"name",std::visit([](const auto& s){return s.name;},step)},
                               {"imported",bool(imported[i])}});
        }
    }
    return result.dump(2);
}
} // namespace studio::render::detail
