#include "Internal.hpp"
#include <algorithm>
#include <tuple>

namespace studio::gpu {
namespace {
constexpr auto graphics=VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT|VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
constexpr auto mesh=VK_PIPELINE_STAGE_2_PRE_RASTERIZATION_SHADERS_BIT|VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
constexpr auto compute=VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
constexpr auto output=VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
constexpr auto transfer=VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
constexpr auto sampled=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
constexpr auto color=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
constexpr auto depth=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
constexpr auto source=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
constexpr auto target=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
constexpr auto present=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
constexpr auto undefined=VK_IMAGE_LAYOUT_UNDEFINED;
constexpr auto general=VK_IMAGE_LAYOUT_GENERAL;

Scope scope(Use u,Kind kind,bool image){
    auto shader=kind==Kind::Mesh?mesh:kind==Kind::Trace?VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR:
        kind==Kind::Publish?VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT:kind==Kind::Compute?compute:graphics;
    switch(u){
    case Use::Uniform:return {{shader,VK_ACCESS_2_UNIFORM_READ_BIT}};
    case Use::StorageRead:return {{shader,VK_ACCESS_2_SHADER_STORAGE_READ_BIT},image?general:undefined};
    case Use::StorageWrite:return {{shader,VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT},image?general:undefined,true};
    case Use::StorageUpdate:return {{shader,VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT|VK_ACCESS_2_SHADER_STORAGE_READ_BIT},image?general:undefined,true};
    case Use::Sample:
    case Use::InactiveSample:return {{shader,VK_ACCESS_2_SHADER_SAMPLED_READ_BIT},sampled};
    case Use::Vertex:return {{VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT,VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT}};
    case Use::Index:return {{VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT,VK_ACCESS_2_INDEX_READ_BIT}};
    case Use::Indirect:return {{VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT}};
    case Use::Color:return {{output,VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT},color,true};
    // Dynamic rendering performs the depth resolve in the color output stage.
    case Use::Depth:return {{VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT|output,
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT|VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT|
        VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT},depth,true};
    case Use::CopySrc:return {{transfer,VK_ACCESS_2_TRANSFER_READ_BIT},image?source:undefined};
    case Use::CopyUpdate:
    case Use::CopyDst:return {{transfer,VK_ACCESS_2_TRANSFER_WRITE_BIT},image?target:undefined,true};
    case Use::HostRead:return {{VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_HOST_READ_BIT}};
    case Use::Present:return {{},present};
    case Use::BuildInput:return {{VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,VK_ACCESS_2_SHADER_READ_BIT}};
    case Use::BuildAS:return {{VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR},undefined,true};
    case Use::UpdateAS:return {{VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR|VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR},undefined,true};
    case Use::ReadAS:return {{VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR}};
    case Use::BuildScratch:return {{VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
        VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR|VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR},undefined,true};
    case Use::QueryAS:return {{shader,VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR}};
    case Use::TraceAS:return {{VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR,VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR}};
    case Use::ShaderTable:return {{VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR,VK_ACCESS_2_SHADER_READ_BIT}};
    case Use::TraceIndirect:return {{VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT}};
    }
    fail("scope","unknown access");
}
Scope initial(const Resource& r,VkImageLayout layout){
    if(((r.owner==Owner::Persistent||(!r.image.layouts.empty()&&(r.owner==Owner::History||r.owner==Owner::Static)))&&
        layout!=undefined)||!r.buffer.initialized.empty())
        return {{VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,VK_ACCESS_2_MEMORY_READ_BIT|VK_ACCESS_2_MEMORY_WRITE_BIT},layout,true};
    if(r.buffer.handle)return {r.producer.writes,undefined,r.producer.writes.access!=0};
    switch(layout){
    case undefined:return {};
    case general:return {{graphics|compute,VK_ACCESS_2_SHADER_STORAGE_READ_BIT|
                                         VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT},general,true};
    case color:return scope(Use::Color,Kind::Graphics,true);
    case depth:return scope(Use::Depth,Kind::Graphics,true);
    case sampled:return {{graphics|compute,VK_ACCESS_2_SHADER_SAMPLED_READ_BIT},sampled};
    case source:return scope(Use::CopySrc,Kind::Copy,true);
    case target:return scope(Use::CopyDst,Kind::Copy,true);
    case present:return {{},present};
    default:fail(r.name,"unsupported imported image layout");
    }
}
void validate(const Resource& r,Use u,Kind k,const Queue& q,const Scope& a){
    if(k==Kind::Mesh&&(!q.meshShader||q.computeOnly||u==Use::Vertex||u==Use::Index))
        fail(r.name,"invalid mesh queue or fixed-function inputs");
    if(q.computeOnly&&(k==Kind::Graphics||u==Use::Present))fail(r.name,"graphics task on a dedicated compute queue");
    if(k==Kind::Publish&&(q.computeOnly||(u!=Use::Sample&&u!=Use::StorageRead)))
        fail(r.name,"publish only sampled images or buffers on the graphics queue");
    if(bool(r.image.handle)!=(a.layout!=undefined))fail(r.name,"access and resource type disagree");
    if(k==Kind::Copy&&u!=Use::CopySrc&&u!=Use::CopyDst&&u!=Use::CopyUpdate&&u!=Use::HostRead&&u!=Use::Present)
        fail(r.name,"expected a copy or export access");
    if(u==Use::CopyUpdate&&(!r.image.handle||k!=Kind::Copy))fail(r.name,"partial copy needs an image");
    if(k!=Kind::Graphics&&k!=Kind::Mesh&&(u==Use::Depth||u==Use::Color||u==Use::Vertex||u==Use::Index))
        fail(r.name,"requires a graphics task");
    if(u==Use::Depth&&r.image.aspect!=VK_IMAGE_ASPECT_DEPTH_BIT)fail(r.name,"expected a depth attachment");
    if(u==Use::Color&&r.image.aspect!=VK_IMAGE_ASPECT_COLOR_BIT)fail(r.name,"expected a color attachment");
    if(a.writes&&(r.owner==Owner::Static||r.owner==Owner::External||r.owner==Owner::Upload))
        fail(r.name,"write to a read-only resource");
    if(u==Use::HostRead&&r.owner!=Owner::Readback)fail(r.name,"host read requires a readback buffer");
    if(u==Use::Present&&r.owner!=Owner::Output)fail(r.name,"presentation requires an acquired image");
    const bool build=u==Use::BuildAS||u==Use::UpdateAS||u==Use::ReadAS||u==Use::BuildScratch||u==Use::BuildInput;
    if(build!=(k==Kind::Build))fail(r.name,"expected an acceleration structure build task");
    if((build||u==Use::TraceAS||u==Use::QueryAS)&&!q.accelerationStructure)
        fail(r.name,"acceleration structures unavailable");
    if(u==Use::QueryAS&&!q.rayQuery)fail(r.name,"inline ray queries unavailable");
    if(k==Kind::Trace&&!q.rayTracingPipeline)fail(r.name,"ray tracing pipeline unavailable");
    if((u==Use::TraceAS||u==Use::ShaderTable||u==Use::TraceIndirect)&&k!=Kind::Trace)
        fail(r.name,"expected a trace task");
}
bool equalScope(const Scope& a,const Scope& b){
    return a.memory.stages==b.memory.stages&&a.memory.access==b.memory.access&&
           a.layout==b.layout&&a.writes==b.writes;
}
bool join(Transition& previous,const Transition& next){
    if(previous.id!=next.id||!equalScope(previous.src,next.src)||!equalScope(previous.dst,next.dst))return false;
    if(previous.bytes.bytes){
        if(previous.bytes.offset+previous.bytes.bytes!=next.bytes.offset)return false;
        previous.bytes.bytes+=next.bytes.bytes;
        return true;
    }
    auto& a=previous.subresources;
    const auto& b=next.subresources;
    if(a.aspectMask!=b.aspectMask)return false;
    if(a.baseArrayLayer==b.baseArrayLayer&&a.layerCount==b.layerCount&&a.baseMipLevel+a.levelCount==b.baseMipLevel){
        a.levelCount+=b.levelCount;
        return true;
    }
    if(a.baseMipLevel==b.baseMipLevel&&a.levelCount==b.levelCount&&a.baseArrayLayer+a.layerCount==b.baseArrayLayer){
        a.layerCount+=b.layerCount;
        return true;
    }
    return false;
}
// Do this only after compiling all consumers. Later read stages can still
// widen the scope of one interval while leaving an adjacent interval alone.
void groupMips(std::span<Transition> batch){
    // Within one Vulkan dependency batch a given resource has disjoint
    // accesses. Group equal mip spans so adjacent layers can share a barrier
    // even if each layer starts with a different layout on its first mip.
    while(!batch.empty()){
        const auto& front=batch.front();
        size_t n=1;
        while(n<batch.size()&&batch[n].id==front.id)++n;
        if(n>1&&!front.bytes.bytes)std::ranges::sort(batch.first(n),{},[](const Transition& item){
            const auto& r=item.subresources;
            return std::tuple{r.baseMipLevel,r.levelCount,r.baseArrayLayer};
        });
        batch=batch.subspan(n);
    }
}
void coalesce(Compiled& p,bool layered){
    const auto original=p.transitions.size();
    for(int pass=0;pass<(layered?2:1);++pass){
        uint32_t cursor=0;
        for(size_t i=0;i+1<p.offsets.size();++i){
            const auto begin=p.offsets[i],end=p.offsets[i+1];
            p.offsets[i]=cursor;
            if(pass&&end-begin>1)groupMips(std::span(p.transitions).subspan(begin,end-begin));
            for(auto j=begin;j<end;++j){
                if(cursor>p.offsets[i]&&join(p.transitions[cursor-1],p.transitions[j]))continue;
                if(cursor!=j)p.transitions[cursor]=p.transitions[j];
                ++cursor;
            }
        }
        p.offsets.back()=cursor;
        p.transitions.resize(cursor);
    }
    p.coalesced=uint32_t(original-p.transitions.size());
    // Keep large interval partitions out of the multi-frame cache. Apply only
    // on a cold compile, and only if the temporary exceeds one 4 KiB page.
    const size_t reserved=p.transitions.capacity();
    if(reserved*sizeof(Transition)>4096&&p.transitions.size()<reserved/2)
        std::vector<Transition>(p.transitions).swap(p.transitions);
}
struct Track {
    Scope previous{};
    uint32_t barrier=~0u;
    bool ready=false,exported=false,touched=false;
};
}
void compileSync(const Graph& graph,Compiled& p,const Queue& queue){
    const auto resources=graph.resources();
    const auto tasks=graph.tasks();
    struct Partition {
        std::vector<VkDeviceSize> cuts;
        size_t first{},count{},layout{};
        uint32_t input=~0u;
    };
    std::vector<Partition> parts(resources.size());
    std::vector<Track> states;
    states.reserve(resources.size());
    p.lifetime.resize(resources.size());
    // Build disjoint byte intervals only for buffers accessed in pieces. Every
    // interval retains its own producer and read visibility across later uses.
    for(const auto& t:tasks)for(const auto& b:graph.bindings(t)){
        // A released exclusive interval is the unit of ownership. A
        // subrange read still acquires and returns that exact interval.
        // validateBindings already checked the byte range of each use.
        if((!b.offset&&b.bytes==VK_WHOLE_SIZE)||resources[b.resource.index].producer.external)continue;
        auto& cuts=parts[b.resource.index].cuts;
        if(b.readPrefix)cuts.push_back(b.offset-b.readPrefix);
        cuts.push_back(b.offset);cuts.push_back(b.offset+graph.resolve(b).bytes);
    }
    for(size_t id=0;id<resources.size();++id){
        const auto& r=resources[id];
        auto& part=parts[id];
        part.first=states.size();
        if(auto& image=r.image;image.handle){
            part.layout=p.initialLayouts.size();
            auto layouts=image.layouts.empty()?std::span(image.layout,1):image.layouts;
            for(auto layout:layouts){
                auto& tracking=states.emplace_back();
                tracking.previous=initial(r,layout);
                p.initialLayouts.push_back(layout);
                tracking.ready=layout!=undefined&&r.owner!=Owner::Slot&&r.owner!=Owner::Transient;
            }
        }else{
            auto& cuts=part.cuts;
            if(r.owner==Owner::Persistent||r.owner==Owner::History){
                if(p.initialized.empty())p.initialized.resize(resources.size());
                for(auto range:r.buffer.initialized){
                    cuts.push_back(range.offset);cuts.push_back(range.offset+range.bytes);
                }
            }
            if(!cuts.empty()){
                cuts.push_back(0);cuts.push_back(r.buffer.bytes);
                std::ranges::sort(cuts);
                cuts.erase(std::unique(cuts.begin(),cuts.end()),cuts.end());
            }
            auto ready=r.owner==Owner::Static?std::span<const ByteRange>{}:r.buffer.initialized;
            for(size_t i=0,n=cuts.empty()?1:cuts.size()-1;i<n;++i){
                auto& tracking=states.emplace_back();
                tracking.previous=initial(r,undefined);
                tracking.ready=r.owner==Owner::Upload||r.owner==Owner::Static||r.owner==Owner::External;
                while(!ready.empty()&&ready.front().offset+ready.front().bytes<=cuts[i])ready=ready.subspan(1);
                if(!ready.empty())tracking.ready=ready.front().offset<=cuts[i];
                // Only initialized ranges of shared storage can carry a
                // previous access. No such dependency exists for gaps.
                if(!tracking.ready&&(r.owner==Owner::Persistent||r.owner==Owner::History))
                    tracking.previous={};
            }
        }
        part.count=states.size()-part.first;
    }
    p.finalLayouts=p.initialLayouts;
    for(uint32_t ordinal=0;ordinal<tasks.size();++ordinal){
        const auto& t=tasks[ordinal];
        p.offsets.push_back(uint32_t(p.transitions.size()));
        for(const auto& b:graph.bindings(t)){
            const auto id=b.resource.index;
            const auto& r=resources[id];
            const auto& part=parts[id];
            auto& life=p.lifetime[id];
            if(life.first==~0u)life.first=ordinal;
            life.last=ordinal;
            auto u=b.use;
            auto access=scope(u,t.kind,bool(r.image.handle));
            validate(r,u,t.kind,queue,access);
            auto track=[&](size_t cell,ByteRange bytes,VkImageSubresourceRange area){
                auto& state=states[part.first+cell];
                if(state.exported)fail(r.name,"access after final export");
                if(r.owner==Owner::Initialize&&access.writes&&
                   (state.touched||u!=Use::CopyDst||b.offset||(r.buffer.handle&&graph.resolve(b).bytes!=r.buffer.bytes)))
                    fail(r.name,"immutable initialization needs a single full transfer");
                // Validator shaders skip descriptor padding. Order both prior
                // and later writes there, without defining or consuming data.
                const bool padding=b.readPrefix&&bytes.offset<b.offset;
                if(!state.ready&&!padding&&(!access.writes||u==Use::StorageUpdate||u==Use::CopyUpdate||u==Use::UpdateAS)&&
                   (u!=Use::InactiveSample||!r.image.layouts.empty()))
                    fail(r.name,"read before initialization");
                state.touched=true;
                // Scratch writes order reuse, but leave no defined payload.
                if(access.writes)state.ready=u!=Use::BuildScratch;
                state.exported=u==Use::HostRead||u==Use::Present;
                Scope& before=state.previous;
                if(!access.writes&&!before.writes&&before.layout==access.layout){
                    // A previous write must become visible to every later read,
                    // including readers in different pipeline stages.
                    before.memory.stages|=access.memory.stages;
                    before.memory.access|=access.memory.access;
                    if(state.barrier!=~0u)p.transitions[state.barrier].dst=before;
                }else{
                    if((before.layout==undefined||before.layout==present)&&access.layout==color)
                        before.memory.stages|=output;
                    if(before.memory.stages||before.layout!=access.layout){
                        state.barrier=uint32_t(p.transitions.size());
                        p.transitions.push_back({id,before,access,bytes,area});
                    }else state.barrier=~0u;
                    before=access;
                }
                if(r.image.handle)p.finalLayouts[part.layout+cell]=access.layout;
            };
            if(r.image.handle){
                auto area=graph.imageRange(b);
                if(part.count==1){track(0,{},area);continue;}
                for(uint32_t layer=area.baseArrayLayer;layer<area.baseArrayLayer+area.layerCount;++layer)
                    for(uint32_t mip=area.baseMipLevel;mip<area.baseMipLevel+area.levelCount;++mip)
                        track(size_t(layer)*r.image.mips+mip,{},{area.aspectMask,mip,1,layer,1});
            }else if(part.cuts.empty())track(0,{0,r.buffer.bytes},{});
            else{
                const auto& cuts=part.cuts;
                auto end=b.offset+graph.resolve(b).bytes;
                auto i=size_t(std::ranges::lower_bound(cuts,b.offset-b.readPrefix)-cuts.begin());
                for(;cuts[i]<end;++i)track(i,{cuts[i],cuts[i+1]-cuts[i]},{});
            }
        }
    }
    p.offsets.push_back(uint32_t(p.transitions.size()));
    if(states.size()>resources.size())coalesce(p,std::ranges::any_of(resources,[](const Resource& r){
        return !r.image.layouts.empty()&&r.image.layers>1&&r.image.mips>1;
    }));
    for(size_t id=0;id<resources.size();++id){
        const auto& r=resources[id];const auto& part=parts[id];
        if(r.owner==Owner::Readback){
            if(p.lifetime[id].first==~0u)fail(r.name,"unused readback");
            for(size_t i=0;i<part.count;++i){
                const auto& state=states[part.first+i];
                if(state.touched&&!state.exported)fail(r.name,"missing host read export");
            }
        }
        if(r.owner==Owner::Initialize)
            for(size_t i=0;i<part.count;++i)
                if(!states[part.first+i].ready)fail(r.name,"missing immutable initialization");
        if((r.owner==Owner::Persistent||r.owner==Owner::History)&&r.buffer.handle){
            auto& ready=p.initialized[id];
            const auto& cuts=part.cuts;
            for(size_t i=0;i<part.count;++i)if(states[part.first+i].ready){
                auto begin=cuts.empty()?0:cuts[i],end=cuts.empty()?r.buffer.bytes:cuts[i+1];
                if(!ready.empty()&&ready.back().offset+ready.back().bytes==begin)
                    ready.back().bytes+=end-begin;
                else ready.push_back({begin,end-begin});
            }
        }
    }
    // Resolve reader stages on a cache miss. The handles and timeline
    // values are intentionally looked up again for each recording.
    std::vector<Transition> releases;
    for(auto& edge:p.transitions){
        const auto& resource=resources[edge.id];
        if(resource.owner!=Owner::External)continue;
        const bool exclusive=resource.producer.external!=nullptr;
        if(!exclusive&&!queue.peer)continue;
        auto& index=parts[edge.id].input;
        if(index==~0u){
            index=uint32_t(p.inputs.size());
            p.inputs.push_back({edge.id,{}});
        }
        if(!exclusive){
            p.inputs[index].stages|=edge.dst.memory.stages;
            // Cross-family visibility comes from the timeline wait. The
            // source may include stages unsupported by this command pool.
            if(resource.buffer.concurrent&&resource.producer.queue.family!=queue.family)edge.src={};
            continue;
        }
        // Without maintenance8 both sides of ownership transfers are
        // synchronized at ALL_COMMANDS. The unused half has an empty scope.
        p.inputs[index].stages=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        edge.src={};
        edge.ownership=Ownership::Acquire;
        releases.push_back({edge.id,edge.dst,{},edge.bytes,{},Ownership::Release});
    }
    if(releases.empty())return;

    // Fuse releases with the next task's barriers after each last reader.
    // Only a transfer whose last use ends the graph needs an extra batch.
    std::ranges::sort(releases,{},[&](const Transition& t){return std::pair{p.lifetime[t.id].last,t.id};});
    auto old=std::move(p.transitions);
    auto offsets=std::move(p.offsets);
    p.transitions.clear();p.offsets.clear();
    p.transitions.reserve(old.size()+releases.size());
    p.offsets.reserve(offsets.size()+1);
    size_t next=0;
    for(uint32_t i=0;i<tasks.size()||next<releases.size();++i){
        p.offsets.push_back(uint32_t(p.transitions.size()));
        while(next<releases.size()&&p.lifetime[releases[next].id].last+1==i)
            p.transitions.push_back(releases[next++]);
        if(i<tasks.size())
            p.transitions.insert(p.transitions.end(),old.begin()+offsets[i],old.begin()+offsets[i+1]);
    }
    p.offsets.push_back(uint32_t(p.transitions.size()));
}
Hazards Transition::hazards()const{
    constexpr VkAccessFlags2 reads=VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT|VK_ACCESS_2_INDEX_READ_BIT|
        VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT|VK_ACCESS_2_UNIFORM_READ_BIT|VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT|
        VK_ACCESS_2_SHADER_READ_BIT|VK_ACCESS_2_SHADER_SAMPLED_READ_BIT|VK_ACCESS_2_SHADER_STORAGE_READ_BIT|
        VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT|
        VK_ACCESS_2_TRANSFER_READ_BIT|VK_ACCESS_2_HOST_READ_BIT|VK_ACCESS_2_MEMORY_READ_BIT|
        VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    return {src.writes&&bool(dst.memory.access&reads),bool(src.memory.access&reads)&&dst.writes,
            src.writes&&dst.writes,src.layout!=dst.layout};
}
std::span<const Transition> Graph::barriersBefore(uint32_t task)const{
    const auto* plan=p->plan;
    if(!plan||task>=p->tasks.size())fail("barrier","expected a compiled task");
    const auto first=plan->offsets[task];
    return std::span(plan->transitions).subspan(first,plan->offsets[task+1]-first);
}
std::span<const Transition> Graph::finalBarriers()const{
    if(!p->plan)fail("final barrier","expected a compiled plan");
    return std::span(p->plan->transitions).subspan(p->plan->offsets[p->tasks.size()]);
}
Synchronization Graph::synchronization()const{
    if(!p->plan)fail("synchronization","expected a compiled plan");
    Synchronization report{};
    for(uint32_t i=0;i+1<p->plan->offsets.size();++i){
        auto batch=i<p->tasks.size()?barriersBefore(i):finalBarriers();
        report.batches+=!batch.empty();
        for(const auto& b:batch){
            if(b.bytes.bytes)++report.buffers;else ++report.images;
            if(b.ownership==Ownership::Acquire){++report.acquires;continue;}
            if(b.ownership==Ownership::Release){++report.releases;continue;}
            const auto h=b.hazards();
            report.readAfterWrite+=h.readAfterWrite;
            report.writeAfterRead+=h.writeAfterRead;
            report.writeAfterWrite+=h.writeAfterWrite;
            report.layoutChanges+=h.layoutChange;
            if(!h.memory()){
                if(h.layoutChange)++report.layoutOnly;
                else ++report.unclassified;
            }
        }
    }
    return report;
}
static void recordTasks(State& s,size_t first,size_t end){
    auto& p=*s.plan;
    auto& cmd=s.commands;
    for(size_t i=first;i<end;++i){
        s.buffers.clear();s.images.clear();
        for(auto j=p.offsets[i];j<p.offsets[i+1];++j){
            const auto& t=p.transitions[j];const auto& r=s.resources[t.id];
            auto scope=[&](auto& b){
                b.srcStageMask=t.src.memory.stages;b.srcAccessMask=t.src.memory.access;
                b.dstStageMask=t.dst.memory.stages;b.dstAccessMask=t.dst.memory.access;
                b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
            };
            if(auto& image=r.image;image.handle){
                auto& b=s.images.emplace_back(VkImageMemoryBarrier2{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2});
                scope(b);b.image=image.handle;b.oldLayout=t.src.layout;b.newLayout=t.dst.layout;
                b.subresourceRange=t.subresources;
            }else{
                auto& b=s.buffers.emplace_back(VkBufferMemoryBarrier2{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2});
                scope(b);b.buffer=r.buffer.handle;b.offset=r.buffer.offset+t.bytes.offset;b.size=t.bytes.bytes;
                if(t.ownership==Ownership::Acquire){
                    b.srcQueueFamilyIndex=VK_QUEUE_FAMILY_EXTERNAL;
                    b.dstQueueFamilyIndex=s.queue.family;
                }else if(t.ownership==Ownership::Release){
                    b.srcQueueFamilyIndex=s.queue.family;
                    b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_EXTERNAL;
                }
            }
        }
        if(!s.buffers.empty()||!s.images.empty()){
            VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            d.bufferMemoryBarrierCount=uint32_t(s.buffers.size());d.pBufferMemoryBarriers=s.buffers.data();
            d.imageMemoryBarrierCount=uint32_t(s.images.size());d.pImageMemoryBarriers=s.images.data();
            ++s.stats.batches;s.stats.bufferBarriers+=d.bufferMemoryBarrierCount;s.stats.imageBarriers+=d.imageMemoryBarrierCount;
            vkCmdPipelineBarrier2(cmd,&d);
        }
        if(i<s.tasks.size())s.tasks[i].record(cmd);
    }
}
void recordSync(State& s,std::span<const PassRange> passes){
    // Keep the common inner loop free of instrumentation. The final batch
    // can contain ownership releases after the last task.
    const auto end=s.plan->offsets.size()-1;
    if(!s.labels)return recordTasks(s,0,end);
    size_t next=0;
    for(auto& pass:passes){
        if(!pass.count)continue;
        if(pass.first<next||pass.first>s.tasks.size()||pass.count>s.tasks.size()-pass.first||
           !pass.name||!*pass.name)fail("labels","invalid or overlapping task range");
        recordTasks(s,next,pass.first);
        s.beginLabel(pass.name);
        next=pass.first+pass.count;
        recordTasks(s,pass.first,next);
        s.endLabel();
    }
    recordTasks(s,next,end);
}
} // namespace studio::gpu
