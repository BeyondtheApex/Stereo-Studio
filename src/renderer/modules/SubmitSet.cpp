#include "SubmitSet.hpp"
#include "../SubmitPass.h"
#include "gpu/interop/Ownership.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <cstddef>
#include <map>
#include <stdexcept>

namespace studio::render::modules {
using namespace gpu;
using namespace wire;
namespace {
using Clock=std::chrono::steady_clock;
uint64_t duration(Clock::time_point start){
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count());
}
void require(bool ok,const std::string& why){
    if(!ok)throw std::invalid_argument(why);
}
VkSemaphoreSubmitInfo operation(VkSemaphore semaphore,uint64_t value){
    VkSemaphoreSubmitInfo op{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    op.semaphore=semaphore;op.value=value;op.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    return op;
}
struct Code {
    std::shared_ptr<const Library> library;
    const StudioSubmitPassApi* api{};
    explicit Code(std::shared_ptr<const Library> image):library(std::move(image)){
        const auto& m=*library;
        api=m.named?reinterpret_cast<StudioSubmitPassByNameEntry>(m.entry)(STUDIO_SUBMIT_PASS_ABI,m.name.c_str()):
                    reinterpret_cast<StudioSubmitPassEntry>(m.entry)(STUDIO_SUBMIT_PASS_ABI);
        require(m.submitted&&api&&api->size>=offsetof(StudioSubmitPassApi,inherit)&&api->abi==STUDIO_SUBMIT_PASS_ABI&&
                m.abi==api->abi&&api->create&&api->submit&&api->releaseHandles&&api->commit&&
                api->quiescent&&api->destroy,m.name+" / incompatible queue ABI");
        const uint32_t mode=m.viewMode=="batch"?STUDIO_PASS_BATCH:
            m.viewMode=="single"?STUDIO_PASS_SINGLE:STUDIO_PASS_INDEPENDENT;
        require(api->name&&m.name==api->name&&m.contract==api->contract&&m.configVersion==api->configVersion&&
                api->mode==mode&&api->maxBatch==m.maxBatch&&api->history==uint32_t(m.history),
                m.name+" / native queue module or port contract mismatch");
        const auto memory=m.opaqueWin32?STUDIO_SUBMIT_OPAQUE_WIN32_MEMORY:STUDIO_SUBMIT_D3D12_RESOURCE;
        const auto semaphore=m.opaqueWin32?STUDIO_SUBMIT_OPAQUE_WIN32_TIMELINE:STUDIO_SUBMIT_D3D12_FENCE;
        require(api->memoryType==memory&&api->semaphoreType==semaphore,
                m.name+" / memory or synchronization type differs from manifest");
    }
};

// Publications pin this lease even if a new installation takes over. Tear
// down the Vulkan imports before their exporter and lastly the DLL.
struct Lease {
    std::shared_ptr<Code> code;
    std::unique_ptr<interop::ExternalMemory> memory;
    void* handle{};
    uint64_t generation=freshSourceId();
    bool openHandles{};
    ~Lease(){
        memory.reset();
        if(handle){
            if(openHandles)code->api->releaseHandles(handle);
            code->api->destroy(handle);
        }
    }
};
struct History {uint64_t count{};bool reset=true;};
}

struct SubmitSet::Node {
    Device& device;
    PassCosts& stats;
    const RenderExternal& step;
    std::shared_ptr<Lease> lease=std::make_shared<Lease>();
    std::string label;
    std::vector<uint32_t> indices;
    std::vector<Binding> bindings;
    std::vector<StudioRenderView> views;
    std::vector<StudioRenderPort> ports;
    std::vector<interop::Ownership> transfers;
    std::vector<History> history;
    uint32_t ordinal{},slot{};
    std::span<const std::unique_ptr<Node>> closeGroup;
    uint64_t sequence{},coverage{};
    Sample last{},sample{};
    Commands* recording{};
    bool attempted{},quarantine{};
    StudioSubmitReceipt receipt{};
    VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};

