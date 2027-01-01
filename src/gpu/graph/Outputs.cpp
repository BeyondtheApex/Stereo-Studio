#include "Outputs.hpp"
#include "core/Dependencies.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <utility>

namespace studio::gpu::outputs {
namespace {
using namespace wire;
using Names=std::map<std::string_view,uint32_t,std::less<>>;

[[noreturn]] void invalid(std::string_view context,std::string_view reason){
    throw std::invalid_argument("Output plan '"+std::string(context)+"' "+std::string(reason));
}
void require(bool ok,std::string_view context,std::string_view reason){
    if(!ok)invalid(context,reason);
}
void declare(Names& names,std::string_view name,uint32_t index){
    require(!name.empty()&&name.find('\0')==name.npos,name,"invalid name");
    require(names.emplace(name,index).second,name,"duplicate name");
}
uint32_t lookup(const Names& names,std::string_view name,std::string_view reason){
    auto i=names.find(name);
    if(i==names.end())invalid(name,reason);
    return i->second;
}
VkFormat concrete(TargetFormat f){
    switch(f){
    case TargetFormat::Negotiated:return VK_FORMAT_UNDEFINED;
    case TargetFormat::Rgba8Unorm:return VK_FORMAT_R8G8B8A8_UNORM;
    case TargetFormat::Rgba8Srgb:return VK_FORMAT_R8G8B8A8_SRGB;
    case TargetFormat::Bgra8Unorm:return VK_FORMAT_B8G8R8A8_UNORM;
    case TargetFormat::Bgra8Srgb:return VK_FORMAT_B8G8R8A8_SRGB;
    case TargetFormat::Rgba16Float:return VK_FORMAT_R16G16B16A16_SFLOAT;
    case TargetFormat::D32Float:return VK_FORMAT_D32_SFLOAT;
    }
    invalid("format","unknown destination format");
}
bool displayFormat(VkFormat f){
    return f==VK_FORMAT_R8G8B8A8_UNORM||f==VK_FORMAT_B8G8R8A8_UNORM||
           f==VK_FORMAT_R8G8B8A8_SRGB||f==VK_FORMAT_B8G8R8A8_SRGB;
}
template<class Spec>
VkExtent2D dimensions(const Spec& input,VkExtent2D fallback,const Capabilities& caps){
    require(bool(input.width)==bool(input.height),input.name,"specify both dimensions or neither");
    auto e=input.width?VkExtent2D{*input.width,*input.height}:fallback;
    constexpr auto hi=uint32_t(std::numeric_limits<int32_t>::max());
    require(e.width&&e.height&&e.width<=std::min(caps.maxExtent.width,hi)&&
            e.height<=std::min(caps.maxExtent.height,hi),input.name,"extent exceeds device limits");
    return e;
}
VkRect2D region(const std::optional<PixelRegion>& area,VkExtent2D image,std::string_view name){
    if(!area)return {{0,0},image};
    auto& r=*area;
    require(r.width&&r.height&&uint64_t(r.x)+r.width<=image.width&&uint64_t(r.y)+r.height<=image.height,
            name,"empty or out-of-range image region");
    return {{int32_t(r.x),int32_t(r.y)},{r.width,r.height}};
}
bool intersects(const VkRect2D& a,const VkRect2D& b){
    return a.offset.x<b.offset.x+int32_t(b.extent.width)&&b.offset.x<a.offset.x+int32_t(a.extent.width)&&
           a.offset.y<b.offset.y+int32_t(b.extent.height)&&b.offset.y<a.offset.y+int32_t(a.extent.height);
}
Schedule schedule(const RenderPipeline& spec){
    if(!spec.schedule)return {};
    auto& s=*spec.schedule;
    switch(s.clock){
    case RenderClock::Display:case RenderClock::Fixed:case RenderClock::Event:case RenderClock::Progressive:break;
    default:invalid(spec.name,"unknown render clock");
    }
    switch(s.snapshot){
    case SnapshotPolicy::Current:case SnapshotPolicy::Latest:case SnapshotPolicy::Frozen:break;
    default:invalid(spec.name,"unknown snapshot policy");
    }
    bool fixed=s.clock==RenderClock::Fixed;
    bool progressive=s.clock==RenderClock::Progressive;
    bool event=progressive||s.clock==RenderClock::Event;
    require(fixed==bool(s.frequencyHz)&&(!fixed||(std::isfinite(*s.frequencyHz)&&*s.frequencyHz>0&&
            std::isfinite(1. / *s.frequencyHz))),
            spec.name,"only a fixed clock requires a positive frequency");
    require(event==bool(s.event)&&(!event||!s.event->empty()),spec.name,
            "event and progressive clocks require a trigger");
    require(progressive==bool(s.budgetUs)&&(!progressive||(*s.budgetUs&&s.snapshot==SnapshotPolicy::Frozen)),
            spec.name,"progressive work requires a frozen snapshot and a positive budget");
    return {s.clock,s.snapshot,fixed ? 1. / *s.frequencyHz : 0.,s.event.value_or(""),s.budgetUs.value_or(0)};
}

// The converter can be called again with the old plan on hot reload. Match
// exact names (never their hashes), source identity and temporal domain.
void reconnect(Pipeline& out,const Plan* old){
    if(!old)return;
    auto prior=std::ranges::find(old->pipelines,out.name,&Pipeline::name);
    if(prior==old->pipelines.end()||!same(out.extent,prior->extent)||prior->samples!=out.samples||
       out.schedule!=prior->schedule)
        return;
    for(auto& view:out.views){
        auto i=std::ranges::find(prior->views,view.name,&View::name);
        if(i!=prior->views.end()&&i->source==view.source&&i->index==view.index&&i->camera==view.camera)
            view.previous=i->where;
    }
}
struct NamesForPipeline { Names views,images; };

void group(const RenderPipeline& spec,uint32_t pipeline,const Capabilities& caps,
           Plan& plan,NamesForPipeline& names,const Plan* old){
    auto& p=plan.pipelines[pipeline];
    p.name=spec.name;
    p.extent=dimensions(spec,caps.extent,caps);
    uint32_t samples=spec.samples.value_or(caps.samples);
    require(std::has_single_bit(samples)&&(caps.sampleCounts&samples),p.name,"unsupported coverage");
    p.samples=VkSampleCountFlagBits(samples);
    p.schedule=schedule(spec);
    for(uint32_t i=0;i<spec.outputs.size();++i){
        auto& image=spec.outputs[i];
        declare(names.images,image.name,i);
        switch(image.stage){
        case ImageStage::Linear:p.needsLinear=true;break;
        case ImageStage::Depth:p.needsDepth=true;break;
        case ImageStage::Display:p.needsDisplay=true;break;
        default:invalid(image.name,"unknown producer stage");
        }
    }
    require(!spec.views.empty()&&!spec.outputs.empty(),p.name,"empty views or outputs");
    for(uint32_t i=0;i<spec.views.size();++i){
        auto& in=spec.views[i];declare(names.views,in.name,i);
        require((in.source==ViewSource::Camera)==bool(in.camera),in.name,"camera definition does not match source");
        switch(in.source){
        case ViewSource::XR:
            require(in.sourceIndex&&*in.sourceIndex<caps.xrViews,in.name,"unknown XR projection index");
            require(p.schedule.clock==RenderClock::Display&&p.schedule.snapshot==SnapshotPolicy::Current,
                    p.name,"XR projections must use current display prediction");
            break;
        case ViewSource::Scene:
        case ViewSource::Camera:
            require(!in.sourceIndex||*in.sourceIndex<caps.cameraViews,in.name,"invalid camera eye");
            break;
        default:invalid(in.name,"unknown view source");
        }
        p.views.push_back({in.name,in.source,in.sourceIndex.value_or(none),{},{},in.camera});
    }
    const uint32_t width=std::min({caps.maxLayers,caps.shaderWidth,std::max(1u,caps.multiviewWidth),32u});
    require(width>0,p.name,"no compatible attachment or shader capacity");
    auto compatible=[&](uint32_t lhs,uint32_t rhs){
        // XR projection depth and prediction belong to the runtime. Camera
        // sources use the authored lens domain shared by a physical batch.
        return (p.views[lhs].source==ViewSource::XR)==(p.views[rhs].source==ViewSource::XR);
    };
    auto start=[&]{
        p.batches.push_back(uint32_t(plan.batches.size()));
        plan.batches.push_back({pipeline,0,{}});
    };
    auto add=[&](uint32_t view){
        auto& b=plan.batches.back();
        auto& v=p.views[view];
        require(v.where.batch==none,v.name,"view occurs more than once in groups");
        require(b.views.size()<width,p.name,"strict group exceeds device, attachment or shader width");
        require(b.views.empty()||compatible(b.views.front(),view),v.name,"incompatible projection domains");
        v.where={p.batches.back(),uint32_t(b.views.size())};
        b.views.push_back(view);
        // One layer uses a normal (non-Multiview) pipeline. Avoid a shift by 32.
        b.mask=b.views.size()==1?0u:~0u>>(32-uint32_t(b.views.size()));
    };
    require(spec.grouping==ViewGrouping::Auto||spec.grouping==ViewGrouping::Disabled||
            spec.grouping==ViewGrouping::Strict,p.name,"unknown view grouping");
    if(spec.grouping==ViewGrouping::Strict){
        require(spec.groups&&!spec.groups->empty(),p.name,"strict grouping requires a partition");
        for(auto& group:*spec.groups){
            require(!group.views.empty(),p.name,"empty strict group");
            start();
            for(auto& name:group.views)add(lookup(names.views,name,"unknown view in group"));
        }
        for(auto& v:p.views)require(v.where.batch!=none,v.name,"missing from strict groups");
    }else{
        require(!spec.groups,p.name,"only strict grouping accepts a partition");
        for(uint32_t i=0;i<p.views.size();++i){
            if(!i||spec.grouping==ViewGrouping::Disabled||plan.batches.back().views.size()==width||
               !compatible(plan.batches.back().views.front(),i))start();
            add(i);
        }
    }
    reconnect(p,old);
}

const Endpoint* target(const OutputTarget& spec,Target& out,const Capabilities& caps){
    out.name=spec.name;out.kind=spec.kind;out.format=concrete(spec.format);out.color=spec.color;
    require(out.kind==TargetKind::Window||out.kind==TargetKind::XR||
            out.kind==TargetKind::Offscreen||out.kind==TargetKind::Encoder,out.name,"unknown target kind");
    out.layers=spec.layers;
    require(out.layers&&out.layers<=caps.maxLayers,out.name,"invalid target layer count");
    require(spec.samples==1,out.name,"only resolved single-sample images can be bound");
    bool device=out.kind==TargetKind::Window||out.kind==TargetKind::XR;
    const Endpoint* endpoint=nullptr;
    for(auto& candidate:caps.endpoints)if(candidate.kind==out.kind&&
        (candidate.name==out.name||candidate.name.empty())){
        require(!endpoint,out.name,"ambiguous target adapter");
        endpoint=&candidate;
    }
    if(device)require(endpoint,out.name,"device target has no adapter");
    if(out.kind==TargetKind::Encoder&&!endpoint){
        require(caps.linearEncoder,out.name,"encoder target has no adapter");
        if(out.format==VK_FORMAT_UNDEFINED)out.format=format(ImageStage::Linear);
        require(out.layers<=2&&out.format==format(ImageStage::Linear)&&out.color==TargetColor::Linear,
                out.name,"local encoder requires one or two linear RGBA16F layers");
    }
    out.extent=dimensions(spec,endpoint?endpoint->extent:caps.extent,caps);
    if(endpoint){
        if(out.format==VK_FORMAT_UNDEFINED)out.format=endpoint->format;
        require(endpoint->layers==out.layers&&same(out.extent,endpoint->extent)&&
                endpoint->format==out.format&&endpoint->color==out.color,out.name,
                "target incompatible with adapter");
        out.usage=endpoint->usage;
    }else{
        require(out.format!=VK_FORMAT_UNDEFINED,out.name,"cannot negotiate an unbound format");
        out.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|
                  (out.color==TargetColor::Depth?VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT:
                                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    }
    if(out.kind==TargetKind::Window)require(out.layers==1,out.name,"window requires one layer");
    if(device)require(out.color==TargetColor::Display,out.name,"display color required for presentation");
    if(out.kind==TargetKind::XR){
        require(endpoint->projections.size()==out.layers,out.name,"missing XR layer to projection map");
        std::vector<bool> seen(caps.xrViews);
        for(auto i:endpoint->projections){
            require(i<caps.xrViews&&!seen[i],out.name,"duplicate or out-of-range XR projection");
            seen[i]=true;
        }
    }
    return endpoint;
}
void finish(Target& t,const Plan& plan,bool external){
    std::vector<uint64_t> area(t.layers);
    bool direct=true;
    const auto full=uint64_t(t.extent.width)*t.extent.height;
    for(auto& r:t.routes){
        const auto& batch=plan.batches[r.source.batch];
        area[r.layer]+=uint64_t(r.write.extent.width)*r.write.extent.height;
        direct&=r.source.batch==t.routes.front().source.batch&&r.stage==t.routes.front().stage&&
            r.source.lane==r.layer&&batch.views.size()==t.layers&&same(r.read.extent,plan.pipelines[r.pipeline].extent)&&
            same(r.write.extent,t.extent);
    }
    for(auto covered:area){
        require(covered,t.name,"missing destination layer");
        t.clear|=covered!=full;
    }
    if(direct&&t.transfer==Transfer::Draw)t.drawMask=plan.batches[t.routes.front().source.batch].mask;
    if(direct&&!external&&t.transfer==Transfer::Copy){
        t.transfer=Transfer::Alias;
        t.aliasBatch=t.routes.front().source.batch;
    }else{
        auto flag=t.transfer==Transfer::Draw?VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT:VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        require(t.usage&flag,t.name,"adapter usage does not support conversion");
    }
}
} // namespace

bool same(VkExtent2D a,VkExtent2D b) noexcept{return a.width==b.width&&a.height==b.height;}
VkFormat format(wire::ImageStage stage){
    switch(stage){
    case wire::ImageStage::Display:return VK_FORMAT_R8G8B8A8_UNORM;
    case wire::ImageStage::Linear:return VK_FORMAT_R16G16B16A16_SFLOAT;
    case wire::ImageStage::Depth:return VK_FORMAT_D32_SFLOAT;
    }
    invalid("format","unknown stage");
}
wire::TargetColor color(wire::ImageStage stage){
    switch(stage){
    case wire::ImageStage::Display:return wire::TargetColor::Display;
    case wire::ImageStage::Linear:return wire::TargetColor::Linear;
    case wire::ImageStage::Depth:return wire::TargetColor::Depth;
    }
    invalid("color","unknown stage");
}

// Close current edges once in topological order. Sharing a producer
// between any number of destinations costs one bitwise union per request.
static void demand(Plan& plan,std::span<const uint32_t> order){
    using namespace wire;
    std::vector<Demand> dependencies(plan.pipelines.size());
    Demand consumed{};
    plan.all=plan.foreground=0;
    for(auto i:order){
        const auto& p=plan.pipelines[i];
        auto& need=dependencies[i];
        need=bit(i);
        plan.all|=need;
        for(auto parent:p.after){
            need|=dependencies[parent];
            consumed|=bit(parent);
        }
        if(std::ranges::any_of(p.views,[](const auto& view){return view.source==ViewSource::XR;}))
            plan.predicted|=bit(i);
        if(p.needsDisplay)plan.foreground|=need;
    }
    for(const auto& target:plan.targets){
        Demand need{};
        for(const auto& route:target.routes){
            need|=dependencies[route.pipeline];
            consumed|=bit(route.pipeline);
        }
        if(target.stream==none){
            plan.foreground|=need;
            continue;
        }
        auto& stream=plan.streams[target.stream];
        stream.demand=need;
        const auto& s=plan.schedule(stream);
        if(s.clock==RenderClock::Fixed)stream.frequencyHz=1./s.intervalSeconds;
        stream.event=s.event;
        const auto& routes=target.routes;
        const auto i=routes.front().pipeline;
        const auto& p=plan.pipelines[i];
        if(s.snapshot==SnapshotPolicy::Frozen&&
           (s.clock==RenderClock::Event||s.clock==RenderClock::Progressive)&&
           !p.needsDisplay&&plan.canFreeze(target)){
            stream.frozen=i;
            plan.frozen|=bit(i);
        }
    }
    // Unbound roots can maintain state without a target.
    for(auto i:order)if(!(consumed&bit(i)))plan.foreground|=dependencies[i];
}

std::span<const Plan::Phase> Plan::active(Demand requested,Phases& scratch)const{
    if((requested&all)==all)return phases;
    if(!requested)return {};
    if(scratch.size()!=phases.size())scratch.resize(phases.size());
    size_t depth=0;
    for(const auto& phase:phases){
        auto& result=scratch[depth];
        result.clear();
        if(result.capacity()<phase.size())result.reserve(phase.size());
        for(auto i:phase)if(requested&bit(batches[i].pipeline))result.push_back(i);
        if(!result.empty())++depth;
    }
    return {scratch.data(),depth};
}

bool Plan::canFreeze(const Target& target)const noexcept{
    // One immutable producer may be split into multiple physical batches.
    // A live predecessor or a different clock cannot be reconstructed from
    // this camera's retained inputs. The encoder only consumes resolved color.
    if(target.stream==none||target.routes.empty()||target.transfer==Transfer::Draw)return false;
    const auto index=target.routes.front().pipeline;
    return index<pipelines.size()&&pipelines[index].after.empty()&&
        std::ranges::all_of(target.routes,[=](const auto& route){
            return route.pipeline==index&&route.stage==wire::ImageStage::Linear;
        });
}

bool Plan::runnable()const noexcept{
    using namespace wire;
    for(uint32_t i=0;i<pipelines.size();++i){
        const auto& s=pipelines[i].schedule;
        if(s.snapshot==SnapshotPolicy::Current&&s.clock==RenderClock::Display)continue;
        if(foreground&bit(i))return false;
        // Never drive a scheduled predecessor at another endpoint's clock.
        // Historical reads are resolved separately, before current writes.
        for(const auto& stream:streams)if(stream.demand&bit(i)){
            if(schedule(stream)!=s)return false;
            if(s.snapshot==SnapshotPolicy::Frozen){
                if(stream.frozen!=i)return false;
            }else if(s.snapshot!=SnapshotPolicy::Current||
                     (s.clock!=RenderClock::Fixed&&s.clock!=RenderClock::Event))return false;
        }
    }
    return true;
}

Plan compile(const wire::OutputPlan& spec,const Capabilities& caps,const Plan* previous){
    using namespace wire;
    require(spec.version==wire::OutputPlanVersion,"version","unsupported output plan");
    require(!spec.pipelines.empty()&&spec.pipelines.size()<=64,"pipelines","expected 1 to 64 pipelines");
    require(spec.targets.size()<=256,"targets","expected at most 256 targets");
    Plan plan;
    Names pipelines,targets;
    std::vector<NamesForPipeline> names(spec.pipelines.size());
    plan.pipelines.resize(spec.pipelines.size());
    require(!spec.targets.empty()&&!spec.bindings.empty(),"empty","expected targets and bindings");
    core::Dependencies dependencies;
    for(uint32_t i=0;i<spec.pipelines.size();++i){
        auto& source=spec.pipelines[i];
        declare(pipelines,source.name,i);
        dependencies.add(source.name);
        group(source,i,caps,plan,names[i],previous);
    }
    for(uint32_t i=0;i<spec.pipelines.size();++i)if(auto& after=spec.pipelines[i].after){
        for(auto& name:*after){
            auto upstream=lookup(pipelines,name,"unknown upstream pipeline");
            dependencies.depends(i,upstream);
            plan.pipelines[i].after.push_back(upstream);
        }
    }
    // Material reads are real edges, including when two objects read the
    // same logical view. An explicit after is not required a second time.
    for(uint32_t i=0;i<spec.pipelines.size();++i)if(auto& materials=spec.pipelines[i].materials){
        auto& p=plan.pipelines[i];
        Names slots;
        for(auto& m:*materials){
            require(m.slot==MaterialSlot::Emission,m.object,"unknown material slot");
            require(m.plane==MaterialPlane::XY||m.plane==MaterialPlane::XZ||m.plane==MaterialPlane::ZY,
                    m.object,"unknown material plane");
            declare(slots,m.object,uint32_t(p.materials.size()));
            auto& ref=m.source;
            auto src=lookup(pipelines,ref.pipeline,"unresolved material pipeline");
            require(src!=i,p.name,"material cannot read its own output");
            auto view=lookup(names[src].views,ref.view,"unresolved material view");
            auto output=lookup(names[src].images,ref.output,"unresolved material output");
            require(spec.pipelines[src].outputs[output].stage==ImageStage::Linear,ref.output,
                    "emission requires a linear color source");
            if(std::ranges::find(p.after,src)==p.after.end()){
                dependencies.depends(i,src);
                p.after.push_back(src);
            }
            auto where=plan.pipelines[src].views[view].where;
            p.materials.push_back({m.object,m.plane,where});
            p.sampledBatches.push_back(where.batch);
        }
        std::ranges::sort(p.materials,{},&MaterialRead::object);
        std::ranges::sort(p.sampledBatches);
        p.sampledBatches.erase(std::ranges::unique(p.sampledBatches).begin(),p.sampledBatches.end());
        plan.materialImages.insert(plan.materialImages.end(),p.sampledBatches.begin(),p.sampledBatches.end());
    }
    std::ranges::sort(plan.materialImages);
    plan.materialImages.erase(std::ranges::unique(plan.materialImages).begin(),plan.materialImages.end());
    const auto order=dependencies.order();
    std::vector<uint32_t> levels(plan.pipelines.size());
    for(auto i:order){
        auto& p=plan.pipelines[i];
        if(previous){
            // Propagate history invalidation through image dependencies in
            // topological order. A layer reorder alone preserves identity.
            auto old=std::ranges::find(previous->pipelines,p.name,&Pipeline::name);
            if(old!=previous->pipelines.end()&&(!p.materials.empty()||!old->materials.empty())){
                auto unchanged=[&](const MaterialRead& a,const MaterialRead& b){
                    const auto& src=plan.batches[a.source.batch];
                    auto prior=plan.pipelines[src.pipeline].views[src.views[a.source.lane]].previous;
                    return a.object==b.object&&a.plane==b.plane&&prior.batch==b.source.batch&&prior.lane==b.source.lane;
                };
                if(!std::ranges::equal(p.materials,old->materials,unchanged))
                    for(auto& view:p.views)view.previous={};
            }
        }
        auto& depth=levels[i];
        for(auto prior:p.after)depth=std::max(depth,levels[prior]+1);
        if(plan.phases.size()<=depth)plan.phases.resize(size_t(depth)+1);
        auto& group=plan.phases[depth];
        group.insert(group.end(),p.batches.begin(),p.batches.end());
    }

    std::vector<const Endpoint*> endpoints;
    for(auto& entry:spec.targets){
        declare(targets,entry.name,uint32_t(plan.targets.size()));
        auto& sink=plan.targets.emplace_back();
        auto* adapter=target(entry,sink,caps);
        require(!adapter||std::ranges::find(endpoints,adapter)==endpoints.end(),entry.name,
                "two targets own the same endpoint");
        if(adapter)sink.adapter=uint32_t(adapter-caps.endpoints.data());
        else if(sink.kind==TargetKind::Encoder){
            sink.stream=uint32_t(plan.streams.size());
            plan.streams.push_back({uint32_t(plan.targets.size()-1)});
        }
        endpoints.push_back(adapter);
    }
    std::vector<bool> paired(plan.targets.size());
    for(auto& b:spec.bindings){
        auto pi=lookup(pipelines,b.pipeline,"unresolved pipeline");
        auto ti=lookup(targets,b.target,"unresolved target");
        auto view=lookup(names[pi].views,b.view,"unresolved logical view");
        auto output=lookup(names[pi].images,b.output,"unresolved output image");
        const auto& p=plan.pipelines[pi];
        auto stage=spec.pipelines[pi].outputs[output].stage;
        auto& v=p.views[view];
        auto& sink=plan.targets[ti];
        require(!b.sourceLayer||*b.sourceLayer==view,v.name,"source layer does not match named view");
        require(b.targetLayer<sink.layers,sink.name,"destination layer out of bounds");
        require(color(stage)==sink.color,sink.name,"different color or depth semantics");
        if(b.depth){
            require(sink.stream!=none&&stage==ImageStage::Linear,sink.name,
                    "only a local linear file output can pair depth");
            auto depth=lookup(names[pi].images,*b.depth,"unresolved depth output");
            require(spec.pipelines[pi].outputs[depth].stage==ImageStage::Depth,*b.depth,
                    "paired output is not a depth image");
        }
        if(sink.routes.empty())paired[ti]=bool(b.depth);
        else require(paired[ti]==bool(b.depth),sink.name,"depth must cover all file bindings");
        auto read=region(b.sourceRegion,p.extent,v.name);
        auto write=region(b.targetRegion,sink.extent,sink.name);
        if(sink.kind==TargetKind::XR){
            require(v.source==ViewSource::XR&&endpoints[ti]->projections[b.targetLayer]==v.index,
                    sink.name,"XR projection assigned to wrong destination");
            require(same(write.extent,sink.extent)&&same(read.extent,p.extent),sink.name,
                    "XR binding must cover its acquired projection");
        }
        Transfer op;
        switch(b.conversion){
        case ImageConversion::Present:
            require(sink.color==TargetColor::Display&&displayFormat(sink.format),sink.name,
                    "presentation requires a display-compatible attachment");
            op=Transfer::Draw;break;
        case ImageConversion::Identity:
        case ImageConversion::Scale:
            require(format(stage)==sink.format,sink.name,"implicit format conversion");
            require(b.conversion==ImageConversion::Scale||same(read.extent,write.extent),sink.name,
                    "identity copy cannot rescale an image");
            op=b.conversion==ImageConversion::Scale?Transfer::Blit:Transfer::Copy;
            break;
        default:invalid(sink.name,"unknown conversion");
        }
        if(sink.routes.empty())sink.transfer=op;
        else require(plan.pipelines[sink.routes.front().pipeline].schedule==p.schedule,sink.name,
                     "one target requires a common clock and snapshot");
        require(sink.transfer==op,sink.name,"incompatible transfer operations in one target");
        for(auto& prior:sink.routes)if(prior.layer==b.targetLayer)
            require(!intersects(prior.write,write),sink.name,"conflicting destination writes");
        auto& route=sink.routes.emplace_back(Route{pi,view,v.where,stage,b.targetLayer,read,write,p.extent});
        if(op==Transfer::Draw){
            // The shader samples the full image. Expand the viewport and clip
            // to the requested destination instead of changing the shader ABI.
            const float sx=float(write.extent.width)/read.extent.width;
            const float sy=float(write.extent.height)/read.extent.height;
            route.viewport={write.offset.x-sx*read.offset.x,write.offset.y-sy*read.offset.y,
                            sx*p.extent.width,sy*p.extent.height,0.f,1.f};
        }
    }
    for(uint32_t i=0;i<plan.targets.size();++i){
        auto& sink=plan.targets[i];
        finish(sink,plan,endpoints[i]!=nullptr);
        if(!paired[i])continue;
        // The color plan proved coverage, disjointness and aliasing.
        // Reuse its physical lane instead of resolving a view twice.
        auto z=std::make_shared<Target>(sink);
        z->name+=" Z";
        z->stream=none;
        z->format=format(ImageStage::Depth);
        z->color=TargetColor::Depth;
        z->usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|
                 VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        for(auto& r:z->routes)r.stage=ImageStage::Depth;
        sink.depth=std::move(z);
    }
    demand(plan,order);
    return plan;
}
} // namespace studio::gpu::outputs
