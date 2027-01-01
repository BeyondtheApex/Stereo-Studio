#include "Direct.hpp"
#include "gpu/Device.hpp"
#include "gpu/interop/Ownership.hpp"
#include "renderer/SubmitPass.h"
#include <array>
#include <chrono>
#include <cstring>
#include <vector>

// The same object files also go into pigment.dll and prism.dll.
int32_t prepare(const StudioRenderCreate*,void**,bool,uint32_t);
int32_t record(void*,const StudioRenderRecord*);
void commit(void*,const StudioRenderCommit*);
void destroy(void*);
extern "C" const StudioSubmitPassApi* studioDirectSubmitPass(uint32_t);

namespace fixture {
using namespace gpu;
namespace {
using Index=Resources::Index;
using Clock=std::chrono::steady_clock;
constexpr uint32_t slots=3,ports=4;
constexpr uint32_t config[]={7,0,0};
constexpr uint32_t routes[]={0,1,2,3};
constexpr VkExtent2D size{64,32};
constexpr auto compute=VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
constexpr auto write=VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
constexpr auto readStorage=VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
constexpr auto rgba=VK_FORMAT_R8G8B8A8_UNORM;
constexpr auto storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
constexpr interop::Surface shapes[]{
    {rgba,size,1,0,VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT},
    {{},{},0,4,storage|VK_BUFFER_USAGE_TRANSFER_DST_BIT},
    {rgba,size,1,0,VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT},
    {{},{},0,16,storage|VK_BUFFER_USAGE_TRANSFER_SRC_BIT}
};
constexpr Use uses[]{Use::Sample,Use::StorageRead,Use::StorageWrite,Use::StorageWrite};
constexpr auto mask=15ull;

struct Frame {
    VkCommandPool pool{};
    std::vector<VkCommandBuffer> commands;
    std::vector<ReadTicket> tickets;
    TimelinePoint done{};
    uint64_t version{};
};

struct Eye {
    std::array<Index,ports> indices{};
    StudioRenderPort meta[ports]{};
    StudioRenderView view{};
    char name[2]{};
    void* handle{};
    const StudioSubmitPassApi* api{};
    std::shared_ptr<interop::ExternalMemory> memory;
    interop::Ownership transfer[slots];
    uint64_t generation{};
    ~Eye(){
        memory.reset();
        if(handle){
            if(api)api->destroy(handle);
            else ::destroy(handle);
        }
    }
    void create(Device& d,Resources& pool,PassCosts& stats,uint32_t index,bool queue){
        generation=1+index;
        name[0]=char('A'+index);
        view={sizeof(view),1,name,1,ports,meta};
        const char* labels[]{"source","guide","target","counters"};
        constexpr uint32_t access[]{STUDIO_PASS_SAMPLE,STUDIO_PASS_READ,STUDIO_PASS_WRITE,STUDIO_PASS_WRITE};
        constexpr VkAccessFlags2 modes[]{VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,readStorage,write,write};
        StudioSubmitResource descriptions[ports]{};
        for(uint32_t i=0;i<ports;++i){
            const auto& s=shapes[i];
            auto& port=meta[i];
            port.size=sizeof(port);port.name=labels[i];port.access=access[i];port.queueFamily=d.family;
            port.stages=compute;port.accessMask=modes[i];
            const auto owner=i<2?Owner::Static:Owner::Slot;
            if(s.format){
                indices[i]=pool.image(size,rgba,s.usage,1,1,VK_SAMPLE_COUNT_1_BIT,owner,labels[i]);
                port.format=s.format;port.extent={size.width,size.height,1};port.imageUsage=s.usage;
                port.rect.extent=size;port.samples=VK_SAMPLE_COUNT_1_BIT;port.viewType=VK_IMAGE_VIEW_TYPE_2D;
                port.range={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
                port.layout=i?VK_IMAGE_LAYOUT_GENERAL:VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }else{
                indices[i]=pool.buffer(s.bytes,s.usage,owner,labels[i]);
                port.bufferUsage=s.usage;port.bytes=s.bytes;
            }
            descriptions[i]={sizeof(StudioSubmitResource),i,s.format,s.extent.width,s.extent.height,s.layers,
                             port.imageUsage,port.bufferUsage,port.bytes};
        }
        auto start=Clock::now();
        if(!queue){
            StudioRenderCreate c{sizeof(c),STUDIO_RENDER_PASS_ABI,d.instance,d.gpu,d.dev,d.family,
                slots,vkGetInstanceProcAddr,vkGetDeviceProcAddr,name,name,config,3,&view,1};
            stats.persistentBytes+=512;
            ensure(::prepare(&c,&handle,true,0)==STUDIO_PASS_OK,"Direct record setup");
        }else{
            api=studioDirectSubmitPass(STUDIO_SUBMIT_PASS_ABI);
            ensure(api,"Direct queue ABI");
            memory=std::make_shared<interop::ExternalMemory>(d,shapes);
            const auto& adapter=memory->identity();
            StudioSubmitCreate c{sizeof(c),STUDIO_SUBMIT_PASS_ABI,slots,adapter.mask,{},adapter.device,
                generation,name,name,config,3,descriptions,ports,&view,1,routes,ports};
            std::memcpy(c.luid,adapter.luid.data(),adapter.luid.size());
            std::array<void*,slots*ports> handles{};
            StudioSubmitImports out{sizeof(out)};
            out.resources=handles.data();out.count=uint32_t(handles.size());
            ensure(api->create(&c,&out,&handle)==STUDIO_PASS_OK,"Direct queue setup");
            try{memory->importHandles(handles,out.ready,out.returned);}
            catch(...){api->releaseHandles(handle);throw;}
            api->releaseHandles(handle);
            stats.importedBytes+=out.sharedBytes;
            stats.persistentBytes+=out.privateBytes;
            stats.importedHandles+=handles.size()+2;
            for(uint32_t i=0;i<ports;++i){
                Resources::Mounted mounts[slots];
                for(uint32_t k=0;k<slots;++k){
                    mounts[k]=memory->resource(k,i,memory);
                    transfer[k].add(d.family,mounts[k],meta[i].layout);
                }
                pool.mount(indices[i],mounts);
            }
        }
        stats.createNs+=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count();
        ++stats.created;++stats.instances;
    }
};

VkSemaphoreSubmitInfo semaphore(VkSemaphore handle,uint64_t value){
    VkSemaphoreSubmitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    info.semaphore=handle;info.value=value;info.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    return info;
}
}

struct Direct::State {
    Device& d;
    const wire::RendererIR& description;
    const bool queue;
    const uint32_t count;
    std::vector<Eye> eyes;
    Graph graph;
    Resources pool;
    Frame frames[slots]{};
    std::vector<VkSemaphoreSubmitInfo> signals,waits;
    VkQueryPool queries{};
    std::vector<Binding> bindings;
    Costs totals{};
    uint32_t slot{};
    Sample now{};
    uint64_t serial{};

