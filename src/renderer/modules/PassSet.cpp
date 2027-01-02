#include "SubmitSet.hpp"
#include "../RenderPass.h"
#include "gpu/Device.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <tuple>

namespace studio::render::modules {
using namespace wire;
using namespace gpu;

namespace {
using Timer=std::chrono::steady_clock;
uint64_t elapsed(Timer::time_point start){
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Timer::now()-start).count());
}
void require(bool value,const std::string& why){
    if(!value)throw std::invalid_argument(why);
}
void status(int32_t code,const char* stage,const std::string& label){
    if(code==STUDIO_PASS_OK)return;
    if(code==STUDIO_PASS_DEVICE_LOST)STUDIO_VK(VK_ERROR_DEVICE_LOST);
    throw std::runtime_error(label+" / "+stage+" failed, status "+std::to_string(code));
}
}
bool enabled(const Device& d,std::string_view need){
    auto q=d.graphQueue();
    if(need=="VK_KHR_ray_query")return q.rayQuery;
    if(need=="VK_KHR_ray_tracing_pipeline")return q.rayTracingPipeline;
    if(need=="sampledImageIndexing")return d.sampledImageIndexing;
    if(need=="samplerAnisotropy")return d.anisotropy;
    if(need=="shaderDrawParameters")return d.shaderDrawParameters;
    if(need=="shaderFloat16")return d.arithmetic.float16;
    if(need=="shaderInt16")return d.arithmetic.int16;
    if(need=="multiview")return d.enabledCore.multiview;
    if(need=="timelineSemaphore")return d.enabledCore.timelineSemaphore;
    if(need=="dynamicRendering")return d.enabledCore.dynamicRendering;
    if(need=="synchronization2")return d.enabledCore.synchronization2;
    return false;
}
namespace {
struct Module {
    std::shared_ptr<const Library> code;
    const StudioRenderPassApi* api;
    explicit Module(std::shared_ptr<const Library> library):code(std::move(library)){
        const auto& m=*code;
        api=m.named?reinterpret_cast<StudioRenderPassByNameEntry>(m.entry)(STUDIO_RENDER_PASS_ABI,m.name.c_str()):
                    reinterpret_cast<StudioRenderPassEntry>(m.entry)(STUDIO_RENDER_PASS_ABI);
        require(api&&m.abi==STUDIO_RENDER_PASS_ABI&&api->size>=sizeof(StudioRenderPassApi)&&api->abi==m.abi&&
                api->create&&api->record&&api->commit&&api->destroy,m.name+" / incompatible recording ABI");
        require(api->name&&m.name==api->name&&api->contract==m.contract&&api->configVersion==m.configVersion,
                m.name+" / native module name, port contract or configuration version mismatch");
        const uint32_t mode=m.viewMode=="batch"?STUDIO_PASS_BATCH:
            m.viewMode=="single"?STUDIO_PASS_SINGLE:STUDIO_PASS_INDEPENDENT;
        require(api->mode==mode&&api->maxBatch==m.maxBatch&&api->history==uint32_t(m.history),
                m.name+" / native view contract mismatch");
    }
};

// One context per independent temporal stream, not one per frame slot.
// Scratch slots can still be held by the old installation after a handover.
struct History {uint64_t count{};bool reset=true;Sample last{};};
struct Context {
    std::shared_ptr<const Module> module;
    void* handle{};
    std::vector<TimelinePoint> slots;
    std::vector<History> history;
    Context(std::shared_ptr<const Module> m,uint32_t depth,uint32_t views):
        module(std::move(m)),slots(depth),history(views){}
    ~Context(){if(handle)module->api->destroy(handle);}
};
struct Batch {
    uint32_t first{},count{};
    std::string label;
    std::shared_ptr<Context> context;
    bool pending{};
    StudioRenderCommands commands{};
};
struct Route {uint32_t resource{},binding{};};
constexpr auto computeStage=VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;

}
StudioRenderPort describePort(Device& d,const Plan::Data& plan,const RenderPassPort& port){
    const auto& s=port.view;
    const auto& r=plan.ir.resources[s.index];
    const auto& storage=plan.storage[s.index];
    StudioRenderPort v{};
    v.size=sizeof(v);v.name=port.name.c_str();v.queueFamily=d.family;v.stages=computeStage;
    switch(port.access){
    case RenderAccess::Read:v.access=STUDIO_PASS_READ;v.accessMask=VK_ACCESS_2_SHADER_STORAGE_READ_BIT;break;
    case RenderAccess::Write:v.access=STUDIO_PASS_WRITE;v.accessMask=VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;break;
    case RenderAccess::Update:v.access=STUDIO_PASS_UPDATE;
        v.accessMask=VK_ACCESS_2_SHADER_STORAGE_READ_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;break;
    case RenderAccess::Sample:v.access=STUDIO_PASS_SAMPLE;v.accessMask=VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;break;
    case RenderAccess::Uniform:v.access=STUDIO_PASS_UNIFORM;v.accessMask=VK_ACCESS_2_UNIFORM_READ_BIT;break;
    default:throw std::invalid_argument("Unsupported external port");
    }
    if(storage.format){
        v.format=storage.format;
        v.samples=VkSampleCountFlagBits(r.samples);
        v.imageUsage=storage.usage;
        v.viewType=s.count==1?VK_IMAGE_VIEW_TYPE_2D:VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        v.range={VkImageAspectFlags(r.semantic==RenderSemantic::Depth?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT),
                 s.mip,r.external?r.mips:1u,s.first,s.count};
        v.extent={std::max(1u,r.width>>s.mip),std::max(1u,r.height>>s.mip),1};
        v.rect.extent={v.extent.width,v.extent.height};
        if(auto& a=port.rect)v.rect={{int32_t(a->x),int32_t(a->y)},{a->width,a->height}};
        v.layout=port.access==RenderAccess::Sample?VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:VK_IMAGE_LAYOUT_GENERAL;
    }else{
        v.bufferUsage=storage.usage;v.bytes=s.count;v.offset=s.first;
        const auto& limits=d.props.limits;
        bool uniform=port.access==RenderAccess::Uniform;
        auto alignment=uniform?limits.minUniformBufferOffsetAlignment:limits.minStorageBufferOffsetAlignment;
        auto maximum=uniform?limits.maxUniformBufferRange:limits.maxStorageBufferRange;
        require((r.external||!(s.first%alignment))&&s.count<=maximum,port.name+" buffer alignment or size");
    }
    return v;
}
bool samePort(const StudioRenderPort& a,const StudioRenderPort& b){
    return !std::strcmp(a.name,b.name)&&a.access==b.access&&a.bytes==b.bytes&&a.format==b.format&&
           a.samples==b.samples&&a.viewType==b.viewType&&a.range.levelCount==b.range.levelCount&&
           a.range.layerCount==b.range.layerCount&&a.extent.width==b.extent.width&&a.extent.height==b.extent.height&&
           a.rect.offset.x==b.rect.offset.x&&a.rect.offset.y==b.rect.offset.y&&
           a.rect.extent.width==b.rect.extent.width&&a.rect.extent.height==b.rect.extent.height;
}

