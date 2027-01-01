#include "Pipeline.hpp"
#include "Command.hpp"
#include "Descriptors.hpp"
#include "Inspection.hpp"
#include "Surface.hpp"
#include "modules/SubmitSet.hpp"
#include "gpu/compute/Draw.hpp"
#include "gpu/TimestampLayout.hpp"
#include <algorithm>
#include <cmath>
#include <array>
#include <bit>
#include <map>

namespace studio::render {
using namespace wire;
using namespace gpu;
uint64_t freshSourceId(){
    static std::atomic_uint64_t next{};
    auto value=next.load(std::memory_order_relaxed);
    do{ensure(value!=UINT64_MAX,"Renderer source identifiers exhausted");}
    while(!next.compare_exchange_weak(value,value+1,std::memory_order_relaxed));
    return value+1;
}
namespace {
using detail::Descriptor;
struct Invocation:detail::DescriptorSet {
    const Pipeline* pipe{};
    const Pass* pass{};
    const RenderStep* step{};
    VkDeviceAddress rayAddress{};
    std::vector<Binding> bindings;
    std::array<VkRenderingAttachmentInfo,8> colors{};
    VkRenderingAttachmentInfo depth{};
    VkResolveModeFlagBits depthMode{};
    BufferView indirect{},indices{},vertex{};
    std::optional<compute::DrawGuard> drawGuard;
    std::optional<compute::Dispatch> dispatchGuard;
    std::optional<compute::DrawCommand> command;
};
struct Hierarchy {
    std::vector<std::unique_ptr<RayScene>> versions;
    std::vector<RayStreams> streams;
    uint64_t period{};
    RayRecords allowed;
    Id current{};
    bool imported{},supplied{};
};
struct RayWork {uint64_t builds{},updates{},reads{};};
enum InputState:uint8_t {Missing,CheckView,Replaced,Unchanged};
struct PreviousInput {
    uint64_t origin{},generation{};
    std::weak_ptr<const void> owner;
    VkBuffer buffer{};
    VkDeviceSize offset{},bytes{};
    uint64_t identity{};
    VkImage image{};
    VkImageView view{};
    VkImageViewType type{};
    uint32_t firstMip{};
    InputState compare(const Input& current)const{
        // Numeric Vulkan handles can be recycled. Descriptor contents may
        // be reused only while the same allocation owner remains alive.
        if(!origin||!generation||origin!=current.producer.origin||generation!=current.producer.generation||
           buffer!=current.view.handle||offset!=current.view.offset||bytes!=current.view.bytes||
           identity!=current.view.identity||owner.owner_before(current.lease)||current.lease.owner_before(owner))
            return Replaced;
        const auto& v=current.sample;
        // A scoped publication may need a different subview. Resolve it
        // through the pool even if the primary view did not change.
        if(v.image&&(v.scope||image!=v.image||view!=v.view||type!=v.type||firstMip!=v.firstMip))
            return CheckView;
        return Unchanged;
    }
};
struct Slot {
    VkCommandPool pool{};
    VkCommandBuffer cmd{};
    std::vector<Invocation> calls;
    std::vector<ReadTicket> tickets;
    std::vector<Input> outputs;
    std::vector<PreviousInput> previous;
    TimelinePoint last{};
    VkImage borrowed{};
    uint64_t version{};
    bool timed{},readBack{},resolved{};
};
VkImageViewType attachmentType(const RenderSlice& s){
    return s.count==1?VK_IMAGE_VIEW_TYPE_2D:VK_IMAGE_VIEW_TYPE_2D_ARRAY;
}
uint32_t checkedSlots(uint32_t n){
    ensure(n&&n<=64,"Invalid renderer slot count");
    return n;
}
}
struct Executor::State:DeferredOwner<State> {
    Device& device;
    std::shared_ptr<const Plan::Data> plan;
    detail::SurfacePlan surface;
    std::span<const Pass> work;
    Graph graph;
    Resources pool;
    const DebugLabels* labels{};
    std::vector<PassRange> ranges;
    std::vector<Resources::Index> resources;
    std::vector<Id> ids;
    std::vector<Hierarchy> hierarchies;
    std::vector<std::shared_ptr<const Pipeline>> pipelines;
    std::vector<Slot> slots;
    std::vector<Resources::Index> checkedArgs;
    std::unique_ptr<modules::PassSet> extensions;
    std::optional<compute::DrawValidator> drawValidator;
    std::optional<compute::IndirectValidator> dispatchValidator;
    VkDescriptorPool descriptorPool{};
    std::vector<VkWriteDescriptorSet> writes,late;
    uint64_t reservedDescriptors{};
    VkQueryPool queries{};
    TimestampLayout timing;
    std::vector<uint64_t> tickStorage,stepTicks;
    uint32_t marks(uint32_t slot)const{
        return uint32_t(slots.size()*2+slot*stepTicks.size());
    }
    void markStep(uint32_t index){
        graph.cut("renderer step",[this,index](VkCommandBuffer cmd){
            timing.stamp(cmd,queries,index,VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);
        });
    }
    std::vector<std::shared_ptr<const Sampler>> samplers;
    Costs stats{};
    struct {uint32_t draws{},dispatches{},traces{},copies{};} perSubmission;
    uint64_t origin=freshSourceId();
    std::vector<InputState> supplied;
    std::vector<uint32_t> inputPosition;
    TimelinePoint last{};
    modules::SubmitSet* queues()const noexcept{return extensions?extensions->submitted():nullptr;}
    static VkResult confirmed(FailedSubmissions::Entry* entry)noexcept{
        auto* q=static_cast<State*>(entry)->queues();
        return !q||q->quiescent()?VK_SUCCESS:VK_TIMEOUT;
    }
    State(Device& d,std::shared_ptr<const Plan::Data> p,uint32_t count):
        DeferredOwner<State>(d.dev,p->submitCount?confirmed:nullptr),device(d),plan(std::move(p)),graph(d.graphQueue()),
        pool(d,checkedSlots(count)),slots(count){}
    ~State(){
        for(auto& slot:slots)if(slot.pool)vkDestroyCommandPool(device.dev,slot.pool,nullptr);
        if(queries)vkDestroyQueryPool(device.dev,queries,nullptr);
        if(descriptorPool)vkDestroyDescriptorPool(device.dev,descriptorPool,nullptr);
        if(reservedDescriptors)device.updateAfterBindDescriptors.fetch_sub(reservedDescriptors,std::memory_order_relaxed);
    }
    void build(PipelineCache& cache,std::optional<Surface> target={},const State* prior=nullptr){
        if(target)surface.compile(device,*plan,*target);
        work=target?surface.work:plan->work;
        auto& ir=plan->ir;
        auto q=device.graphQueue();
        ensure(!plan->mesh.mesh||(device.meshSupport&&device.meshSupport->enabled.permits(plan->mesh)),
            "Renderer requires unavailable mesh features");
        ensure(device.images.permits(plan->images),"Renderer requires unavailable image features");
        ensure(!plan->arithmetic.float16||device.arithmetic.float16,"Renderer requires Vulkan shaderFloat16");
        ensure(!plan->arithmetic.int16||device.arithmetic.int16,"Renderer requires Vulkan shaderInt16");
        ensure(!plan->sampledImageIndexing||device.sampledImageIndexing,
            "Sampled image table requires enabled Vulkan sampled image indexing");
        ensure(!plan->rays.query||q.rayQuery,"Renderer requires inline ray queries");
        ensure(!plan->rays.trace||q.rayTracingPipeline,"Renderer requires ray tracing pipelines");
        ensure(!plan->rays.indirect||device.raySupport->indirect,"Renderer requires indirect ray tracing");
        if(plan->extensionCount)
            extensions=std::make_unique<modules::PassSet>(device,*plan,uint32_t(slots.size()),
                prior?prior->extensions.get():nullptr);
        if(plan->rays.query||plan->rays.trace)hierarchies.resize(ir.steps.size());
        for(auto i:plan->importedScenes)hierarchies[i].imported=true;
        samplers.resize(plan->samplers.size());
        resources.resize(ir.resources.size());
        ids.resize(resources.size());
        supplied.resize(resources.size());
        if(!plan->external.empty()){
            inputPosition.resize(resources.size());
            for(uint32_t i=0;i<plan->external.size();++i)inputPosition[plan->external[i]]=i;
        }
        const auto options=ir.diagnostics.value_or(RenderDiagnostics{});
        std::vector<std::string> names;
        if(options.labels&&device.debugLabels.setName){
            pool.enableDebugNames();
            // Only one name per backing, even when logical lifetimes don't overlap.
            names.reserve(resources.size());
            for(const auto& r:ir.resources)names.push_back(r.name);
            for(uint32_t i=0;i<resources.size();++i)
                if(auto base=plan->storage[i].reuse;base!=UINT32_MAX)
                    names[base].append(" | ").append(ir.resources[i].name);
        }
        if(options.labels&&device.debugLabels.begin&&device.debugLabels.end)labels=&device.debugLabels;
        if(labels||options.graph){
            ranges.reserve(work.size());
            for(auto& pass:work)ranges.push_back({pass.name(ir).c_str()});
        }
        for(uint32_t i=0;i<resources.size();++i){
            auto& store=plan->storage[i];
            auto& r=ir.resources[i];
            if(!store.needed||r.external||i==surface.resource||store.reuse!=UINT32_MAX)continue;
            const auto owner=r.initial&&!store.mutableData&&r.mips==1?Owner::Static:Owner::Slot;
            const auto& name=names.empty()?r.name:names[i];
            resources[i]=store.format==VK_FORMAT_UNDEFINED?
                pool.buffer(r.width,store.usage,owner,name):
                pool.image({r.width,r.height},store.format,store.usage,r.layers,r.mips,VkSampleCountFlagBits(r.samples),owner,name,imageShape(r));
            if(store.publish)pool.allowPublication(resources[i]);
        }
        if(queues())queues()->mount(pool,resources);
        // The pool returns one graph Id per bound slot. The ordinary Sync2
        // planner then sees inter-lifetime WAR/WAW and layout transitions.
        // A backing may have been declared later than its second user.
        for(uint32_t i=0;i<resources.size();++i)
            if(auto from=plan->storage[i].reuse;from!=UINT32_MAX)resources[i]=resources[from];
        std::map<VkDescriptorType,uint32_t> counts;
        uint32_t sets=0;
        size_t lateCount=0;
        const auto count=uint32_t(slots.size());
        checkedArgs.resize(work.size());
        for(auto& pass:work){
            const auto& step=ir.steps[pass.index].value;
            const auto* draw=std::get_if<RenderDraw>(&step);
            const auto* dispatch=std::get_if<RenderDispatch>(&step);
            const auto* trace=std::get_if<RenderTrace>(&step);
            if(draw)++perSubmission.draws;
            else if(dispatch)++perSubmission.dispatches;
            else if(trace){
                ++perSubmission.traces;
                for(const auto& a:pass.arguments)if(a.acceleration!=UINT32_MAX){
                    auto& allowed=hierarchies[a.acceleration].allowed;
                    allowed.triangles&=pass.traceRecords.triangles;
                    allowed.bounds&=pass.traceRecords.bounds;
                }
            }
            else if(std::holds_alternative<RenderCopy>(step))++perSubmission.copies;
            if(auto* build=std::get_if<RenderBuild>(&step)){
                const auto n=build->mode==RenderBuildMode::Fixed?1:count;
                const auto geometry=build->mode==RenderBuildMode::Update?RayGeometry::Deforming:RayGeometry::Fixed;
                auto& h=hierarchies[pass.index];
                auto& versions=h.versions;
                std::vector<RayMesh> meshes;
                std::vector<uint32_t> indices;
                for(auto& mesh:build->meshes)meshes.push_back({mesh.count,mesh.stride,
                        mesh.indices?mesh.indices->count/4:0,mesh.opaque,mesh.kind==RenderGeometry::Aabbs});
                for(auto& placement:build->instances)indices.push_back(placement.mesh);
                h.streams.resize(meshes.size());
                RayBudget budget;
                if(const auto& limits=build->budget){
                    if(limits->updates)h.period=uint64_t(*limits->updates)+1;
                    if(limits->storageBytes)budget.storage=*limits->storageBytes;
                    if(limits->scratchBytes)budget.scratch=*limits->scratchBytes;
                }
                for(uint32_t i=0;i<n;++i){
                    versions.emplace_back(std::make_unique<RayScene>(device,pool,meshes,pass.instances,indices,
                                                                     geometry,budget));
                    stats.hierarchyBytes+=versions.back()->storageBytes();
                    stats.hierarchyScratchBytes+=versions.back()->scratchBytes();
                }
            }
            if((draw&&draw->indirect)||(dispatch&&dispatch->indirect)||(trace&&trace->indirect)){
                const bool vertex=draw&&!draw->mesh;
                if(vertex&&!drawValidator)drawValidator.emplace(device.dev,device.props.limits,device.drawFeatures);
                if(!vertex&&!dispatchValidator)dispatchValidator.emplace(device.dev,device.props.limits);
                const auto indirect=trace?Use::TraceIndirect:Use::Indirect;
                const auto count=vertex?draw->drawCount.value_or(1):1u;
                ensure(count<=device.props.limits.maxDrawIndirectCount&&
                    (count==1||device.drawFeatures.multiDrawIndirect)&&24ull*count<=device.props.limits.maxStorageBufferRange,
                    "Indirect batch exceeds device limits");
                checkedArgs[pipelines.size()]=pool.buffer(vertex?24ull*count:16,bufferUsage(indirect)|bufferUsage(Use::StorageWrite),
                                                         Owner::Transient,"Checked arguments");
            }
            if(!draw&&!dispatch&&!trace){
                pipelines.emplace_back();
                continue;
            }
            auto& pipe=pipelines.emplace_back(Pipeline::acquire(cache,*plan,pass,stats));
            if(writes.size()<pass.arguments.size())writes.resize(pass.arguments.size());
            if(pipe->descriptors)sets+=count;
            for(auto& a:pass.arguments){
                if(a.element)continue;
                auto& n=counts[a.type];
                ensure(a.allocationCount<=(UINT32_MAX-n)/count,"Descriptor pool count overflow");
                n+=a.allocationCount*count;
                if(a.flags&VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT)lateCount+=a.activeCount;
                if(a.type!=VK_DESCRIPTOR_TYPE_SAMPLER)continue;
                auto& handle=samplers[a.sampler];
                if(handle)continue;
                handle=Sampler::acquire(cache,plan->samplers[a.sampler],stats);
            }
        }
        if(sets){
            std::vector<VkDescriptorPoolSize> sizes;
            for(auto [type,n]:counts){
                sizes.push_back({type,n});
                stats.descriptorsAllocated+=n;
            }
            VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            if(lateCount){
                late.reserve(lateCount);
                ci.flags=VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
                // The device limit includes ordinary bindings in this pool,
                // plus any live executors (including retiring generations).
                auto& total=device.updateAfterBindDescriptors;
                auto used=total.load(std::memory_order_relaxed);
                const auto limit=device.indexingLimits.maxUpdateAfterBindDescriptorsInAllPools;
                do{
                    ensure(used<=limit&&stats.descriptorsAllocated<=limit-used,"Update-after-bind pool limit");
                }while(!total.compare_exchange_weak(used,used+stats.descriptorsAllocated,std::memory_order_relaxed));
                reservedDescriptors=stats.descriptorsAllocated;
            }
            ci.maxSets=sets;ci.poolSizeCount=uint32_t(sizes.size());ci.pPoolSizes=sizes.data();
            STUDIO_VK(vkCreateDescriptorPool(device.dev,&ci,nullptr,&descriptorPool));
        }
        VkResolveModeFlags depthModes{};
        if(std::ranges::any_of(work,[&](auto& pass){
            auto draw=std::get_if<RenderDraw>(&ir.steps[pass.index].value);
            return draw&&draw->depth&&draw->depth->resolve;
        })){
            VkPhysicalDeviceDepthStencilResolveProperties caps{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES};
            VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&caps};
            vkGetPhysicalDeviceProperties2(device.gpu,&props);
            depthModes=caps.supportedDepthResolveModes;
        }
        for(auto& slot:slots){
            VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            ci.queueFamilyIndex=device.family;
            STUDIO_VK(vkCreateCommandPool(device.dev,&ci,nullptr,&slot.pool));
            VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            ai.commandPool=slot.pool;ai.commandBufferCount=1;
            STUDIO_VK(vkAllocateCommandBuffers(device.dev,&ai,&slot.cmd));
            if(queues())queues()->allocate(uint32_t(&slot-slots.data()),slot.pool,slot.cmd);
            slot.tickets.resize(ir.outputs.size());
            slot.outputs.resize(ir.outputs.size());
            slot.previous.resize(plan->external.size());
            slot.calls.resize(pipelines.size());
            for(size_t i=0;i<pipelines.size();++i){
                auto& call=slot.calls[i];
                auto& pipe=pipelines[i];
                call.step=&ir.steps[work[i].index];
                call.pass=&work[i];
                call.pipe=pipe.get();
                auto size=work[i].arguments.size();
                call.written.resize(size);call.bindings.reserve(size+21);
                auto* draw=std::get_if<RenderDraw>(&ir.steps[work[i].index].value);
                if(draw&&draw->depth&&draw->depth->resolveMode){
                    switch(*draw->depth->resolveMode){
                    case RenderDepthResolve::Min:call.depthMode=VK_RESOLVE_MODE_MIN_BIT;break;
                    case RenderDepthResolve::Max:call.depthMode=VK_RESOLVE_MODE_MAX_BIT;break;
                    case RenderDepthResolve::First:call.depthMode=VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;break;
                    case RenderDepthResolve::MinOrFirst:
                        call.depthMode=(depthModes&VK_RESOLVE_MODE_MIN_BIT)?VK_RESOLVE_MODE_MIN_BIT:VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
                        break;
                    }
                    ensure(depthModes&call.depthMode,"Requested depth resolve mode is unavailable");
                }
                if(std::ranges::any_of(work[i].arguments,[](auto& a){return a.acceleration!=UINT32_MAX;}))
                    call.accelerations.resize(size);
                if(pipe&&pipe->descriptors)call.allocate(device.dev,descriptorPool,pipe->descriptors,work[i].variableCount);
            }
        }
        if(options.timing&&device.timestampBits)enableTiming(true);
    }
    void enableTiming(bool steps);
    Binding bind(const RenderSlice& s,Use use)const{
        auto format=plan->storage[s.index].format;
        if(!format)return {ids[s.index],use,s.first,s.count};
        VkImageAspectFlags aspect=format==VK_FORMAT_D32_SFLOAT?VK_IMAGE_ASPECT_DEPTH_BIT:VK_IMAGE_ASPECT_COLOR_BIT;
        const auto& r=plan->ir.resources[s.index];
        const uint32_t levels=r.streamMips.value_or(false)?VK_REMAINING_MIP_LEVELS:imageLevels(r,s);
        // A whole-view binding already follows the imported mip window.
        // Keep partial views explicit, including individual stereo layers.
        if(!s.mip&&!s.first&&s.count==r.layers&&(levels==r.mips||levels==VK_REMAINING_MIP_LEVELS))
            return {ids[s.index],use};
        return {ids[s.index],use,0,VK_WHOLE_SIZE,{aspect,s.mip,levels,s.first,s.count}};
    }
    ImageRegion region(const RenderSlice& s)const{return {ids[s.index],s.mip,s.first,s.count};}
    void resolve(Invocation& call,const Pass& p,bool resolved){
        uint32_t n=0;
        auto stage=[&](size_t i){
            auto& a=p.arguments[i];
            Descriptor next;
            if(a.type==VK_DESCRIPTOR_TYPE_SAMPLER)next.image.sampler=samplers[a.sampler]->handle;
            else{
                const auto b=a.acceleration==UINT32_MAX?bind(a.slice,a.use):
                    Binding{hierarchies[a.acceleration].current,a.use};
                if(!resolved&&a.graphBinding)call.bindings.push_back(b);
                if(a.acceleration!=UINT32_MAX)next.hierarchy=pool.query(b);
                else if(plan->storage[a.slice.index].format){
                    next.image.imageView=pool.view(b,a.imageType);
                    next.image.imageLayout=a.use==Use::Sample?VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:VK_IMAGE_LAYOUT_GENERAL;
                }else{
                    auto v=graph.resolve(b);
                    const auto& limits=device.props.limits;
                    const auto align=a.use==Use::Uniform?limits.minUniformBufferOffsetAlignment:limits.minStorageBufferOffsetAlignment;
                    ensure(!(v.offset%align),"External descriptor alignment");
                    next.buffer={v.handle,v.offset,v.bytes};
                }
            }
            const bool replaced=next.hierarchy?hierarchies[a.acceleration].imported:
                a.type!=VK_DESCRIPTOR_TYPE_SAMPLER&&supplied[a.slice.index]==Replaced;
            if(call.stage(writes[n],i,a,next,replaced)){
                if(a.flags&VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT)late.push_back(writes[n]);
                else ++n;
            }
        };
        if(!resolved){
            call.bindings.clear();
            for(size_t i=0;i<p.arguments.size();++i)stage(i);
        }else{
            // Descriptors precede attachments, indirect inputs and shader
            // tables. Drop the latter and append them afresh in jobs().
            call.bindings.resize(p.roots.size());
            for(size_t i=0;i<p.roots.size();++i){
                const auto [resource,acceleration]=p.roots[i];
                call.bindings[i].resource=acceleration==UINT32_MAX?ids[resource]:hierarchies[acceleration].current;
            }
            for(auto [argument,port]:p.dynamic)
                if(port==UINT32_MAX||supplied[port]!=Unchanged)stage(argument);
        }
        if(n){
            vkUpdateDescriptorSets(device.dev,n,writes.data(),0,nullptr);
            stats.descriptorWrites+=n;
        }
    }
    void raster(Invocation& call,const RenderDraw& draw,Image* target){
        auto attach=[&](const RenderSlice& slice,Use use,RenderLoad load,bool store){
            auto b=bind(slice,use);call.bindings.push_back(b);
            auto view=slice.index==surface.resource?(slice.count==1?target->slice(slice.first):target->view):
                pool.view(b,attachmentType(slice));
            return Rendering::attachment(view,use==Use::Depth,load,store);
        };
        auto resolveTo=[&](VkRenderingAttachmentInfo& info,const RenderSlice& slice,Use use,VkResolveModeFlagBits mode){
            auto output=attach(slice,use,RenderLoad::Discard,true);
            Rendering::resolve(info,output.imageView,mode);
        };
        for(size_t i=0;i<draw.colors.size();++i){
            auto& c=draw.colors[i];
            auto& a=call.colors[i];a=attach(c.view,Use::Color,c.load,c.store);
            const bool integer=plan->storage[c.view.index].format==VK_FORMAT_R32_UINT;
            if(c.resolve)resolveTo(a,*c.resolve,Use::Color,integer?VK_RESOLVE_MODE_SAMPLE_ZERO_BIT:VK_RESOLVE_MODE_AVERAGE_BIT);
            if(integer){
                const auto v=c.clear[0];
                ensure(v>=0&&double(v)<=UINT32_MAX&&float(uint32_t(v))==v,"Invalid uint clear");
                a.clearValue.color.uint32[0]=uint32_t(v);
            }else std::copy(c.clear.begin(),c.clear.end(),a.clearValue.color.float32);
        }
        if(draw.depth){
            call.depth=attach(draw.depth->view,Use::Depth,draw.depth->load,draw.depth->store);
            call.depth.clearValue.depthStencil.depth=draw.depth->clear;
            if(draw.depth->resolve)resolveTo(call.depth,*draw.depth->resolve,Use::Depth,call.depthMode);
        }
        if(draw.stream){
            auto b=bind(draw.stream->view,Use::Vertex);
            call.bindings.push_back(b);call.vertex=graph.resolve(b);
        }
        if(draw.indices&&!draw.indirect){
            auto b=bind(*draw.indices,Use::Index);
            call.bindings.push_back(b);call.indices=graph.resolve(b);
        }
    }
    static void record(VkCommandBuffer cmd,const Invocation& call){
        auto& p=*call.pass;
        const auto& step=*call.step;
        const auto& pipeline=*call.pipe;
        pipeline.start(cmd,call.set,p);
        if(const auto* rays=std::get_if<RenderTrace>(&step.value)){
            pipeline.trace->trace(cmd,rays->extent,call.rayAddress);
            return;
        }
        if(const auto* k=std::get_if<RenderDispatch>(&step.value)){
            if(k->indirect)Dispatch::indirect(cmd,call.indirect.handle,call.indirect.offset);
            else Dispatch{k->groups}.record(cmd);
            return;
        }
        const auto& d=std::get<RenderDraw>(step.value);
        std::optional<VkRect2D> area;
        if(d.viewport){
            const auto& v=*d.viewport;
            area=VkRect2D{{int32_t(v.x),int32_t(v.y)},{v.width,v.height}};
        }
        Rendering{p.extent,d.mask,std::span(call.colors).first(d.colors.size()),d.depth?&call.depth:nullptr}.begin(cmd,area);
        if(d.stream)Draw::vertices(cmd,call.vertex.handle,call.vertex.offset);
        if(d.mesh){
            const auto& mesh=*pipeline.device.meshSupport;
            const auto& g=d.mesh->groups;
            if(d.indirect)mesh.indirect(cmd,call.indirect.handle,call.indirect.offset,1,sizeof(VkDrawMeshTasksIndirectCommandEXT));
            else mesh.draw(cmd,g[0],g[1],g[2]);
        }else if(d.indirect)call.command->record(cmd);
        else{
            if(d.indices)Draw::indices(cmd,call.indices.handle,call.indices.offset);
            Draw{d.vertices,d.instances,d.firstVertex,d.firstInstance,d.vertexOffset}.record(cmd,d.indices.has_value());
        }
        Rendering::end(cmd);
    }
    void jobs(Slot& slot,RayWork& rays,Image* target,const Sample* sample){
        const uint32_t firstMark=stepTicks.empty()?0:marks(pool.activeSlot(graph));
        auto add=[&](size_t i){
            auto& p=work[i];
            auto& step=plan->ir.steps[p.index];
            if(p.extension){
                extensions->add(p.index,graph,pool,ids,pool.activeSlot(graph),
                    sample?*sample:Sample{origin,1,stats.submissions+1});
                return;
            }
            if(auto* build=std::get_if<RenderBuild>(&step.value)){
                auto& h=hierarchies[p.index];
                const bool fixed=build->mode==RenderBuildMode::Fixed;
                auto& scene=*h.versions[fixed?0:pool.activeSlot(graph)];
                const auto version=scene.publication().version;
                if(fixed&&version){
                    h.current=scene.read(graph,pool);
                    ++rays.reads;
                }else{
                    for(size_t j=0;j<h.streams.size();++j){
                        const auto& mesh=build->meshes[j];
                        h.streams[j].positions=bind(mesh.stream,Use::BuildInput);
                        if(mesh.indices)h.streams[j].indices=bind(*mesh.indices,Use::BuildInput);
                    }
                    if(build->mode==RenderBuildMode::Update&&version&&(!h.period||version%h.period)){
                        h.current=scene.update(graph,h.streams);
                        ++rays.updates;
                    }else{
                        h.current=scene.build(graph,h.streams);
                        ++rays.builds;
                    }
                }
                return;
            }
            if(auto* copy=std::get_if<RenderCopy>(&step.value)){
                auto& s=copy->source;auto& t=copy->target;
                if(!plan->storage[s.index].format)pool.copy(ids[s.index],ids[t.index],s.count,s.first,t.first);
                else if(plan->ir.resources[s.index].samples!=plan->ir.resources[t.index].samples)
                    pool.resolveImage(region(s),region(t));
                else pool.copyImage(region(s),region(t));
                return;
            }
            auto& call=slot.calls[i];
            resolve(call,p,slot.resolved);
            auto* draw=std::get_if<RenderDraw>(&step.value);
            auto* dispatch=std::get_if<RenderDispatch>(&step.value);
            auto* trace=std::get_if<RenderTrace>(&step.value);
            if(draw)raster(call,*draw,target);
            if(trace)call.bindings.push_back(call.pipe->trace->table(graph,pool));
            auto& indirect=draw?draw->indirect:trace?trace->indirect:dispatch->indirect;
            if(indirect){
                const auto source=bind(*indirect,trace?Use::TraceIndirect:Use::Indirect);
                const Binding target{pool.bind(checkedArgs[i]),Use::StorageWrite};
                // A slot owns the descriptors until its last submission retires.
                // A new content version still uses the same descriptors when
                // the allocation and exact range match. Always add the guard
                // to this frame's graph, including both indexed checks.
                const bool replaced=supplied[indirect->index]==Replaced;
                if(draw&&!draw->mesh){
                    std::optional<Binding> indices;
                    if(draw->indices)indices=bind(*draw->indices,Use::Index);
                    if(!call.drawGuard||replaced||(draw->indices&&supplied[draw->indices->index]==Replaced)){
                        call.drawGuard.emplace(*drawValidator,graph,source,target,
                            compute::DrawLimits{draw->vertices,draw->instances},indices,
                            compute::DrawBatch{draw->drawCount.value_or(1),indices?20u:16u});
                        ++stats.guardBuilds;
                    }
                    std::array fresh{source,target,indices.value_or(Binding{})};
                    call.command=call.drawGuard->add(graph,std::span(fresh).first(indices?3:2));
                    call.command->reads([&](Binding b){call.bindings.push_back(b);});
                    stats.guardDispatches+=indices?2:1;
                }else{
                    if(!call.dispatchGuard||replaced){
                        auto limit=trace?trace->extent:draw?draw->mesh->groups:dispatch->groups;
                        call.dispatchGuard=compute::Dispatch::validation(graph,*dispatchValidator,source,target,limit,
                            nullptr,call.pipe->trace.get(),draw?device.meshSupport.get():nullptr,draw&&draw->mesh->task);
                        ++stats.guardBuilds;
                    }
                    auto read=source;read.use=Use::StorageRead;
                    const std::array fields{read,target};
                    call.dispatchGuard->add(graph,trace?"Validate indirect trace":
                        draw?"Validate indirect mesh":"Validate indirect dispatch",fields);
                    static_assert(sizeof(VkTraceRaysIndirectCommandKHR)==sizeof(VkDispatchIndirectCommand));
                    Binding b{target.resource,source.use,0,sizeof(VkDispatchIndirectCommand)};
                    call.bindings.push_back(b);
                    if(trace)call.rayAddress=call.pipe->trace->address(graph,b);
                    else call.indirect=graph.resolve(b);
                    ++stats.guardDispatches;
                }
            }
            graph.task((draw?draw->name:trace?trace->name:dispatch->name).c_str(),
                draw?(draw->mesh?Kind::Mesh:Kind::Graphics):trace?Kind::Trace:Kind::Compute,call.bindings,
                [&call](VkCommandBuffer cmd){record(cmd,call);});
        };
        if(ranges.empty()){
            for(size_t i=0;i<work.size();++i){
                if(firstMark)markStep(firstMark+uint32_t(i));
                add(i);
            }
        }else for(size_t i=0;i<work.size();++i){
            if(firstMark)markStep(firstMark+uint32_t(i));
            auto& range=ranges[i];
            range.first=graph.tasks().size();
            add(i);
            range.count=graph.tasks().size()-range.first;
        }
        // Host readbacks and publication transitions belong to whole-frame
        // timing. Charging them to the last TS pass distorts capture runs.
        if(firstMark)markStep(firstMark+uint32_t(work.size()));
        if(slot.readBack)for(size_t i=0;i<slot.tickets.size();++i){
            auto& out=plan->ir.outputs[i];auto& s=out.view;
            if(!out.readback)continue;
            slot.tickets[i]=plan->storage[s.index].format?pool.readImage(region(s)):pool.readback(ids[s.index],s.count,s.first);
        }
        // Finish all optional copies before transitioning a published image.
        // Both graphics and compute consumers then sample without changing
        // the producer's layout or requiring a temporary copy.
        for(size_t i=0;i<slot.outputs.size();++i){
            auto& out=plan->ir.outputs[i];auto& s=out.view;
            if(out.readback||s.index==surface.resource)continue;
            auto& port=slot.outputs[i];
            const auto& r=plan->ir.resources[s.index];
            const auto format=plan->storage[s.index].format;
            port.semantic=r.semantic;
            auto b=bind(s,format?Use::Sample:Use::StorageRead);
            if(format){
                const auto shape=outputShape(r,s);
                const auto type=shape.cube&&s.count==6?VK_IMAGE_VIEW_TYPE_CUBE:
                    shape.cube&&device.images.cubeArray?VK_IMAGE_VIEW_TYPE_CUBE_ARRAY:shape.baseType(s.count);
                port.sample=pool.sampleView(resources[s.index],b,type);
            }else port.view=graph.resolve(b);
            graph.task(out.name.c_str(),Kind::Publish,{b},[](VkCommandBuffer){});
        }
    }
    bool inputReady(const Input& in)const{
        bool ready=true;
        const auto id=in.port;
        const auto& r=plan->ir.resources.at(id);
        const auto& store=plan->storage[id];
        auto& from=in.producer;
        ensure(r.external&&store.needed&&in.lease&&in.lease.use_count()&&from.version&&
            from.origin&&from.generation&&r.semantic==in.semantic,"Invalid port, lease, version or semantic");
        auto queue=graph.queue();
        if(store.format){
            ensure(compatibleSample(in,r,store.format)&&
                !from.external&&queue.sameQueue(from.queue)&&from.ready&&
                from.ready.timeline==device.submittedPoint().timeline&&from.ready.value<=device.latest(),
                "Invalid local sample view");
        }else{
            ensure(!in.sample.image&&!in.indexLease&&in.view.handle&&in.view.bytes==r.width&&
                (in.view.usage&store.usage)==store.usage,"Wrong renderer buffer range or usage");
            ensure(from.external?from.external->accepts(queue,in.view,from.ready):
                queue.acceptsProducer(from.queue,from.ready,from.writes,in.view.concurrent),
                "Unadmitted renderer producer");
        }
        if(from.ready&&(in.select==Select::Completed||from.external)){
            uint64_t reached{};
            auto status=from.ready.query(device.dev,&reached);
            if(status==VK_NOT_READY)ready=false;
            else checkResult(status,"Renderer publication query");
            if(from.external&&reached!=from.ready.value)ready=false;
        }
        return ready;
    }
    bool inputReady(const AccelerationInput& in)const{
        bool ready=true;
        auto& h=hierarchies.at(in.port);
        const auto p=in.view.publication();
        ensure(in.view.compatible(h.allowed),"Published ray records incompatible with trace groups");
        ensure(h.imported&&p.version&&device.owns(p.queue)&&p.ready&&device.issued(p.ready),
               "Invalid acceleration port, queue or version");
        if(in.select==Select::Completed){
            uint64_t reached{};
            const auto status=p.ready.query(device.dev,&reached);
            if(status==VK_NOT_READY)ready=false;
            else checkResult(status,"Renderer acceleration query");
        }
        return ready;
    }
    bool admit(std::span<const Input> inputs,std::span<const AccelerationInput> acceleration){
        ensure(inputs.size()==plan->external.size(),"Missing or surplus external input");
        for(auto id:plan->external)supplied[id]=Missing;
        bool ready=true;
        ensure(acceleration.size()==plan->importedScenes.size(),"Missing or surplus acceleration input");
        for(auto id:plan->importedScenes)hierarchies[id].supplied=false;
        for(const auto& in:acceleration){
            auto& h=hierarchies.at(in.port);
            ensure(!h.supplied,"Duplicate acceleration input");
            ready&=inputReady(in);
            h.supplied=true;
        }
        for(const auto& in:inputs){
            ensure(!supplied.at(in.port),"Duplicate renderer input");
            ready&=inputReady(in);
            supplied[in.port]=CheckView;
        }
        return ready;
    }
    std::optional<Receipt> run(uint32_t index,std::span<const Input> inputs,
                               std::span<const AccelerationInput> acceleration,const Destination* dst=nullptr,
                               HostCopies copies=HostCopies::Requested,const Sample* sample=nullptr){
        auto& slot=slots.at(index);
        ensure((surface.resource!=UINT32_MAX)==bool(dst),"Executor surface binding mismatch");
        if(dst){
            surface.validate(device,*dst,inputs);
            if(!dst->synchronizedReuse)for(uint32_t i=0;i<slots.size();++i){
                auto& prior=slots[i];
                if(prior.borrowed==dst->image->handle&&prior.last&&!pool.retire(i))return {};
            }
        }
        if(!admit(inputs,acceleration)||pool.pinned(index)||(slot.last&&!pool.retire(index))||
           (extensions&&!extensions->ready(index,slot.last)))return {};
        if(extensions&&sample)
            ensure(sample->origin&&sample->epoch&&sample->sequence&&sample->predictedNs>=0&&
                   std::isfinite(sample->seconds)&&sample->seconds>=0,"Invalid external pass sample");
        const uint64_t start=device.recordStart();
        graph.reset();pool.begin(graph,index);
        slot.last={};
        slot.readBack=copies==HostCopies::Requested;
        try{
            for(auto& in:acceleration)hierarchies[in.port].current=in.view.read(graph,pool);
            for(auto& in:inputs){
                const auto& label=plan->ir.resources[in.port].name;
                auto& prior=slot.previous[inputPosition[in.port]];
                supplied[in.port]=prior.compare(in);
                prior={in.producer.origin,in.producer.generation,in.lease,
                       in.view.handle,in.view.offset,in.view.bytes,in.view.identity,
                       in.sample.image,in.sample.scope?VK_NULL_HANDLE:in.sample.view,in.sample.type,in.sample.firstMip};
                ids[in.port]=in.sample.image?pool.sampled(in.sample,in.producer,in.lease,label,in.indexLease):
                    pool.external(in.view,in.producer,in.lease,label);
            }
            for(uint32_t i=0;i<resources.size();++i){
                const auto& r=plan->ir.resources[i];
                if(!plan->storage[i].needed||r.external)continue;
                if(i==surface.resource){
                    ids[i]=surface.bind(graph,r.name.c_str(),*dst->image);
                    continue;
                }
                auto id=ids[i]=pool.bind(resources[i]);
                if(r.initial&&pool.needsInitialization(resources[i])){
                    auto bytes=std::as_bytes(std::span(*r.initial));
                    if(plan->storage[i].format)pool.uploadImage({id},bytes.first(plan->storage[i].initialBytes));
                    else pool.upload(id,bytes);
                }
            }
            RayWork rays;
            jobs(slot,rays,dst?dst->image:nullptr,sample);
            if(dst)surface.release(graph,ids[surface.resource],dst->release);
            graph.compile();
            STUDIO_VK(vkResetCommandPool(device.dev,slot.pool,0));
            VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            info.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            STUDIO_VK(vkBeginCommandBuffer(slot.cmd,&info));
            auto* crossing=queues();
            auto first=crossing?crossing->begin(index,info):slot.cmd;
            slot.timed=bool(queries);
            if(queries){
                timing.reset(first,queries,index*2,2);
                if(!stepTicks.empty())timing.reset(first,queries,marks(index),uint32_t(stepTicks.size()));
                timing.stamp(first,queries,index*2,VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT);
            }
            graph.record(first,labels,ranges);
            if(queries)timing.stamp(slot.cmd,queries,index*2+1,VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT);
            STUDIO_VK(vkEndCommandBuffer(slot.cmd));
            // These writes occur after vkCmdBindDescriptorSets. The slot is
            // retired, and the new command buffer is not yet submitted.
            if(!late.empty()){
                vkUpdateDescriptorSets(device.dev,uint32_t(late.size()),late.data(),0,nullptr);
                stats.descriptorWrites+=late.size();
                stats.lateDescriptorWrites+=late.size();
                late.clear();
            }
            QueueBatch batch{.source="renderer",.command=slot.cmd,.graph=&graph,.recordStart=start,
                             .version=stats.submissions+1,.slot=index};
            if(dst)surface.signals(batch,*dst);
            TimelinePoint submitted{};
            if(crossing){
                try{crossing->submit(batch,submitted);}
                catch(...){
                    if(graph.partial()){
                        last=slot.last=submitted;
                        pool.abandonPrefix(submitted);
                    }
                    throw;
                }
            }else STUDIO_VK(device.submit(batch,submitted));
            last=slot.last=submitted;
            if(extensions)extensions->complete(submitted);
            slot.borrowed=dst?dst->image->handle:VK_NULL_HANDLE;
            pool.submitted(submitted);
            if(surface.slices)dst->image->layout=surface.layouts.front();
            ++slot.version;
            ++stats.submissions;
            stats.hierarchyBuilds+=rays.builds;
            stats.hierarchyUpdates+=rays.updates;
            stats.hierarchyReads+=rays.reads+acceleration.size();
            slot.resolved=true;
            stats.draws+=perSubmission.draws;
            stats.dispatches+=perSubmission.dispatches;
            stats.traces+=perSubmission.traces;
            stats.copies+=perSubmission.copies;
            return Receipt{submitted,index,slot.version};
        }catch(...){
            if(extensions)extensions->complete({});
            slot.resolved=false;
            late.clear();
            pool.cancel();
            // If descriptor resolution failed before vkUpdateDescriptorSets,
            // no partial cache entry may survive the failed recording.
            for(auto& call:slot.calls){
                std::ranges::fill(call.written,Descriptor{});
                call.drawGuard.reset();call.dispatchGuard.reset();
            }
            throw;
        }
    }
    Slot& checked(Receipt receipt){
        auto& slot=slots.at(receipt.slot);
        ensure(receipt.point&&receipt.point==slot.last&&receipt.generation==slot.version,"Stale renderer receipt");
        return slot;
    }
};
Executor::Executor(Device& device,const Plan& plan,uint32_t count):
    state_(std::make_unique<State>(device,plan.data_,count)){
    PipelineCache cache(device,std::max(1u,plan.workCount()));
    state_->build(cache);
}
Executor::Executor(PipelineCache& cache,const Plan& plan,uint32_t count,std::optional<Surface> target):
    state_(std::make_unique<State>(cache.owner_,plan.data_,count)){state_->build(cache,target);}
