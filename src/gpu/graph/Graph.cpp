#include "Internal.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>

namespace studio::gpu {
namespace {
constexpr size_t maxPlans=32;
std::atomic_uint64_t nextEpoch{};
void label(const char* name){
    if(!name||!*name)fail(name,"requires a diagnostic label");
}
bool specified(const VkImageSubresourceRange& a){
    return (a.aspectMask|a.baseMipLevel|a.levelCount|a.baseArrayLayer|a.layerCount)!=0;
}
// Insert-only between resets. At most half the power-of-two table is full.
// A hash selects a starting bucket, never the identity of an allocation.
size_t imageBucket(const State& s,VkImage image)noexcept{
    const auto mask=s.imageBuckets.size()-1;
    auto pos=std::hash<VkImage>{}(image)&mask;
    for(;;){
        const auto id=s.imageBuckets[pos];
        if(id==UINT32_MAX||s.resources[id].image.handle==image)return pos;
        pos=(pos+1)&mask;
    }
}
} // namespace
ExternalSlot::ExternalSlot(Queue dest,BufferView view,VkSemaphore available,VkSemaphore returned)
    :destination(dest),range(view),ready(available),consumed(returned){
    if(!dest.sameQueue(dest)||dest.family==VK_QUEUE_FAMILY_EXTERNAL||!view.handle||!view.bytes||
       view.bytes==VK_WHOLE_SIZE||view.offset>UINT64_MAX-view.bytes||!view.identity||
       !view.usage||!view.initialized.empty()||!available||!returned||available==returned)
        fail("external slot","invalid destination, allocation or timeline pair");
}
bool ExternalSlot::accepts(const Queue& consumer,const BufferView& v,TimelinePoint point)const noexcept{
    return destination.sameQueue(consumer)&&point.timeline==ready&&point.value>issued()&&
           v.handle==range.handle&&v.identity==range.identity&&v.usage==range.usage&&
           v.offset==range.offset&&v.bytes==range.bytes&&v.initialized.empty();
}
VkBufferUsageFlags bufferUsage(Use u){
    switch(u){
    case Use::Uniform:return VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    case Use::StorageRead:
    case Use::StorageUpdate:
    case Use::StorageWrite:return VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    case Use::CopySrc:return VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    case Use::CopyDst:return VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    case Use::Vertex:return VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    case Use::Index:return VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    case Use::Indirect:return VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    case Use::TraceIndirect:return VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT|VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    case Use::ShaderTable:return VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR|VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    case Use::BuildInput:return VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR|
                                  VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    case Use::BuildScratch:return VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    case Use::ReadAS:
    case Use::BuildAS:
    case Use::UpdateAS:
    case Use::QueryAS:
    case Use::TraceAS:return VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR;
    case Use::HostRead:return 0;
    default:fail("buffer","image-only access");
    }
}
VkImageUsageFlags imageUsage(Use u){
    switch(u){
    case Use::Sample:
    case Use::InactiveSample:return VK_IMAGE_USAGE_SAMPLED_BIT;
    case Use::StorageRead:
    case Use::StorageUpdate:
    case Use::StorageWrite:return VK_IMAGE_USAGE_STORAGE_BIT;
    case Use::CopySrc:return VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    case Use::CopyUpdate:
    case Use::CopyDst:return VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    case Use::Color:return VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    case Use::Depth:return VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    case Use::Present:return 0;
    default:fail("image","buffer-only access");
    }
}
namespace {
void keyFor(State& s){
    // Keep the full key. Equality of a short hash cannot establish whether a
    // schedule or a barrier is valid. Native handles and lambda state change
    // on slot rotation and are rebound by record(), never retained in a plan.
    auto& k=s.key;
    k.clear();
    k.push_back(s.resources.size());k.push_back(s.tasks.size());
    for(const auto& r:s.resources){
        // A type tag makes the variable-length image and buffer records unambiguous.
        k.push_back(uint64_t(uint8_t(r.owner))|(uint64_t(r.image.handle!=VK_NULL_HANDLE)<<8)|
                    (uint64_t(r.producer.external!=nullptr)<<9)|
                    (uint64_t(r.buffer.concurrent&&r.producer.queue.family!=s.queue.family)<<10));
        k.push_back(r.producer.writes.stages);
        k.push_back(r.producer.writes.access);
        // Transition byte offsets are relative to the view. Its absolute
        // base is validated on import and resolved at recording, like the handle.
        k.push_back(r.buffer.bytes);
        if(r.buffer.handle&&(r.owner==Owner::Persistent||r.owner==Owner::History||r.owner==Owner::Static)){
            k.push_back(r.buffer.initialized.size());
            for(auto range:r.buffer.initialized){k.push_back(range.offset);k.push_back(range.bytes);}
        }
        const auto& i=r.image;
        if(i.handle){
            k.push_back(i.format);k.push_back(*i.layout);k.push_back(i.aspect);
            k.push_back(uint64_t(i.extent.width)<<32|i.extent.height);
            k.push_back(uint64_t(i.layers)<<32|i.mips);
            k.push_back(uint64_t(!i.layouts.empty())<<32|i.samples);
            for(auto layout:i.layouts)k.push_back(layout);
        }
    }
    for(auto& t:s.tasks){
        k.push_back(uint64_t(t.count)<<8|uint8_t(t.kind));
        for(size_t n=t.first;n<t.first+t.count;++n){
            const auto& b=s.uses[n];const auto& a=b.subresources;
            bool bytes=b.offset||b.bytes!=VK_WHOLE_SIZE;
            bool image=specified(a);
            k.push_back(uint64_t(b.resource.index)<<8|uint8_t(b.use)|uint64_t(b.readPrefix!=0)<<61|
                        uint64_t(bytes)<<62|uint64_t(image)<<63);
            if(bytes){
                k.push_back(b.offset);k.push_back(b.bytes);
                if(b.readPrefix)k.push_back(b.readPrefix);
            }
            if(image){
                k.push_back(a.aspectMask);
                k.push_back(uint64_t(a.baseMipLevel)<<32|a.levelCount);
                k.push_back(uint64_t(a.baseArrayLayer)<<32|a.layerCount);
            }
        }
    }
}
}
Graph::Graph(Queue q):p(std::make_unique<State>()){
    p->queue=q;
    reset();
}
Graph::~Graph(){
    // A pool may outlive a discarded graph. It can still retire an issued
    // lease by its actual point, but cannot invent missing layout history.
    for(auto& claim:p->claims){
        *claim.active=nullptr;
        *claim.orphaned=true;
    }
}
void Graph::attach(Graph*& active,TimelinePoint& pending,bool& orphaned){
    p->mutableOnly();
    p->claims.push_back({&active,&pending,&orphaned,p->epoch});
    active=this;
}
void Graph::detach(Graph*& active)noexcept{
    auto& claims=p->claims;
    auto it=std::ranges::find(claims,&active,&State::Claim::active);
    if(it==claims.end())std::terminate();
    if(it->epoch==p->epoch){
        // Destruction before submit invalidates captured objects. Destruction
        // after submit must finish publishing shared layout pointers before
        // the owner can free them, even if another pool acknowledges later.
        p->imports.clear();
        if(!p->submission)p->failed=true;
        else if(!p->published)submitted(p->epoch);
    }
    claims.erase(it);
    active=nullptr;
}
uint64_t Graph::generation()const noexcept{return p->epoch;}
Queue Graph::queue()const noexcept{return p->queue;}
bool Graph::recorded()const noexcept{return p->recorded&&!p->recording&&!p->failed;}
bool Graph::accepts(VkCommandBuffer cmd)const noexcept{
    const auto expected=p->accepted<p->prefixes.size()?p->prefixes[p->accepted]:p->commands;
    return recorded()&&cmd&&cmd==expected&&!p->published&&!p->submission;
}
void Graph::issued(TimelinePoint point)noexcept{
    if(p->accepted<p->prefixes.size()){
        ++p->accepted;
        p->partial=point;
        for(auto& claim:p->claims)if(claim.epoch==p->epoch)*claim.pending=point;
        return;
    }
    p->submission=point;
    for(size_t i=0;i<p->returns.size();++i)
        p->returns[i]->issued_.store(p->signals[i+2].value,std::memory_order_release);
    // Called under the queue lock. Never allocate, invoke callbacks, or
    // release resources. Metadata is committed later by each pool owner.
    for(auto& claim:p->claims)if(claim.epoch==p->epoch)*claim.pending=point;
}
TimelinePoint Graph::completion()const noexcept{return p->submission;}
void Graph::reset(){
    auto& s=*p;
    if(s.recording)fail("reset","cannot discard callbacks while they execute");
    if((s.submission||s.partial)&&std::ranges::any_of(s.claims,[&](auto& c){return c.epoch==s.epoch;}))
        fail("reset","a resource pool still needs the accepted submission");
    s.commands={};s.submission={};s.imports.clear();
    std::ranges::fill(s.imageBuckets,UINT32_MAX);s.layouts.clear();
    s.prefixes.clear();s.accepted=0;s.partial={};
    s.tasks.clear();s.uses.clear();s.resources.clear();s.waits.clear();s.returns.clear();s.signals.clear();
    s.plan=nullptr;s.recorded=s.failed=s.published=false;s.epoch=nextEpoch.fetch_add(1,std::memory_order_relaxed)+1;
    s.stats.resources=s.stats.tasks=0;
    s.stats.batches=s.stats.bufferBarriers=s.stats.imageBarriers=s.stats.coalesced=0;
    s.stats.transitionCapacity=0;
}
Id Graph::buffer(const char* n,BufferView view,Owner owner,Producer producer){
    return importBuffer(n,view,owner,producer,false);
}
Id Graph::external(const char* n,BufferView view,Producer producer){
    return importBuffer(n,view,Owner::External,producer,true);
}
Id Graph::importBuffer(const char* n,BufferView view,Owner owner,Producer producer,bool share,
                       const std::shared_ptr<const void>* pin){
    auto& s=*p;s.mutableOnly();label(n);
    if(!view.handle||!view.bytes||view.bytes==VK_WHOLE_SIZE||view.bytes>UINT64_MAX-view.offset)
        fail(n,"requires a bounded, nonempty buffer range");
    if(!view.usage)fail(n,"missing buffer creation usage");
    if(owner==Owner::Output)fail(n,"expected a presentation image");
    VkDeviceSize end{};
    for(auto range:view.initialized){
        if((owner!=Owner::Persistent&&owner!=Owner::History&&owner!=Owner::Static)||!range.bytes||range.offset<end||range.offset>=view.bytes||
           range.bytes>view.bytes-range.offset)fail(n,"invalid initialized ranges for persistent buffer");
        end=range.offset+range.bytes;
    }
    if(owner==Owner::Static&&!view.initialized.empty()&&
        (view.initialized.size()!=1||view.initialized.front().offset||view.initialized.front().bytes!=view.bytes))
        fail(n,"immutable buffer initialization must cover every byte");
    constexpr auto writes=VK_ACCESS_2_SHADER_WRITE_BIT|VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT|
        VK_ACCESS_2_TRANSFER_WRITE_BIT|VK_ACCESS_2_HOST_WRITE_BIT|VK_ACCESS_2_MEMORY_WRITE_BIT|
        VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    const auto& q=producer.queue;
    const bool bound=q.peer||q.device||q.handle||q.family!=VK_QUEUE_FAMILY_IGNORED||
                     q.peerFamily!=VK_QUEUE_FAMILY_IGNORED||q.computeOnly||
                     q.accelerationStructure||q.rayTracingPipeline||q.rayQuery;
    if(owner==Owner::External){
        if(producer.external){
            if(!pin||bound||!producer.origin||!producer.generation||
               !producer.external->accepts(s.queue,view,producer.ready))
                fail(n,"invalid imported range, queue, owner, version or readiness");
        }else if(!s.queue.acceptsProducer(producer.queue,producer.ready,producer.writes,view.concurrent))
            fail(n,"requires an admitted queue and complete producer release");
        if(!producer.version||!producer.writes.stages||!(producer.writes.access&writes))
            fail(n,"missing external version or producer write scope");
    }else{
        if(producer.version||producer.origin||producer.generation||producer.ready.timeline||producer.ready.value||
           bound||producer.external)
            fail(n,"only an external import accepts a producer identity");
        // A manually imported range may still have earlier queue accesses
        // to order. An explicit dependency does not initialize the range.
        if(producer.writes.stages||producer.writes.access){
            const bool discard=owner==Owner::Slot||owner==Owner::Transient||owner==Owner::Initialize;
            if(!discard||!producer.writes.stages||!(producer.writes.access&writes))
                fail(n,"invalid prior scope for a recycled buffer");
        }
    }
    for(auto& r:s.resources)if(r.buffer.handle==view.handle){
        if(share&&r.owner==Owner::External&&view.offset==r.buffer.offset&&view.bytes==r.buffer.bytes){
            const auto& from=r.producer;
            if(view.identity!=r.buffer.identity||view.usage!=r.buffer.usage||view.concurrent!=r.buffer.concurrent||
               from.external!=producer.external||(!from.external&&!from.queue.sameQueue(producer.queue))||
               from.ready!=producer.ready||
               from.version!=producer.version||from.origin!=producer.origin||from.generation!=producer.generation||
               from.writes.stages!=producer.writes.stages||from.writes.access!=producer.writes.access)
                fail(n,"conflicting identities for an external publication");
            const auto index=uint32_t(&r-s.resources.data());
            const auto found=std::ranges::find(s.imports,index,&State::Import::index);
            if(bool(pin)!=(found!=s.imports.end()))
                fail(n,"mixed frame and pool ownership for an external publication");
            if(pin){
                const auto& existing=*found->pin;
                if(existing.get()!=pin->get()||existing.owner_before(*pin)||pin->owner_before(existing))
                    fail(n,"conflicting leases for an external publication");
            }
            return {index,s.epoch};
        }
        if(view.offset<r.buffer.offset+r.buffer.bytes&&r.buffer.offset<view.offset+view.bytes)
            fail(n,"duplicate or overlapping buffer import, reuse its resource id");
    }
    const auto index=uint32_t(s.resources.size());
    s.resources.push_back({n,owner,view,{},producer});
    if(pin){
        try{s.imports.push_back({index,pin});}
        catch(...){s.resources.pop_back();throw;}
    }
    return {index,s.epoch};
}
Id Graph::findImage(VkImage image)const noexcept{
    const auto& s=*p;
    if(s.imageBuckets.empty())return {};
    return {s.imageBuckets[imageBucket(s,image)],s.epoch};
}
Id Graph::image(const char* n,ImageView v,Owner owner){
    auto& s=*p;s.mutableOnly();label(n);
    if(!v.handle||!v.layout||!v.layers||!v.mips||!v.samples||!v.aspect||!v.extent.width||
       !v.extent.height||v.format==VK_FORMAT_UNDEFINED)
        fail(n,"requires a complete whole-image description");
    if(owner==Owner::External||owner==Owner::Readback||owner==Owner::Upload)fail(n,"expected a buffer");
    if(!v.usage)fail(n,"missing image creation usage");
    if(!v.shape.valid(v.extent,v.layers,v.mips,v.samples))
        fail(n,"invalid sample or mip count");
    if(!v.layouts.empty()&&(v.layouts.size()!=uint64_t(v.layers)*v.mips||v.layout!=v.layouts.data()))
        fail(n,"invalid layer and mip layout storage");
    if(owner==Owner::Initialize&&(v.layouts.empty()||std::ranges::any_of(v.layouts,[](auto value){
        return value!=VK_IMAGE_LAYOUT_UNDEFINED;
    })))fail(n,"immutable image needs fresh layout storage");
    if(s.layouts.size()>=s.imageBuckets.size()/2){
        s.imageBuckets.resize(std::max<size_t>(16,s.imageBuckets.size()*2));
        std::ranges::fill(s.imageBuckets,UINT32_MAX);
        for(uint32_t i=0;i<s.resources.size();++i)
            if(auto handle=s.resources[i].image.handle)s.imageBuckets[imageBucket(s,handle)]=i;
    }
    auto& bucket=s.imageBuckets[imageBucket(s,v.handle)];
    // Accepted spans are disjoint. Only the two neighbours can overlap.
    const State::LayoutSpan span{v.layout,v.layout+std::max(size_t(1),v.layouts.size())};
    std::less<const VkImageLayout*> less;
    const auto next=std::ranges::lower_bound(s.layouts,span.begin,less,&State::LayoutSpan::begin);
    if((next!=s.layouts.end()&&less(next->begin,span.end))||
       (next!=s.layouts.begin()&&less(span.begin,(next-1)->end))||
       bucket!=UINT32_MAX)
        fail(n,"duplicate image import or overlapping layout storage");
    s.resources.push_back({n,owner,{},v});
    try{
        s.layouts.insert(next,span);
    }catch(...){
        s.resources.pop_back();
        throw;
    }
    bucket=uint32_t(s.resources.size()-1);
    return {bucket,s.epoch};
}
BufferView Graph::resolve(const Binding& b)const{
    const auto& r=resource(b.resource);
    auto v=r.buffer;
    if(!v.handle||specified(b.subresources))fail(r.name,"expected a buffer range");
    if(b.readPrefix&&(b.use!=Use::StorageRead||b.readPrefix>b.offset))
        fail(r.name,"invalid storage read prefix");
    if(b.offset>=v.bytes)fail(r.name,"byte offset outside imported range");
    const auto remaining=v.bytes-b.offset;
    const auto bytes=b.bytes==VK_WHOLE_SIZE?remaining:b.bytes;
    if(!bytes||bytes>remaining)fail(r.name,"invalid byte range");
    const auto required=bufferUsage(b.use);
    if((v.usage&required)!=required)fail(r.name,"buffer usage excludes requested access");
    v.offset+=b.offset;v.bytes=bytes;v.initialized={};
    if(b.use==Use::Indirect&&v.offset%4)fail(r.name,"misaligned indirect offset");
    return v;
}
VkImageSubresourceRange Graph::imageRange(const Binding& b)const{
    const auto& r=resource(b.resource);
    const auto& v=r.image;
    if(!v.handle||b.offset||b.bytes!=VK_WHOLE_SIZE||b.readPrefix)fail(r.name,"expected an image range");
    const auto required=imageUsage(b.use);
    if((v.usage&required)!=required)fail(r.name,"image usage excludes requested access");
    auto a=b.subresources;
    if(!specified(a))return {v.aspect,0,v.mips,0,v.layers};
    if(a.aspectMask!=v.aspect||a.baseMipLevel>=v.mips||a.baseArrayLayer>=v.layers)
        fail(r.name,"invalid aspect, mip or array layer");
    const auto mips=v.mips-a.baseMipLevel,layers=v.layers-a.baseArrayLayer;
    if(a.levelCount==VK_REMAINING_MIP_LEVELS)a.levelCount=mips;
    if(a.layerCount==VK_REMAINING_ARRAY_LAYERS)a.layerCount=layers;
    if(!a.levelCount||a.levelCount>mips||!a.layerCount||a.layerCount>layers)
        fail(r.name,"invalid mip or layer count");
    if(v.layouts.empty()&&(a.levelCount!=v.mips||a.layerCount!=v.layers))
        fail(r.name,"partial image binding needs per-subresource layout storage");
    return a;
}
void Graph::validateBindings(std::span<const Binding> bindings)const{
    // A large sampled table normally references different resources.
    // Only a clear bit proves uniqueness. Aliases and collisions still
    // go through the full range, access and layout checks below.
    std::array<uint64_t,64> seen;
    const bool table=bindings.size()>=32;
    if(table)seen.fill(0);
    for(size_t i=0;i<bindings.size();++i){
        const auto& b=bindings[i];const auto& r=resource(b.resource);
        if(r.buffer.handle)resolve(b);
        else imageRange(b);
        if(table){
            const auto id=b.resource.index;
            auto& word=seen[(id>>6)%seen.size()];
            const uint64_t bit=uint64_t(1)<<(id&63u);
            if(!(word&bit)){word|=bit;continue;}
        }
        for(size_t j=0;j<i;++j)if(bindings[j].resource.index==b.resource.index){
            // Read-only ports may share texels or bytes when their layouts
            // agree. Sampling and storage still require different layouts.
            if(b.use==bindings[j].use&&
               (b.use==Use::StorageRead||b.use==Use::Sample||b.use==Use::BuildInput))continue;
            if(r.buffer.handle){
                auto x=resolve(b),y=resolve(bindings[j]);
                if(x.offset+x.bytes<=y.offset-bindings[j].readPrefix||y.offset+y.bytes<=x.offset-b.readPrefix)continue;
            }else{
                auto x=imageRange(b),y=imageRange(bindings[j]);
                if(x.baseMipLevel+x.levelCount<=y.baseMipLevel||y.baseMipLevel+y.levelCount<=x.baseMipLevel||
                   x.baseArrayLayer+x.layerCount<=y.baseArrayLayer||y.baseArrayLayer+y.layerCount<=x.baseArrayLayer)continue;
            }
            fail(r.name,"overlapping declarations in a task. Use StorageUpdate for read-modify-write");
        }
    }
}
void Graph::task(const char* n,Kind kind,std::span<const Binding> bindings,Record callback){
    auto& s=*p;s.mutableOnly();label(n);
    if(!callback)fail(n,"requires a command callback");
    if((kind==Kind::Boundary)!=bindings.empty())fail(n,"only scheduling boundaries use no resources");
    const size_t first=s.uses.size();
    validateBindings(bindings);
    s.uses.insert(s.uses.end(),bindings.begin(),bindings.end());
    s.tasks.push_back({n,kind,uint32_t(first),uint32_t(bindings.size()),std::move(callback)});
}
void Graph::compile(){
    auto& s=*p;
    if(s.failed)fail("compile","reset the invalidated recording first");
    if(s.plan){
        size_t slot=0;
        for(const auto& r:s.resources)if(r.image.handle){
            auto layouts=r.image.layouts.empty()?std::span(r.image.layout,1):r.image.layouts;
            for(auto layout:layouts)if(layout!=s.plan->initialLayouts[slot++])
                fail(r.name,"image layout changed between compilation and recording");
        }
        return;
    }
    if(s.tasks.empty())fail("empty","no tasks");
    keyFor(s);
    for(auto& plan:s.cache)if(plan.key==s.key){
        s.plan=&plan;++s.stats.cacheHits;break;
    }
    if(!s.plan){
        Compiled plan;
        plan.key=s.key;
        compileSync(*this,plan,s.queue);
        if(s.cache.size()==maxPlans){
            auto& dst=*std::ranges::min_element(s.cache,{},&Compiled::lastUse);
            dst=std::move(plan);s.plan=&dst;
        }else s.plan=&s.cache.emplace_back(std::move(plan));
        ++s.stats.compilations;
    }
    s.stats.cacheEntries=s.cache.size();
    s.stats.resources=uint32_t(s.resources.size());s.stats.tasks=uint32_t(s.tasks.size());
    s.plan->lastUse=s.epoch;s.stats.coalesced=s.plan->coalesced;
    s.stats.transitionCapacity=s.plan->transitions.capacity();
}
// The compiled plan contains only consumed sources. Bind current handles
// and values at recording, including after cache hits. The first wait and
// two leading signals are reserved for WSI and the device completion point.
static void collectWaits(State& s){
    s.waits.clear();s.returns.clear();s.signals.clear();
    for(const auto& input:s.plan->inputs){
        const auto& resource=s.resources[input.id];
        const auto& p=resource.producer;
        if(!p.external&&(!s.queue.peer||p.queue.handle!=s.queue.peer||!p.ready))continue;
        if(p.external){
            if(!p.external->accepts(s.queue,resource.buffer,p.ready))
                fail(resource.name,"external ownership already returned");
            if(s.signals.empty())s.signals.resize(2);
            for(size_t i=2;i<s.signals.size();++i)if(s.signals[i].semaphore==p.external->consumed)
                fail(resource.name,"duplicate return semaphore");
            VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
            signal.semaphore=p.external->consumed;
            signal.value=p.ready.value;
            signal.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            s.signals.push_back(signal);
            s.returns.push_back(p.external);
        }
        if(s.waits.empty())s.waits.emplace_back();
        auto found=std::find_if(s.waits.begin()+1,s.waits.end(),
            [&](const auto& w){return w.semaphore==p.ready.timeline;});
        if(found==s.waits.end()){
            VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
            wait.semaphore=p.ready.timeline;
            wait.value=p.ready.value;
            wait.stageMask=input.stages;
            s.waits.push_back(wait);
        }else{
            found->value=std::max(found->value,p.ready.value);
            found->stageMask|=input.stages;
        }
    }
    for(auto* slot:s.returns)for(const auto& wait:s.waits)
        if(wait.semaphore==slot->consumed)fail("external slot","cyclic wait and return");
}
std::span<const VkSemaphoreSubmitInfo> Graph::returns()const noexcept{
    if(!recorded()||p->signals.empty())return {};
    return std::span{p->signals}.subspan(2);
}
bool Graph::canReturn()const noexcept{
    // Called under the destination queue lock. Two parallel recorders
    // may prepare the same lease but only one submission can consume it.
    for(size_t i=0;i<p->returns.size();++i)
        if(p->returns[i]->issued()>=p->signals[i+2].value)return false;
    return true;
}
std::span<const VkSemaphoreSubmitInfo> Graph::signals(std::span<const VkSemaphoreSubmitInfo> header)noexcept{
    if(p->signals.empty())return header;
    auto values=std::span{p->signals}.subspan(2-header.size());
    std::copy(header.begin(),header.end(),values.begin());
    return values;
}
std::span<const VkSemaphoreSubmitInfo> Graph::dependencies()const noexcept{
    if(!recorded()||p->waits.empty()||p->partial)return {};
    return std::span{p->waits}.subspan(1);
}
std::span<const VkSemaphoreSubmitInfo> Graph::waits(const VkSemaphoreSubmitInfo& extra)noexcept{
    if(p->waits.empty())return {&extra,size_t(bool(extra.semaphore))};
    if(extra.semaphore){p->waits[0]=extra;return p->waits;}
    return std::span{p->waits}.subspan(1);
}
uint64_t Graph::record(VkCommandBuffer cmd,const DebugLabels* labels,std::span<const PassRange> passes){
    auto& s=*p;
    if(!cmd||s.recorded||s.failed)fail("record","requires a live command buffer and one recording per stream");
    compile();
    if(!s.plan->inputs.empty())collectWaits(s);
    s.recorded=s.recording=true;
    s.commands=cmd;
    s.labels=labels&&labels->begin&&labels->end?labels:nullptr;
    try{recordSync(s,passes);}
    catch(...){
        if(s.activeLabel)s.endLabel();
        s.recording=false;s.failed=true;throw;
    }
    s.recording=false;
    return s.epoch;
}
void Graph::resumeIn(VkCommandBuffer next){
    auto& s=*p;
    if(!s.recording||!next||next==s.commands||std::ranges::find(s.prefixes,next)!=s.prefixes.end())
        fail("segment","expected a distinct active command buffer");
    if(!s.returns.empty())
        fail("segment","return an exclusive external producer before a new queue handoff");
    s.prefixes.push_back(s.commands);
    // Each side of an external queue handoff owns a balanced label pair.
    const auto* resume=s.activeLabel;
    if(resume)s.endLabel();
    s.commands=next;
    if(resume)s.beginLabel(resume);
}
TimelinePoint Graph::partial()const noexcept{return p->submission?TimelinePoint{}:p->partial;}
bool Graph::submitted(uint64_t generation){
    auto& s=*p;
    if(!recorded()||generation!=s.epoch)fail("submission","stale or incomplete recording");
    if(s.published)return false;
    const auto& plan=*s.plan;
    size_t slot=0;
    for(const auto& r:s.resources){
        if(r.image.handle){
            auto layouts=r.image.layouts.empty()?std::span(r.image.layout,1):r.image.layouts;
            for(auto& layout:layouts)layout=plan.finalLayouts[slot++];
        }
    }
    s.published=true;
    return true;
}
std::span<const ByteRange> Graph::initialized(Id id)const{
    const auto& r=resource(id);
    if((r.owner!=Owner::Persistent&&r.owner!=Owner::History)||!r.buffer.handle||!p->plan)
        fail(r.name,"initialized ranges require a compiled persistent buffer");
    return p->plan->initialized[id.index];
}
const Stats& Graph::stats()const{return p->stats;}
std::span<const Lifetime> Graph::lifetimes()const{return p->plan?std::span(p->plan->lifetime):std::span<Lifetime>();}
std::span<const Resource> Graph::resources()const{return p->resources;}
const Resource& Graph::resource(Id id)const{
    if(id.epoch!=p->epoch||id.index>=p->resources.size())fail("resource","invalid or stale resource id");
    return p->resources[id.index];
}
std::span<const Task> Graph::tasks()const{return p->tasks;}
std::span<const Binding> Graph::bindings(const Task& t)const{return std::span(p->uses).subspan(t.first,t.count);}
} // namespace studio::gpu