// The binding array is fixed during installation. Only native borrows and
// the presentation sample change during an attempt.
struct PassSet::Node {
    Device& device;
    PassCosts& stats;
    const RenderExternal& step;
    std::shared_ptr<const Module> module;
    std::vector<Binding> dependencies;
    std::vector<Route> routes;
    std::vector<StudioRenderPort> ports;
    std::vector<StudioRenderView> views;
    std::vector<Batch> batches;
    uint32_t slot{};
    Sample sample{};
    Node(Device& d,PassCosts& costs,const Plan::Data& plan,const RenderExternal& e,
         std::shared_ptr<const Module> m,uint32_t slots,const Node* previous):
        device(d),stats(costs),step(e),module(std::move(m)){
        const auto& api=*module->api;
        require(slots<=api.maxSlots,step.instance+" / insufficient module frame slots");
        const size_t count=step.bindings.size(),width=step.batchWidth;
        auto instances=(count+width-1)/width;
        const uint64_t limit=step.budgetBytes.value_or(UINT32_MAX)/instances;
        require(api.persistentBytes<=limit&&api.bytesPerSlot<=(limit-api.persistentBytes)/slots,
                step.instance+" / persistent and slot budget exceeded");
        stats.persistentBytes+=instances*api.persistentBytes;
        stats.workspaceBytes+=instances*slots*api.bytesPerSlot;
        views.reserve(count);batches.reserve(instances);
        ports.reserve(count*step.bindings.front().ports.size());
        std::map<std::tuple<uint32_t,uint32_t,uint32_t,uint32_t,Use>,uint32_t> used;
        for(const auto& binding:step.bindings){
            auto first=ports.size();
            for(const auto& port:binding.ports){
                const auto& s=port.view;
                const auto use=accessOf(port.access);
                auto& v=ports.emplace_back(describePort(d,plan,port));
                auto [at,fresh]=used.emplace(std::tuple{s.index,s.mip,s.first,s.count,use},uint32_t(dependencies.size()));
                if(fresh){
                    Binding b{{},use};
                    if(v.format)b.subresources=v.range;
                    else{b.offset=v.offset;b.bytes=v.bytes;}
                    dependencies.push_back(b);
                }
                routes.push_back({s.index,at->second});
            }
            views.push_back({sizeof(StudioRenderView),1,binding.id?binding.id->c_str():nullptr,
                             1,uint32_t(ports.size()-first),ports.data()+first});
        }
        for(uint32_t i=0;i<count;i+=step.batchWidth){
            auto n=uint32_t(std::min(width,count-i));
            auto title=e.name+" / "+e.extension.name+" / "+step.instance;
            for(uint32_t k=i;k<i+n;++k)if(views[k].id)title+=" / "+std::string(views[k].id);
            auto& batch=batches.emplace_back(i,n,std::move(title));
            if(previous)batch.context=find(*previous,batch,slots);
            if(batch.context)++stats.retained;
            else{
                auto start=Timer::now();
                batch.context=std::make_shared<Context>(module,slots,n);
                StudioRenderCreate info{sizeof(StudioRenderCreate),STUDIO_RENDER_PASS_ABI,d.instance,d.gpu,d.dev,
                    d.family,slots,vkGetInstanceProcAddr,vkGetDeviceProcAddr,e.name.c_str(),e.instance.c_str(),
                    step.config.data(),uint32_t(step.config.size()),&views[i],n};
                status(api.create(&info,&batch.context->handle),"prepare",batch.label);
                require(batch.context->handle!=nullptr,batch.label+" / empty native instance");
                if(previous&&api.history&&api.inherit)inherit(*previous,batch);
                ++stats.created;stats.createNs+=elapsed(start);
            }
            ++stats.instances;
        }
    }