    State(Device& device,const Plan& plan,bool external,uint32_t n):
        d(device),description(plan.description()),queue(external),count(n),eyes(n),
        graph(d.graphQueue()),pool(d,slots),signals(n),waits(n),bindings(ports*count){
        ensure(count&&description.resources.size()==count*ports,"Direct workload shape");
        for(uint32_t i=0;i<count;++i){
            eyes[i].create(d,pool,totals.extensions,i,queue);
            for(uint32_t p=0;p<ports;++p){
                const auto& port=eyes[i].meta[p];
                auto& b=bindings[i*ports+p];
                b.use=uses[p];
                if(port.format)b.subresources=port.range;
                else b.bytes=port.bytes;
            }
        }
        for(auto& f:frames){
            VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            ci.queueFamilyIndex=d.family;
            STUDIO_VK(vkCreateCommandPool(d.dev,&ci,nullptr,&f.pool));
            VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            info.commandPool=f.pool;info.commandBufferCount=queue?2:1;
            f.commands.resize(info.commandBufferCount);f.tickets.resize(2*count);
            STUDIO_VK(vkAllocateCommandBuffers(d.dev,&info,f.commands.data()));
        }
    }

    ~State(){
        for(auto& f:frames)if(f.done)d.finish(f.done);
        for(auto& f:frames)if(f.pool)vkDestroyCommandPool(d.dev,f.pool,nullptr);
        if(queries)vkDestroyQueryPool(d.dev,queries,nullptr);
    }