Executor::Executor(PipelineCache& cache,const Plan& plan,uint32_t count,std::optional<Surface> target,const Prior& prior):
    state_(std::make_unique<State>(cache.owner_,plan.data_,count)){
    state_->build(cache,target,prior.value?prior.value->state_.get():nullptr);
}
Executor::~Executor(){
    auto& s=*state_;
    if(!s.last)return;
    auto* q=s.queues();
    auto result=q?s.device.wait(s.last,2'000'000'000ull):s.device.finish(s.last);
    if(terminal(result)&&q&&!q->quiescent())result=VK_TIMEOUT;
    if(!terminal(result))retain(s.device.failedSubmissions,state_,result);
}
void Executor::takeIdleCommands(Executor& prior)noexcept{
    auto& next=*state_;
    auto& old=*prior.state_;
    if(&next.device!=&old.device||next.last||next.queues()||old.queues())return;
    // The prior track has completed every receipt. Only command storage
    // moves. Each pool will be reset before its next recording. Readback
    // tickets, descriptor sets, queries and retained inputs never migrate.
    for(size_t i=0;i<std::min(next.slots.size(),old.slots.size());++i){
        auto& donor=old.slots[i];
        if(!donor.last)continue;
        std::swap(donor.pool,next.slots[i].pool);
        std::swap(donor.cmd,next.slots[i].cmd);
        ++next.stats.retainedCommandPools;
    }
}
void Executor::checkDestination(const Destination& dst)const{
    ensure(state_->surface.resource!=UINT32_MAX,"Executor has no surface");
    state_->surface.validate(state_->device,dst,{});
}
bool Executor::inputReady(const Input& in)const{return state_->inputReady(in);}
bool Executor::inputReady(const AccelerationInput& in)const{return state_->inputReady(in);}
std::optional<Receipt> Executor::execute(uint32_t slot,std::span<const Input> inputs,
                                         std::span<const AccelerationInput> acceleration,HostCopies copies,const Sample* sample){
    return state_->run(slot,inputs,acceleration,nullptr,copies,sample);
}
std::optional<Receipt> Executor::drawTo(uint32_t slot,Destination dst,std::span<const Input> inputs,
                                      std::span<const AccelerationInput> acceleration,const Sample* sample){
    return state_->run(slot,inputs,acceleration,&dst,HostCopies::Requested,sample);
}
Input Executor::publish(Receipt r,uint32_t i,uint32_t consumerPort,Select select)const{
    auto& s=*state_;
    auto& slot=s.checked(r);
    const auto& out=s.plan->ir.outputs.at(i);
    ensure(!out.readback&&out.view.index!=s.surface.resource,"Only owned device outputs may be published");
    auto input=slot.outputs[i];
    input.port=consumerPort;
    input.select=select;
    input.lease=s.pool.retainOutput(s.resources[out.view.index],r.slot);
    input.producer={s.graph.queue(),{VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,VK_ACCESS_2_MEMORY_WRITE_BIT},
        r.point.value,s.origin,uint64_t(r.slot)+1,r.point};
    return input;
}
bool Executor::ready(Receipt r){
    state_->checked(r);
    return state_->pool.retire(r.slot);
}
std::optional<std::span<const std::byte>> Executor::read(Receipt r,uint32_t i){
    auto& slot=state_->checked(r);
    ensure(state_->plan->ir.outputs.at(i).readback,"Output has no requested host readback");
    if(!slot.readBack)return {};
    return state_->pool.tryRead(slot.tickets[i]);
}
void Executor::enableTiming(bool steps){state_->enableTiming(steps);}
void Executor::State::enableTiming(bool steps){
    auto& s=*this;
    if(s.queries){
        ensure(!steps||!s.stepTicks.empty(),"Step timing must be selected before recording");
        return;
    }
    ensure(s.device.timestampBits,"Queue has no timestamps");
    for(auto& pass:s.work)
        if(auto* draw=std::get_if<RenderDraw>(&s.plan->ir.steps[pass.index].value))s.timing.includeMask(draw->mask);
    if(steps&&!s.work.empty())s.stepTicks.resize(s.work.size()+1);
    s.tickStorage.resize(s.timing.scratch(std::max(2u,uint32_t(s.stepTicks.size()))));
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType=VK_QUERY_TYPE_TIMESTAMP;info.queryCount=s.timing.queries(s.marks(uint32_t(s.slots.size())));
    STUDIO_VK(vkCreateQueryPool(s.device.dev,&info,nullptr,&s.queries));
}
uint32_t Executor::timedStepCount()const{return state_->stepTicks.empty()?0:uint32_t(state_->work.size());}
bool Executor::stepMilliseconds(Receipt r,std::span<double> values){
    auto& s=*state_;
    ensure(timedStepCount()&&values.size()==timedStepCount(),"Step timestamp count");
    if(!s.checked(r).timed||!s.pool.retire(r.slot))return false;
    STUDIO_VK(s.timing.read(s.device.dev,s.queries,s.marks(r.slot),s.stepTicks,s.tickStorage));
    const auto mask=UINT64_MAX>>(64-s.device.timestampBits);
    const auto scale=s.device.props.limits.timestampPeriod*1.e-6;
    for(size_t i=0;i<values.size();++i)values[i]=double((s.stepTicks[i+1]-s.stepTicks[i])&mask)*scale;
    return true;
}
std::optional<double> Executor::gpuMilliseconds(Receipt r){
    auto& s=*state_;
    if(!s.checked(r).timed||!s.pool.retire(r.slot))return {};
    std::array<uint64_t,2> ticks{};
    STUDIO_VK(s.timing.read(s.device.dev,s.queries,2*r.slot,ticks,s.tickStorage));
    s.device.traceTicks(r.point,ticks[0],ticks[1]);
    const auto mask=UINT64_MAX>>(64-s.device.timestampBits);
    return double((ticks[1]-ticks[0])&mask)*s.device.props.limits.timestampPeriod*1.e-6;
}
std::optional<double> Executor::externalMilliseconds(Receipt r){
    auto& s=*state_;
    double result{};
    if(s.queues()&&s.checked(r).timed&&s.pool.retire(r.slot)&&s.queues()->timing(r.slot,result))return result;
    return {};
}
bool Executor::queueIdle()const{
    auto& s=*state_;
    auto* q=s.queues();
    if(!q||!s.last)return true;
    const auto result=s.device.wait(s.last,0);
    if(result==VK_TIMEOUT)return false;
    STUDIO_VK(result);
    return q->quiescent();
}
void Executor::resetHistories()noexcept{
    if(state_->extensions)state_->extensions->resetAll();
}
void Executor::resetHistory(std::string_view instance,std::string_view view){
    ensure(bool(state_->extensions),"Executor has no external steps");
    state_->extensions->reset(instance,view);
}
std::string Executor::inspection(Receipt r)const{
    auto& s=*state_;
    const auto& diag=s.plan->ir.diagnostics;
    if(!diag||!(diag->labels||diag->graph||diag->resources||diag->timing))return {};
    s.checked(r);
    ensure(r.point==s.graph.completion(),"Inspection requires the latest submitted recording");
    return detail::inspectRecording(*s.plan,s.work,s.ids,s.graph,s.ranges,s.device.debugLabels,
                                    r,timedStepCount(),costs());
}
Costs Executor::costs()const{
    auto result=state_->stats;
    if(state_->extensions)result.extensions=state_->extensions->costs();
    result.resources=state_->pool.stats();result.graph=state_->graph.stats();
    return result;
}
}