    bool matches(const Node& prior,uint32_t target,uint32_t old)const{
        const auto& a=views[target];
        const auto& b=prior.views[old];
        return step.bindings[target].id==prior.step.bindings[old].id&&
            a.portCount==b.portCount&&std::equal(a.ports,a.ports+a.portCount,b.ports,samePort);
    }
    void inherit(const Node& prior,Batch& batch){
        if(step.config!=prior.step.config||module->code->identity!=prior.module->code->identity)return;
        for(uint32_t i=0;i<batch.count;++i){
            for(const auto& old:prior.batches){
                if(old.context->module->code->entry!=module->code->entry)continue;
                for(uint32_t j=0;j<old.count;++j)if(matches(prior,batch.first+i,old.first+j)){
                    const auto& h=old.context->history[j];
                    if(!h.count||h.reset)continue;
                    status(module->api->inherit(batch.context->handle,i,old.context->handle,j),
                           "regroup",batch.label);
                    batch.context->history[i]=h;
                    ++stats.remapped;
                }
            }
        }
    }

    std::shared_ptr<Context> find(const Node& prior,const Batch& batch,uint32_t slots)const{
        if(step.config!=prior.step.config||module->code->identity!=prior.module->code->identity)return {};
        for(const auto& candidate:prior.batches){
            if(candidate.count!=batch.count||candidate.context->slots.size()!=slots)continue;
            bool match=true;
            for(uint32_t i=0;i<batch.count&&match;++i)match=matches(prior,batch.first+i,candidate.first+i);
            if(match)return candidate.context;
        }
        return {};
    }