    Node(Device& d,PassCosts& costs,const Plan::Data& plan,const RenderExternal& e,
         std::shared_ptr<Code> code,uint32_t slots,uint32_t index,uint32_t start,uint64_t& budget):
        device(d),stats(costs),step(e),label(e.name+" / "+e.extension.name+" / "+e.instance),
        transfers(slots),ordinal(index){
        const auto group=std::span(e.bindings).subspan(start,std::min(e.batchWidth,uint32_t(e.bindings.size())-start));
        history.resize(group.size());
        const auto& api=*code->api;
        require(slots<=api.maxSlots,label+" / insufficient queue slots");
        lease->code=std::move(code);
        std::vector<StudioSubmitResource> resources;
        std::vector<interop::Surface> shapes;
        std::vector<uint32_t> routes;
        std::map<uint32_t,uint32_t> assigned;
        std::vector<std::vector<const StudioRenderPort*>> perResource;
        ports.reserve(group.size()*group.front().ports.size());
        for(auto& binding:group){
            auto first=ports.size();
            if(binding.id)label+=" / "+*binding.id;
            for(auto& port:binding.ports){
                const auto& s=port.view;
                const auto& r=plan.ir.resources[s.index];
                const auto& store=plan.storage[s.index];
                auto& v=ports.emplace_back(describePort(d,plan,port));
                auto [at,fresh]=assigned.emplace(s.index,uint32_t(resources.size()));
                if(fresh){
                    indices.push_back(s.index);
                    const bool image=store.format!=VK_FORMAT_UNDEFINED;
                    require(store.sharedQueue&&store.reuse==UINT32_MAX,label+" / queue allocation alias");
                    resources.push_back({sizeof(StudioSubmitResource),at->second,store.format,
                        image?r.width:0u,image?r.height:0u,image?r.layers:0u,
                        image?store.usage:0u,image?0u:store.usage,image?0ull:r.width});
                    shapes.push_back({store.format,{r.width,r.height},r.layers,image?0ull:r.width,store.usage});
                    perResource.emplace_back();
                }
                routes.push_back(at->second);
                perResource[at->second].push_back(&v);
            }
            views.push_back({sizeof(StudioRenderView),uint32_t(api.history),binding.id?binding.id->c_str():nullptr,
                             1,uint32_t(ports.size()-first),ports.data()+first});
        }
        const auto count=uint32_t(resources.size());
        require(count&&count<=STUDIO_SUBMIT_MAX_RESOURCES,label+" / invalid shared resource count");
        coverage=count==64?UINT64_MAX:(uint64_t(1)<<count)-1;
        // The adapter transitions entire committed allocations. A single
        // ownership interval can represent many array-layer ports. Insist
        // that each layer participates, with a single entry/exit state.
        bindings.reserve(count);
        for(uint32_t i=0;i<count;++i){
            const auto& selected=perResource[i];
            const auto& v=*selected.front();
            require(std::ranges::all_of(selected,[&](auto* other){return other->access==v.access;}),
                    label+" / conflicting whole-resource access");
            auto use=v.access==STUDIO_PASS_SAMPLE?Use::Sample:v.access==STUDIO_PASS_READ?Use::StorageRead:
                v.access==STUDIO_PASS_WRITE?Use::StorageWrite:v.access==STUDIO_PASS_UPDATE?Use::StorageUpdate:Use::Uniform;
            Binding b{{},use};
            if(v.format){
                auto layers=resources[i].layers;
                std::vector<bool> covered(layers);
                for(auto* part:selected)for(uint32_t j=0;j<part->range.layerCount;++j)
                    covered.at(part->range.baseArrayLayer+j)=true;
                require(std::ranges::all_of(covered,[](bool bit){return bit;}),label+" / unclaimed image layer");
                b.subresources={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,layers};
            }else{
                auto ranges=selected;
                std::ranges::sort(ranges,{},&StudioRenderPort::offset);
                VkDeviceSize end{};
                for(auto* part:ranges){
                    require(part->offset<=end,label+" / unclaimed buffer interval");
                    end=std::max(end,part->offset+part->bytes);
                }
                require(end==resources[i].bytes,label+" / partial buffer ownership");
                b.bytes=end;
            }
            bindings.push_back(b);
        }

        auto& memory=lease->memory;
        const bool opaque=lease->code->library->opaqueWin32;
        memory=std::make_unique<interop::ExternalMemory>(d,shapes,
            opaque?interop::Transport::OpaqueWin32:interop::Transport::D3D12);
        const auto& adapter=memory->identity();
        StudioSubmitCreate create{sizeof(StudioSubmitCreate),STUDIO_SUBMIT_PASS_ABI,slots,adapter.mask,{},
            adapter.device,lease->generation,step.name.c_str(),step.instance.c_str(),step.config.data(),
            uint32_t(step.config.size()),resources.data(),count,views.data(),uint32_t(views.size()),
            routes.data(),uint32_t(routes.size())};
        std::memcpy(create.luid,adapter.luid.data(),adapter.luid.size());
        std::vector<void*> handles(size_t(slots)*count);
        StudioSubmitOpaqueImports payload{};
        auto& out=payload.base;
        out.size=opaque?sizeof(payload):sizeof(out);
        std::vector<uint32_t> types(opaque?handles.size():0,UINT32_MAX);
        std::vector<uint64_t> sizes(types.size());
        payload.memoryTypes=types.data();
        payload.allocationBytes=sizes.data();
        out.resources=handles.data();out.count=uint32_t(handles.size());
        lease->openHandles=true;
        auto rc=api.create(&create,&out,&lease->handle);
        if(rc==STUDIO_PASS_DEVICE_LOST)STUDIO_VK(VK_ERROR_DEVICE_LOST);
        require(rc==STUDIO_PASS_OK&&lease->handle,label+" / queue prepare failed status "+std::to_string(rc));
        require(out.size>=sizeof(out)&&out.resources==handles.data()&&out.count==handles.size()&&
                out.deviceId==adapter.device&&out.generation==lease->generation&&out.nodeMask==adapter.mask&&
                !std::memcmp(out.luid,create.luid,sizeof(create.luid)),label+" / foreign adapter or resource generation");
        require(out.sharedBytes&&out.privateBytes<=UINT64_MAX-out.sharedBytes&&
                out.privateBytes+out.sharedBytes<=budget,label+" / queue memory budget exceeded");
        budget-=out.privateBytes+out.sharedBytes;
        if(opaque)require(out.size>=sizeof(payload)&&payload.memoryTypes==types.data()&&
                           payload.allocationBytes==sizes.data()&&
                           !std::memcmp(payload.deviceUUID,adapter.deviceUUID.data(),VK_UUID_SIZE)&&
                           !std::memcmp(payload.driverUUID,adapter.driverUUID.data(),VK_UUID_SIZE),
                           label+" / opaque device, driver or allocation table mismatch");
        memory->importHandles(handles,out.ready,out.returned,types,sizes);
        api.releaseHandles(lease->handle);
        lease->openHandles=false;
        require(out.sharedBytes>=memory->requiredBytes(),label+" / undersized shared allocation: provided "+
            std::to_string(out.sharedBytes)+", Vulkan requires "+std::to_string(memory->requiredBytes()));
        stats.importedBytes+=out.sharedBytes;
        stats.importedHandles+=handles.size()+2;
        stats.persistentBytes+=out.privateBytes;
        for(uint32_t k=0;k<slots;++k)for(uint32_t i=0;i<count;++i)
            transfers[k].add(d.family,memory->resource(k,i,{}),perResource[i].front()->layout);
        ++stats.created;++stats.instances;
    }