    void bind(uint32_t i){
        auto& eye=eyes[i];
        eye.view.reset=serial==1;
        eye.view.sample=serial;
        for(uint32_t p=0;p<ports;++p){
            auto& b=bindings[i*ports+p];
            const auto index=eye.indices[p];
            b.resource=pool.bind(index);
            if(p<2&&pool.needsInitialization(index)){
                auto data=std::as_bytes(std::span(description.resources[i*ports+p].initial.value()));
                if(!p)pool.uploadImage({b.resource},data);
                else pool.upload(b.resource,data);
            }
            if(!queue){
                auto& port=eye.meta[p];
                if(port.format){
                    port.image=graph.resource(b.resource).image.handle;
                    port.view=pool.view(b,VK_IMAGE_VIEW_TYPE_2D);
                }else{
                    auto buffer=graph.resolve(b);
                    port.buffer=buffer.handle;port.offset=buffer.offset;
                }
            }
        }
    }

    void host(VkCommandBuffer cmd,uint32_t i){
        auto& costs=totals.extensions;
        if(serial>1){
            VkMemoryBarrier2 m{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            m.srcStageMask=m.dstStageMask=compute;
            m.srcAccessMask=write;m.dstAccessMask=readStorage|write;
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.memoryBarrierCount=1;dep.pMemoryBarriers=&m;
            vkCmdPipelineBarrier2(cmd,&dep);
            ++costs.historyBarriers;
        }
        for(auto end=count==2?2:i+1;i<end;++i){
            auto& eye=eyes[i];
            StudioRenderCommands result{};
            StudioRenderRecord r{sizeof(r),slot,cmd,now.origin,now.epoch,now.sequence,
                now.seconds,now.predictedNs,&eye.view,1,&result};
            ensure(::record(eye.handle,&r)==STUDIO_PASS_OK,"Direct record");
            costs.dispatches+=result.dispatches;
            costs.internalBarriers+=result.barriers;
            costs.copyBytes+=result.copyBytes;
        }
    }

    void authorize(Eye& e){
        StudioSubmitRequest request{sizeof(request),slot,d.generation,e.generation,serial,serial,mask,
            now.origin,now.epoch,now.sequence,now.seconds,now.predictedNs,&e.view,1};
        StudioSubmitReceipt response{sizeof(response)};
        auto status=e.api->submit(e.handle,&request,&response);
        ensure(status==STUDIO_PASS_OK&&response.state==STUDIO_QUEUED&&response.slot==slot&&
               response.value==serial&&response.generation==e.generation&&
               response.deviceId==d.generation&&response.coverage==mask,"Direct submission");
        auto& costs=totals.extensions;
        costs.dispatches+=response.commands.dispatches;
        costs.internalBarriers+=response.commands.barriers;
        costs.copyBytes+=response.commands.copyBytes;
        ++costs.queueSubmissions;++costs.gpuWaits;
        costs.ownershipBarriers+=2*ports;
    }

    Receipt run(uint32_t k,bool copies,const Sample& sample){
        auto& f=frames[k];
        ensure(!f.done||pool.retire(k),"Direct frame pending");
        const auto start=d.recordStart();
        slot=k;now=sample;++serial;
        graph.reset();pool.begin(graph,k);
        for(uint32_t i=0;i<count;++i)bind(i);
        for(uint32_t i=0;i<count;){
            const auto width=queue||count!=2?1u:2u;
            auto range=std::span(bindings).subspan(i*ports,width*ports);
            graph.task("direct",Kind::Compute,range,[this,i](VkCommandBuffer cmd){
                if(!queue){host(cmd,i);return;}
                const auto& cross=eyes[i].transfer[slot];
                cross.release.record(cmd);
                if(i+1==count){
                    auto next=frames[slot].commands[1];
                    graph.resumeIn(next);
                    for(auto& e:eyes)e.transfer[slot].acquire.record(next);
                }
            });
            i+=width;
        }
        if(copies)for(uint32_t i=0;i<count;++i){
            f.tickets.at(2*i)=pool.readImage({bindings[i*ports+2].resource,0,0,1});
            f.tickets.at(2*i+1)=pool.readback(bindings[i*ports+3].resource,16);
        }
        graph.compile();
        STUDIO_VK(vkResetCommandPool(d.dev,f.pool,0));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        for(auto cmd:f.commands)STUDIO_VK(vkBeginCommandBuffer(cmd,&begin));
        auto first=f.commands.front(),last=f.commands.back();
        if(queries){
            vkCmdResetQueryPool(first,queries,2*k,2);
            vkCmdWriteTimestamp2(first,VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,queries,2*k);
        }
        graph.record(first);
        if(queries)vkCmdWriteTimestamp2(last,VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,queries,2*k+1);
        for(auto cmd:f.commands)STUDIO_VK(vkEndCommandBuffer(cmd));

        QueueBatch batch{.source="direct",.command=last,.graph=&graph,
            .recordStart=start,.version=serial,.slot=k};
        if(queue){
            for(uint32_t i=0;i<count;++i){
                signals[i]=semaphore(eyes[i].memory->ready(),serial);
                waits[i]=semaphore(eyes[i].memory->returned(),serial);
            }
            QueueBatch prefix{.source="direct-release",.command=first,.graph=&graph,
                .recordStart=start,.version=serial,.slot=k,.timelineSignals=signals};
            STUDIO_VK(d.submit(prefix,f.done));
            ++totals.extensions.hostPrefixes;
            for(auto& eye:eyes)authorize(eye);
            batch.timelineWaits=waits;
        }
        STUDIO_VK(d.submit(batch,f.done));
        for(auto& e:eyes){
            if(queue){
                StudioSubmitCommit info{sizeof(info),k,1,d.generation,e.generation,serial};
                e.api->commit(e.handle,&info);
            }else{
                StudioRenderCommit info{sizeof(info),k,1,f.done.timeline,f.done.value};
                ::commit(e.handle,&info);
            }
        }
        pool.submitted(f.done);
        ++totals.submissions;
        totals.extensions.calls+=count;
        totals.extensions.submitted+=count;
        totals.extensions.resets+=serial==1?count:0;
        f.version=serial;
        return {f.done,k,serial};
    }
};

Direct::Direct(Device& d,const Plan& p,bool queue,uint32_t count):s(std::make_unique<State>(d,p,queue,count)){}
Direct::~Direct()=default;
Receipt Direct::run(uint32_t slot,bool copies,const Sample& sample){return s->run(slot,copies,sample);}
bool Direct::ready(Receipt r){return s->frames[r.slot].version==r.generation&&s->pool.retire(r.slot);}
std::span<const std::byte> Direct::read(Receipt r,uint32_t index){return s->pool.read(s->frames[r.slot].tickets.at(index));}
Costs Direct::costs()const{
    auto result=s->totals;
    result.graph=s->graph.stats();result.resources=s->pool.stats();
    return result;
}
void Direct::enableTiming(){
    ensure(s->d.timestampBits,"No device timestamps");
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType=VK_QUERY_TYPE_TIMESTAMP;info.queryCount=slots*2;
    STUDIO_VK(vkCreateQueryPool(s->d.dev,&info,nullptr,&s->queries));
}
double Direct::gpu(Receipt r){
    uint64_t values[2]{};
    STUDIO_VK(vkGetQueryPoolResults(s->d.dev,s->queries,2*r.slot,2,sizeof(values),values,sizeof(uint64_t),
                                     VK_QUERY_RESULT_64_BIT));
    auto delta=(values[1]-values[0])&(UINT64_MAX>>(64-s->d.timestampBits));
    return double(delta)*s->d.props.limits.timestampPeriod*1.e-6;
}
double Direct::queueGpu(Receipt r){
    double ms=0;
    for(auto& e:s->eyes){
        uint64_t ticks{},hz{};
        ensure(e.api->timing(e.handle,r.slot,r.generation,&ticks,&hz)&&hz,"Direct D3D timing");
        ms+=double(ticks)*1e3/double(hz);
    }
    return ms;
}
}