    void add(Graph& graph,Resources& pool,std::span<const Id> ids,uint32_t index,const Sample& now){
        sample=now;slot=index;
        for(size_t i=0;i<ports.size();++i){
            auto& v=ports[i];
            auto& b=dependencies[routes[i].binding];
            b.resource=ids[routes[i].resource];
            if(v.format){
                const auto& image=graph.resource(b.resource).image;
                v.image=image.handle;
                v.view=pool.view(b,v.viewType);
                v.range=graph.imageRange(b);
                v.imageUsage=image.usage;
            }else{
                const auto buffer=graph.resolve(b);
                const auto& limits=device.props.limits;
                auto align=b.use==Use::Uniform?limits.minUniformBufferOffsetAlignment:limits.minStorageBufferOffsetAlignment;
                ensure(!(buffer.offset%align),"Misaligned external pass buffer");
                v.buffer=buffer.handle;v.offset=buffer.offset;v.bufferUsage=buffer.usage;
            }
        }
        graph.task(step.name.c_str(),Kind::Compute,dependencies,[this](VkCommandBuffer cmd){record(cmd);});
    }

    void record(VkCommandBuffer cmd){
        const bool temporal=module->code->history;
        // The opaque history is shared between slots. Our ABI permits only
        // compute storage accesses to it. Synchronize only when that state
        // could already be in flight, independently of graph port barriers.
        if(temporal&&std::any_of(batches.begin(),batches.end(),[](const Batch& b){
            return std::ranges::any_of(b.context->history,[](const History& h){return h.count!=0;});
        })){
            VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            memory.srcStageMask=memory.dstStageMask=computeStage;
            memory.srcAccessMask=VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            memory.dstAccessMask=VK_ACCESS_2_SHADER_STORAGE_READ_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.memoryBarrierCount=1;dep.pMemoryBarriers=&memory;
            vkCmdPipelineBarrier2(cmd,&dep);
            ++stats.historyBarriers;
        }
        for(auto& batch:batches){
            auto& ctx=*batch.context;
            for(uint32_t i=0;i<batch.count;++i){
                auto& v=views[batch.first+i];
                const auto& h=ctx.history[i];
                v.reset=temporal&&(h.reset||h.last.origin!=sample.origin||
                    h.last.epoch!=sample.epoch||sample.seconds<h.last.seconds);
                ensure(v.reset||h.count!=UINT64_MAX,"External pass sample ordinal exhausted");
                v.sample=v.reset?1:h.count+1;
            }
            batch.commands={};
            StudioRenderRecord info{sizeof(StudioRenderRecord),slot,cmd,sample.origin,sample.epoch,sample.sequence,
                                    sample.seconds,sample.predictedNs,&views[batch.first],batch.count,&batch.commands};
            batch.pending=true;
            ++stats.calls;
            status(ctx.module->api->record(ctx.handle,&info),"record",batch.label);
        }
    }
    void complete(TimelinePoint point)noexcept{
        bool attempted=false;
        for(auto& batch:batches){
            if(!batch.pending)continue;
            attempted=true;
            batch.pending=false;
            auto& ctx=*batch.context;
            StudioRenderCommit info{sizeof(StudioRenderCommit),slot,uint32_t(bool(point)),point.timeline,point.value};
            ctx.module->api->commit(ctx.handle,&info);
            if(!point){
                ++stats.cancelled;
                continue;
            }
            ++stats.submitted;
            stats.dispatches+=batch.commands.dispatches;
            stats.internalBarriers+=batch.commands.barriers;
            stats.copyBytes+=batch.commands.copyBytes;
            ctx.slots[slot]=point;
            for(uint32_t i=0;i<batch.count;++i){
                auto& v=views[batch.first+i];
                stats.resets+=v.reset;
                ctx.history[i]={v.sample,false,sample};
            }
        }
        if(attempted&&!point)for(auto& batch:batches)
            for(auto& h:batch.context->history)h.reset=true;
    }
};