    void inherit(const SubmitSet& prior){
        const auto& current=*lease->code;
        auto api=current.api;
        if(!api->history||api->size<sizeof(*api)||!api->inherit)return;
        for(const auto& previous:prior.nodes){
            const auto& old=*previous;
            const auto& source=*old.lease->code;
            if(old.quarantine||old.attempted||step.instance!=old.step.instance||
               step.config!=old.step.config||current.library->identity!=source.library->identity||
               current.library->entry!=source.library->entry)continue;
            for(uint32_t i=0;i<views.size();++i){
                const auto& v=views[i];
                for(uint32_t j=0;j<old.views.size();++j){
                    const auto& was=old.views[j];
                    const auto& h=old.history[j];
                    if(!h.count||h.reset||bool(v.id)!=bool(was.id)||(v.id&&std::strcmp(v.id,was.id))||
                       v.portCount!=was.portCount||!std::equal(v.ports,v.ports+v.portCount,was.ports,samePort))continue;
                    const auto rc=api->inherit(lease->handle,i,old.lease->handle,j);
                    if(rc==STUDIO_PASS_DEVICE_LOST)STUDIO_VK(VK_ERROR_DEVICE_LOST);
                    require(rc==STUDIO_PASS_OK,label+" / queue history adoption failed");
                    history[i]=h;
                    last=old.last;
                    ++stats.remapped;
                }
            }
        }
    }

