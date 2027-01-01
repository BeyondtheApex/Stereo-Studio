#include "renderer/Plan.hpp"
#include "gpu/Device.hpp"
#include <nlohmann/json.hpp>
#include <cmath>
#include <cstdio>
#include <set>

namespace {
using namespace studio;
using namespace studio::render;
using namespace studio::gpu;
using Json=nlohmann::json;

// The tests intercept commands also on loaders without the extension. Only
// forward calls to entry points that belong to this test's real device.
struct Probe {
    DebugLabels real;
    std::vector<std::string> names;
    std::set<std::pair<VkObjectType,uint64_t>> objects;
    VkCommandBuffer open{};
    bool mismatch{},image{},view{},buffer{};
    size_t closed{};
};
thread_local Probe* probe{};
VKAPI_ATTR VkResult VKAPI_CALL name(VkDevice d,const VkDebugUtilsObjectNameInfoEXT* info){
    auto& p=*probe;
    p.mismatch|=!p.objects.emplace(info->objectType,info->objectHandle).second;
    const std::string_view text=info->pObjectName;
    p.image|=info->objectType==VK_OBJECT_TYPE_IMAGE&&text=="indexed";
    p.view|=info->objectType==VK_OBJECT_TYPE_IMAGE_VIEW&&text=="indexed";
    p.buffer|=info->objectType==VK_OBJECT_TYPE_BUFFER&&text=="values";
    return p.real.setName?p.real.setName(d,info):VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL begin(VkCommandBuffer cmd,const VkDebugUtilsLabelEXT* info){
    auto& p=*probe;
    p.mismatch|=p.open!=nullptr;
    p.open=cmd;
    p.names.emplace_back(info->pLabelName);
    if(p.real.begin&&p.real.end)p.real.begin(cmd,info);
}
VKAPI_ATTR void VKAPI_CALL end(VkCommandBuffer cmd){
    auto& p=*probe;
    p.mismatch|=p.open!=cmd;
    p.open=nullptr;
    ++p.closed;
    if(p.real.begin&&p.real.end)p.real.end(cmd);
}

void split(){
    // Boundary tasks need no Vulkan objects or native barrier commands.
    // This exercises a handoff and failure in the second command buffer.
    Graph graph;
    const auto a=reinterpret_cast<VkCommandBuffer>(uintptr_t(1));
    const auto b=reinterpret_cast<VkCommandBuffer>(uintptr_t(2));
    const std::array ranges{PassRange{"empty",0,0},PassRange{"handoff",0,2}};
    DebugLabels dispatch{nullptr,begin,end};
    for(bool fail:{false,true}){
        Probe p{};
        probe=&p;
        graph.reset();
        graph.cut("first",[&](auto cmd){
            ensure(cmd==a&&p.open==a,"Missing prefix range");
            graph.resumeIn(b);
        });
        graph.cut("second",[&](auto cmd){
            ensure(cmd==b&&p.open==b,"Missing resumed range");
            if(fail)throw std::invalid_argument("Interrupted");
        });
        bool interrupted=false;
        try{graph.record(a,&dispatch,ranges);}catch(const std::invalid_argument&){interrupted=true;}
        ensure(interrupted==fail&&!p.mismatch&&!p.open&&p.closed==2&&
            p.names==std::vector<std::string>{"handoff","handoff"},"Unbalanced label after handoff");
        probe=nullptr;
    }
    ensure(graph.stats().cacheHits==1,"Debug ranges affected graph caching");
}

void run(Device& device,const std::filesystem::path& path,const Plan& source,
         wire::RenderDiagnostics options,bool missing=false,bool partial=false){
    Probe p{device.debugLabels};
    struct Reset {
        Device& device;
        DebugLabels real;
        ~Reset(){device.debugLabels=real;probe=nullptr;}
    } restore{device,p.real};
    probe=&p;
    device.debugLabels=missing?DebugLabels{}:DebugLabels{name,begin,partial?nullptr:end};
    auto ir=source.description();
    if(options!=wire::RenderDiagnostics{})ir.diagnostics=options;
    auto plan=Plan::compile(std::move(ir),path);
    Executor executor(device,plan,2);
    const auto timed=options.timing&&device.timestampBits?plan.workCount():0;
    ensure(executor.timedStepCount()==timed,"Diagnostics changed timer selection");
    const bool named=options.labels&&!missing;
    const bool labeled=named&&!partial;
    Receipt first;
    size_t count=0;
    for(uint32_t frame=0;frame<4;++frame){
        auto receipt=executor.execute(frame%2).value();
        if(frame==0)first=receipt;
        if(frame==1&&options.graph){
            bool stale=false;
            try{(void)executor.inspection(first);}catch(const std::exception&){stale=true;}
            ensure(stale,"Old receipt returned a different recording");
        }
        STUDIO_VK(device.wait(receipt.point,10'000'000'000ull));
        ensure(executor.ready(receipt),"Unretired diagnostics sample");
        if(timed){
            std::vector<double> times(timed);
            ensure(executor.stepMilliseconds(receipt,times),"Missing step timing");
            for(auto v:times)ensure(std::isfinite(v)&&v>=0,"Invalid GPU interval");
        }
        if(frame==1)count=p.objects.size();
        if(frame>1)ensure(count==p.objects.size(),"Renamed a reused physical object");
        if(frame<3)continue;
        const auto data=executor.inspection(receipt);
        if(options==wire::RenderDiagnostics{}){
            ensure(data.empty(),"Unexpected snapshot in disabled plan");
            continue;
        }
        const auto doc=Json::parse(data);
        ensure(doc.at("objectNames")==named&&doc.at("passLabels")==labeled&&doc.at("timedSteps")==timed&&
            doc.contains("graph")==options.graph&&doc.contains("counters")==options.resources,"Wrong inspection sections");
        if(options.resources)ensure(doc.at("counters").at("pool").at("peakBytes")==executor.costs().resources.peakBytes,
                                   "Resource counter drift");
        if(!options.graph)continue;
        const auto& g=doc.at("graph");
        const auto& tasks=g.at("tasks");
        const auto& resources=g.at("resources");
        auto stats=executor.costs().graph;
        ensure(tasks.size()==stats.tasks&&resources.size()==stats.resources&&
               g.at("sync").at("batches")==stats.batches,"Graph counts differ from recorded work");
        for(const auto& pass:doc.at("passes")){
            auto i=pass.at("work").get<uint32_t>();
            auto firstTask=pass.at("firstTask").get<size_t>(),n=pass.at("taskCount").get<size_t>();
            ensure(pass.at("name")==std::string(plan.workName(i))&&n&&firstTask+n<=tasks.size(),"Invalid pass range");
            if(plan.workName(i)=="indexed")ensure(n==3,"Indirect guards escaped their TS pass");
            if(plan.workName(i)=="left")ensure(n==1&&tasks.at(firstTask).at("kind")=="copy","Copy name lost");
        }
        for(const auto& r:resources)for(const auto& logical:r.at("logical"))
            ensure(logical.at("firstStep")<=logical.at("lastStep")&&logical.at("lastStep")<plan.description().steps.size(),
                   "Invalid logical resource lifetime");
        for(auto& t:tasks)for(auto& b:t.at("bindings")){
            const auto& resource=resources.at(b.at("resource").get<size_t>());
            ensure(resource.at("firstTask")<=t.at("id")&&resource.at("lastTask")>=t.at("id"),"Invalid graph lifetime");
        }
    }
    ensure(!p.open&&!p.mismatch&&p.closed==p.names.size()&&p.closed==(labeled?4*plan.workCount():0),
           "Unbalanced or unexpected GPU regions");
    for(size_t i=0;i<p.names.size();++i)ensure(p.names[i]==plan.workName(uint32_t(i%plan.workCount())),"TS label order");
    ensure(named?(p.buffer&&p.image&&p.view):p.objects.empty(),"Missing or unexpected object names");
}
} // namespace

void checkDiagnostics(studio::Device& d,const std::filesystem::path& folder){
    split();
    const auto path=folder/"Commands.ir.json";
    auto commands=Plan::load(path);
    run(d,path,commands,{});
    run(d,path,commands,{.labels=true});
    run(d,path,commands,{.graph=true});
    run(d,path,commands,{.resources=true});
    run(d,path,commands,{.timing=true});
    run(d,path,commands,{true,true,true,true});
    run(d,path,commands,{.labels=true,.graph=true},true);
    run(d,path,commands,{.labels=true,.graph=true},false,true);
    std::puts("Renderer diagnostics, missing commands, range pairing and snapshot identity passed");
}