PassSet::PassSet(Device& d,const Plan::Data& plan,uint32_t slots,const PassSet* prior):
    nodes(plan.ir.steps.size()){
    Activation libraries;
    if(plan.submitCount)queues=std::make_unique<SubmitSet>(d,plan,slots,stats,libraries,prior?prior->submitted():nullptr);
    std::map<std::pair<std::string,std::string>,std::shared_ptr<const Module>> opened;
    for(const auto& p:plan.work){
        if(!p.extension||p.extension->metadata.submitted)continue;
        const auto& step=std::get<RenderExternal>(plan.ir.steps[p.index].value);
        const auto& ext=step.extension;
        const auto& meta=p.extension->metadata;
        const auto label=step.name+" / "+step.instance+" / "+ext.name;
        for(const auto& need:meta.requirements)
            require(enabled(d,need),label+" / device capability not enabled: "+need);
        auto& module=opened[{ext.manifest,ext.name}];
        if(!module){
            const auto start=Timer::now();
            try{
                module=std::make_shared<Module>(libraries.open(p.extension->directory,ext.manifest,meta));
            }catch(const std::exception& e){
                throw std::runtime_error(label+" / activate: "+e.what());
            }
            stats.loadNs+=elapsed(start);
        }
        require(module->code->manifestDigest==meta.manifestDigest&&module->code->identity==meta.identity,
                label+" / manifest changed after planning");
        const Node* old=nullptr;
        if(prior)for(const auto& n:prior->nodes){
            if(n && &n->device==&d&&n->step.instance==step.instance){old=n.get();break;}
        }
        nodes[p.index]=std::make_unique<Node>(d,stats,plan,step,module,slots,old);
        active.push_back(nodes[p.index].get());
    }
    stats.libraries=libraries.size();
}
PassSet::~PassSet()=default;
bool PassSet::ready(uint32_t slot,TimelinePoint retired)const{
    if(queues)ensure(queues->available(),"External queue generation isolated");
    for(auto n:active)for(auto& b:n->batches){
        auto& point=b.context->slots[slot];
        if(point&&point.value>retired.value){
            const auto result=n->device.wait(point,0);
            if(result==VK_TIMEOUT)return false;
            STUDIO_VK(result);
            point={};
        }
    }
    return true;
}
void PassSet::add(uint32_t index,Graph& graph,Resources& pool,std::span<const Id> ids,
                  uint32_t slot,const Sample& sample){
    if(auto& node=nodes[index])node->add(graph,pool,ids,slot,sample);
    else queues->add(index,graph,ids,slot,sample);
}
void PassSet::complete(TimelinePoint point)noexcept{
    if(queues)queues->complete(point);
    for(auto n:active)n->complete(point);
}
void PassSet::resetAll()noexcept{
    if(queues)queues->reset();
    for(auto n:active)for(auto& b:n->batches)for(auto& h:b.context->history)h.reset=true;
}
void PassSet::reset(std::string_view instance,std::string_view view){
    for(auto n:active)if(n->step.instance==instance){
        require(n->module->code->history,"No history for "+std::string(instance));
        bool found=false;
        for(auto& b:n->batches)for(uint32_t i=0;i<b.count;++i){
            auto id=n->views[b.first+i].id;
            if(view.empty()||(id&&view==id)){b.context->history[i].reset=true;found=true;}
        }
        require(found,"Unknown external view "+std::string(view));
        return;
    }
    if(queues)return queues->reset(instance,view);
    throw std::invalid_argument("Unknown external instance "+std::string(instance));
}
} // namespace studio::render::modules