    void stage(Graph& graph,std::span<const Id> ids,Commands& frame,uint32_t k,const Sample& now){
        ensure(!attempted&&!quarantine&&sequence<UINT64_MAX-1,"External queue unavailable");
        sample=now;slot=k;recording=&frame;
        for(size_t i=0;i<bindings.size();++i)bindings[i].resource=ids[indices[i]];
        for(size_t i=0;i<views.size();++i){
            auto& v=views[i];
            auto& h=history[i];
            v.reset=lease->code->api->history&&(h.reset||sample.origin!=last.origin||
                    sample.epoch!=last.epoch||sample.seconds<last.seconds);
            v.sample=v.reset?1:h.count+1;
        }
        graph.task(step.name.c_str(),Kind::Compute,bindings,[this,&graph](VkCommandBuffer cmd){
            ensure(cmd==recording->prefix,"Out-of-order external queue segment");
            const auto& cross=transfers[slot];
            cross.release.record(cmd);
            if(!closeGroup.empty()){
                graph.resumeIn(recording->next);
                for(auto& member:closeGroup)member->transfers[slot].acquire.record(recording->next);
            }
        });
    }

    void invoke(){
        auto& memory=*lease->memory;
        StudioSubmitRequest request{sizeof(request),slot,device.generation,lease->generation,
            sequence,sequence,coverage,sample.origin,sample.epoch,sample.sequence,sample.seconds,
            sample.predictedNs,views.data(),uint32_t(views.size())};
        receipt={sizeof(StudioSubmitReceipt),STUDIO_QUEUE_UNKNOWN};
        attempted=true;
        wait={VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
        ++stats.calls;
        const auto status=lease->code->api->submit(lease->handle,&request,&receipt);
        if(receipt.size>=sizeof(receipt)&&receipt.state==STUDIO_QUEUED&&receipt.slot==slot&&
           receipt.deviceId==device.generation&&receipt.generation==lease->generation&&
           receipt.value==sequence&&receipt.coverage==coverage){
            ++stats.queueSubmissions;
            stats.dispatches+=receipt.commands.dispatches;
            stats.internalBarriers+=receipt.commands.barriers;
            stats.copyBytes+=receipt.commands.copyBytes;
            wait=operation(memory.returned(),sequence);
            if(status==STUDIO_PASS_OK)return;
        }else if(receipt.size<sizeof(receipt)||receipt.state!=STUDIO_NOT_QUEUED){
            quarantine=true;++stats.quarantines;
            throw std::runtime_error(label+" / invalid external receipt, generation isolated");
        }
        if(status==STUDIO_PASS_DEVICE_LOST)STUDIO_VK(VK_ERROR_DEVICE_LOST);
        throw std::runtime_error(label+(wait.semaphore?" / cancelled after enqueue":" / not queued")+
                                 " status "+std::to_string(status));
    }
    void complete(bool published)noexcept{
        if(!attempted)return;
        attempted=false;
        StudioSubmitCommit info{sizeof(info),slot,uint32_t(published),device.generation,lease->generation,
                                wait.semaphore?sequence:0};
        lease->code->api->commit(lease->handle,&info);
        if(!published){
            ++stats.cancelled;
            for(auto& h:history)h.reset=true;
            return;
        }
        recording->receipt=sequence;
        ++stats.submitted;
        last=sample;
        for(size_t i=0;i<views.size();++i){
            stats.resets+=views[i].reset;
            history[i]={views[i].sample,false};
        }
    }
};

SubmitSet::SubmitSet(Device& d,const Plan::Data& plan,uint32_t slots,PassCosts& costs,
                     Activation& libraries,const SubmitSet* prior):
    device(d),stats(costs),byStep(plan.ir.steps.size()){
    std::map<std::pair<std::string,std::string>,std::shared_ptr<Code>> opened;
    uint32_t steps=0;
    bool adjacent=false;
    for(auto& p:plan.work){
        if(!p.extension||!p.extension->metadata.submitted){adjacent=false;continue;}
        const auto& m=p.extension->metadata;
        const auto& e=std::get<RenderExternal>(plan.ir.steps[p.index].value);
        const auto& ext=e.extension;
        try{
            for(auto& need:m.requirements)
                require(need=="D3D12_RESOURCE"||need=="D3D12_FENCE"||
                        need=="OPAQUE_WIN32_MEMORY"||need=="OPAQUE_WIN32_TIMELINE"||enabled(d,need),
                        "Device capability not enabled: "+need);
            auto& code=opened[{ext.manifest,ext.name}];
            if(!code){
                auto start=Clock::now();
                code=std::make_shared<Code>(libraries.open(p.extension->directory,ext.manifest,m));
                stats.loadNs+=duration(start);
            }
            require(code->library->manifestDigest==m.manifestDigest&&code->library->identity==m.identity,
                    "Manifest changed during activation");
            auto start=Clock::now();
            auto& span=byStep[p.index];
            span.first=uint32_t(nodes.size());
            uint64_t budget=e.budgetBytes?*e.budgetBytes:UINT64_MAX;
            for(uint32_t offset=0;offset<e.bindings.size();offset+=e.batchWidth)
                nodes.push_back(std::make_unique<Node>(d,stats,plan,e,code,slots,uint32_t(nodes.size()),offset,budget));
            span.end=uint32_t(nodes.size());
            if(prior && &prior->device==&d)
                for(uint32_t i=span.first;i<span.end;++i)nodes[i]->inherit(*prior);
            stats.createNs+=duration(start);
            // Planning gives each foreign queue an exclusive, disjoint
            // allocation set. With no intervening host work, release all
            // such sets in one batch and join their return points once.
            if(adjacent)groups.back().end=span.end;
            else groups.push_back(span);
            adjacent=true;
            ++steps;
        }catch(const std::exception& error){
            throw std::runtime_error(e.name+" / "+ext.name+" / "+e.instance+" / prepare: "+error.what());
        }
    }
    ensure(steps==plan.submitCount,"External submission count changed");
    for(auto [first,end]:groups)
        nodes[end-1]->closeGroup=std::span(nodes).subspan(first,end-first);
    readySignals.resize(nodes.size());returnedWaits.resize(nodes.size());
    commands.resize(slots*nodes.size());
    VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    info.queueFamilyIndex=device.family;
    STUDIO_VK(vkCreateCommandPool(device.dev,&info,nullptr,&recovery));
}
SubmitSet::~SubmitSet(){
    vkDestroyCommandPool(device.dev,recovery,nullptr);
}
void SubmitSet::mount(Resources& pool,std::span<const Resources::Index> ids){
    for(auto& n:nodes){
        std::vector<Resources::Mounted> mounts(n->transfers.size());
        for(uint32_t i=0;i<n->indices.size();++i){
            for(uint32_t k=0;k<mounts.size();++k)
                mounts[k]=n->lease->memory->resource(k,i,n->lease);
            pool.mount(ids[n->indices[i]],mounts);
        }
    }
}
std::span<SubmitSet::Commands> SubmitSet::frame(uint32_t k){
    return std::span(commands).subspan(k*nodes.size(),nodes.size());
}
void SubmitSet::allocate(uint32_t k,VkCommandPool pool,VkCommandBuffer tail){
    auto slice=frame(k);
    VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    info.commandPool=pool;info.commandBufferCount=1;
    for(size_t g=groups.size();g-->0;){
        auto [first,end]=groups[g];
        auto& c=slice[first];
        c.next=tail;
        STUDIO_VK(vkAllocateCommandBuffers(device.dev,&info,&c.prefix));
        // Dedicated imports do not change over the installation. Reserve
        // their return before any release and keep these primary commands
        // outside the frame pool reset. Each retry first retires this slot.
        auto back=info;
        back.commandPool=recovery;
        STUDIO_VK(vkAllocateCommandBuffers(device.dev,&back,&c.cancel));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        STUDIO_VK(vkBeginCommandBuffer(c.cancel,&begin));
        for(auto i=first;i<end;++i){
            nodes[i]->transfers[k].acquire.record(c.cancel);
            if(i!=first)slice[i]=c;
        }
        STUDIO_VK(vkEndCommandBuffer(c.cancel));
        tail=c.prefix;
    }
}
void SubmitSet::add(uint32_t index,Graph& graph,std::span<const Id> ids,uint32_t k,const Sample& now){
    const auto span=byStep.at(index);
    const auto slots=frame(k);
    for(auto i=span.first;i<span.end;++i)nodes[i]->stage(graph,ids,slots[i],k,now);
}
VkCommandBuffer SubmitSet::begin(uint32_t k,const VkCommandBufferBeginInfo& info){
    slot=k;
    auto slice=frame(k);
    for(auto& c:slice)c.receipt=0;
    for(auto g:groups)STUDIO_VK(vkBeginCommandBuffer(slice[g.first].prefix,&info));
    return slice.front().prefix;
}

void SubmitSet::submit(QueueBatch& tail,TimelinePoint& point){
    auto slice=frame(slot);
    for(auto g:groups)STUDIO_VK(vkEndCommandBuffer(slice[g.first].prefix));
    Range outstanding{};
    std::span<const VkSemaphoreSubmitInfo> waits;
    try{
        for(auto g:groups){
            auto signals=std::span(readySignals).subspan(g.first,g.end-g.first);
            for(auto i=g.first;i<g.end;++i){
                auto& n=*nodes[i];
                readySignals[i]=operation(n.lease->memory->ready(),++n.sequence);
                n.wait={VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
            }
            QueueBatch prefix{.source="renderer-release",.command=slice[g.first].prefix,.graph=tail.graph,
                .recordStart=tail.recordStart,.version=tail.version,.slot=slot,
                .timelineWaits=waits,.timelineSignals=signals};
            STUDIO_VK(device.submit(prefix,point));
            ++stats.hostPrefixes;stats.gpuWaits+=waits.size();
            outstanding=g;
            for(auto i=g.first;i<g.end;++i){
                auto& n=*nodes[i];
                stats.ownershipBarriers+=2*n.indices.size();
                n.invoke();
                returnedWaits[i]=n.wait;
            }
            waits=std::span(returnedWaits).subspan(g.first,g.end-g.first);
        }
        tail.timelineWaits=waits;
        STUDIO_VK(device.submit(tail,point));
        stats.gpuWaits+=waits.size();
    }catch(...){
        if(outstanding.end){
            const auto [first,end]=outstanding;
            bool unsafe=false;
            size_t count=0;
            for(auto i=first;i<end;++i){
                unsafe|=nodes[i]->quarantine;
                if(nodes[i]->wait.semaphore)returnedWaits[count++]=nodes[i]->wait;
            }
            // Never wait for an unissued value. Reclaim every released
            // allocation, including siblings not yet authorized. A lost
            // receipt isolates the entire shared release.
            if(!unsafe){
                QueueBatch restore{.source="renderer-reclaim",.command=slice[first].cancel,
                    .version=tail.version,.slot=slot,.timelineWaits=std::span(returnedWaits).first(count)};
                unsafe=device.submit(restore,point)!=VK_SUCCESS;
                if(!unsafe){++stats.recoverySubmissions;stats.gpuWaits+=count;}
            }
            if(unsafe)for(auto i=first;i<end;++i)if(!nodes[i]->quarantine){
                nodes[i]->quarantine=true;++stats.quarantines;
            }
        }
        throw;
    }
}
void SubmitSet::complete(TimelinePoint point)noexcept{
    // A failed sibling may have changed its private history. Restart
    // the whole sample, including siblings not yet authorized.
    for(auto& node:nodes){
        node->complete(bool(point));
        if(!point)for(auto& h:node->history)h.reset=true;
    }
}
bool SubmitSet::available()const noexcept{
    return std::ranges::none_of(nodes,[](auto& n){return n->quarantine;});
}
bool SubmitSet::quiescent()const noexcept{
    return std::ranges::all_of(nodes,[](auto& n){
        const auto& l=*n->lease;
        return !n->quarantine||l.code->api->quiescent(l.handle);
    });
}
void SubmitSet::reset(std::string_view instance,std::string_view view){
    bool found=false;
    for(auto& n:nodes){
        if(!instance.empty()&&instance!=n->step.instance)continue;
        if(!n->lease->code->api->history)continue;
        for(size_t i=0;i<n->views.size();++i){
            auto id=n->views[i].id;
            if(view.empty()||(id&&view==id)){n->history[i].reset=true;found=true;}
        }
    }
    if(!instance.empty()&&!found)throw std::invalid_argument("Unknown external history "+
        std::string(instance)+" / "+std::string(view));
}
bool SubmitSet::timing(uint32_t k,double& ms)const{
    ms=0;
    for(const auto& n:nodes){
        auto& c=commands.at(size_t(k)*nodes.size()+n->ordinal);
        auto& l=*n->lease;
        auto timing=l.code->api->timing;
        uint64_t ticks{},hz{};
        if(!timing||!c.receipt||!timing(l.handle,k,c.receipt,&ticks,&hz)||!hz)return false;
        ms+=double(ticks)*1e3/double(hz);
    }
    return true;
}
} // namespace studio::render::modules
