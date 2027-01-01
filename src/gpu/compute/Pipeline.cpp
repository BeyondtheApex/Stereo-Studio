#include "Pipeline.hpp"
#include "gpu/Dispatch.hpp"
#include "gpu/PipelineState.hpp"
#include "gpu/RaySupport.hpp"
#include "gpu/MeshSupport.hpp"
#include "gpu/graph/Resources.hpp"
#include "gpu/trace/Pipeline.hpp"
#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string>

namespace studio::gpu::compute {
namespace {
constexpr std::uint32_t validatorCode[]{
#include "validateIndirect.inc"
};
constexpr std::array validatorUses{Use::StorageRead,Use::StorageWrite};
constexpr auto storage=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
constexpr auto storageImage=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
constexpr auto sampledImage=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
constexpr auto acceleration=VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
constexpr auto shaderStage=VK_SHADER_STAGE_COMPUTE_BIT;

void require(bool condition,const char* message){
    if(!condition)throw std::invalid_argument(message);
}
uint32_t validate(VkDevice device,const Module& module,const VkPhysicalDeviceLimits& limits){
    require(module.spirv.size()>=5&&module.spirv[0]==0x07230203u,"expected SPIR-V");
    require(!module.entry.empty()&&module.entry.find('\0')==std::string_view::npos,"invalid compute entry");
    require(limits.maxBoundDescriptorSets&&limits.minStorageBufferOffsetAlignment,
            "missing device limits for compute binding");
    require(!module.bindings.empty()&&module.bindings.size()<=UINT32_MAX&&
            module.images.size()<=module.bindings.size(),"invalid compute buffer count or storage image count");
    auto images=module.images.size(),buffers=module.bindings.size()-images;
    const auto queries=uint32_t(std::ranges::count(module.bindings,Use::QueryAS));
    if(queries){
        const auto* q=module.queries;
        require(q&&q->queries&&q->device==device&&queries<=buffers&&
                queries<=q->limits.maxPerStageDescriptorAccelerationStructures&&
                queries<=q->limits.maxDescriptorSetAccelerationStructures,
                "missing device support for acceleration structure descriptors");
        buffers-=queries;
    }
    // Acceleration structures have their own stage and layout budgets.
    require(buffers+images<=limits.maxPerStageResources,"invalid compute resource count");
    require(buffers<=std::min(limits.maxPerStageDescriptorStorageBuffers,limits.maxDescriptorSetStorageBuffers),
            "invalid compute storage buffer count");
    const auto sampled=size_t(std::ranges::count(module.bindings,Use::Sample));
    require(sampled<=images&&sampled<=std::min(limits.maxPerStageDescriptorSampledImages,limits.maxDescriptorSetSampledImages),
            "invalid compute sampled image count");
    require(images-sampled<=std::min(limits.maxPerStageDescriptorStorageImages,limits.maxDescriptorSetStorageImages),
            "too many compute storage images");
    for(auto use:module.bindings)
        require(use==Use::StorageRead||use==Use::StorageWrite||use==Use::StorageUpdate||
                use==Use::Sample||use==Use::QueryAS,"expected a storage buffer, image or inline ray query descriptor");
    require(module.pushBytes%4==0&&module.pushBytes<=limits.maxPushConstantsSize,
            "invalid compute push constant range");
    std::uint32_t threads=1;
    for(size_t i=0;i<3;++i){
        const auto axis=module.workgroup[i];
        require(axis&&axis<=limits.maxComputeWorkGroupSize[i]&&
                threads<=limits.maxComputeWorkGroupInvocations/axis,"invalid compute workgroup");
        threads*=axis;
    }
    return queries;
}
} // namespace

struct Pipeline::State final : PipelineState {
    using PipelineState::PipelineState;
    VkPhysicalDeviceLimits limits{};
    Groups workgroup{};
    std::vector<Use> bindings;
    std::vector<StorageImage> images;
    uint32_t imageCount{},sampledCount{},queryCount{};
    bool image(size_t index)const{return index<images.size()&&images[index].format!=VK_FORMAT_UNDEFINED;}
    VkDescriptorType type(size_t i)const{
        if(bindings[i]==Use::QueryAS)return acceleration;
        return bindings[i]==Use::Sample?sampledImage:image(i)?storageImage:storage;
    }
    std::uint32_t pushBytes{};
    void create(const Module& module,VkPipelineCache cache){
        std::vector<VkDescriptorSetLayoutBinding> fields;
        for(std::uint32_t i=0;i<bindings.size();++i)
            fields.push_back({i,type(i),1,shaderStage,nullptr});
        createLayout(fields,{shaderStage,0,pushBytes});
        const std::string entry(module.entry);
        createCompute(module.spirv,entry.c_str(),cache);
    }
};

Pipeline::Pipeline(VkDevice device,const VkPhysicalDeviceLimits& limits,const Module& module,VkPipelineCache cache){
    require(device!=VK_NULL_HANDLE,"missing compute device");
    const auto queries=validate(device,module,limits);
    auto p=std::make_shared<State>(device);
    p->queryCount=queries;
    p->limits=limits;
    p->workgroup=module.workgroup;
    p->bindings.assign(module.bindings.begin(),module.bindings.end());
    p->pushBytes=module.pushBytes;
    if(!module.images.empty()){
        p->images.resize(module.bindings.size());
        p->imageCount=uint32_t(module.images.size());
        for(const auto& entry:module.images){
            require(entry.binding<p->bindings.size()&&!p->image(entry.binding)&&entry.format!=VK_FORMAT_UNDEFINED&&
                    p->bindings[entry.binding]!=Use::QueryAS&&
                    (entry.type==VK_IMAGE_VIEW_TYPE_2D||entry.type==VK_IMAGE_VIEW_TYPE_2D_ARRAY),
                    "duplicate or invalid storage image binding");
            p->images[entry.binding]=entry;
        }
    }
    for(size_t i=0;i<p->bindings.size();++i)if(p->bindings[i]==Use::Sample){
        require(p->image(i),"sample binding has no image");
        ++p->sampledCount;
    }
    p->create(module,cache);
    state=std::move(p);
}
Groups Pipeline::groupsForElements(std::uint64_t elements)const{
    require(bool(state),"missing compute pipeline");
    const auto [width,height,depth]=state->workgroup;
    require(height==1&&depth==1,"element counts require a one-dimensional workgroup");
    auto groups=elements/width+(elements%width!=0);
    require(groups<=state->limits.maxComputeWorkGroupCount[0],"dispatch exceeds device group count");
    return {std::uint32_t(groups),1,1};
}

IndirectValidator::IndirectValidator(VkDevice device,const VkPhysicalDeviceLimits& limits,VkPipelineCache cache):
    kernel(device,limits,Module{validatorCode,"validateIndirect",{1,1,1},validatorUses,16},cache){}

struct Dispatch::Bound {
    struct Descriptor {
        VkDescriptorBufferInfo buffer{};
        VkAccelerationStructureKHR top{};
        VkDescriptorImageInfo image{};
        VkImage handle{};
        VkImageSubresourceRange range{};
        VkExtent2D extent{};
        uint64_t origin{},generation{},identity{};
        bool same(const Descriptor& other)const{
            if(!handle)return !other.handle&&top==other.top&&buffer.buffer==other.buffer.buffer&&buffer.offset==other.buffer.offset&&
                buffer.range==other.buffer.range&&identity==other.identity&&
                origin==other.origin&&generation==other.generation;
            const auto& a=range;const auto& b=other.range;
            return handle==other.handle&&a.aspectMask==b.aspectMask&&a.baseMipLevel==b.baseMipLevel&&
                a.levelCount==b.levelCount&&a.baseArrayLayer==b.baseArrayLayer&&a.layerCount==b.layerCount&&
                extent.width==other.extent.width&&extent.height==other.extent.height;
        }
    };
    std::shared_ptr<const Pipeline::State> kernel;
    std::vector<Binding> uses;
    std::vector<Descriptor> views,next;
    std::vector<VkWriteDescriptorSet> writes;
    std::unique_ptr<VkWriteDescriptorSetAccelerationStructureKHR[]> queryWrites;
    std::vector<std::uint32_t> push;
    Groups direct{};
    std::shared_ptr<Bound> guard;
    VkDeviceSize firstPrefix{};
    VkDescriptorPool pool{};
    VkDescriptorSet set{};
    Resources* owner{};
    uint32_t slot{};
    uint64_t scheduled{};

    ~Bound(){
        if(pool)vkDestroyDescriptorPool(kernel->vk,pool,nullptr);
    }
    void checkQueue(const Graph& graph)const{
        require(bool(kernel),"missing compute pipeline");
        require(!graph.queue().device||graph.queue().device==kernel->vk,"wrong compute device");
        if(owner)require(owner->activeSlot(graph)==slot,"wrong resource slot for dispatch");
    }

    Descriptor resolve(const Graph& graph,size_t i,const Binding& b,VkDeviceSize prefix)const{
        const auto expected=i<kernel->bindings.size()?kernel->bindings[i]:Use::Indirect;
        require(b.use==expected,"compute binding access mismatch");
        Descriptor result{};
        const auto& r=graph.resource(b.resource);
        if(kernel->image(i)){
            const auto& image=kernel->images[i];
            auto range=graph.imageRange(b);
            require(!prefix&&r.image.format==image.format&&r.image.samples==1&&range.levelCount==1&&
                    range.aspectMask==VK_IMAGE_ASPECT_COLOR_BIT,"storage image format, sample count or mip mismatch");
            require(image.type==VK_IMAGE_VIEW_TYPE_2D_ARRAY||range.layerCount==1,"non-array image needs one layer");
            result.range=range;result.extent=r.image.extent;result.handle=r.image.handle;
            return result;
        }
        auto v=graph.resolve(b);
        if(expected==Use::QueryAS){
            require(owner&&graph.queue().rayQuery&&!prefix,"query requires the owning pool and an enabled device");
            result.top=owner->query(b);
        }else if(expected==Use::Indirect){
            require(v.offset%4==0&&v.bytes==sizeof(VkDispatchIndirectCommand),
                    "expected exactly one aligned indirect command");
        }else{
            const auto& limits=kernel->limits;
            // Only an internal validator can see the alignment prefix. No
            // graph read and no shader load targets those extra bytes.
            require(prefix<=v.offset,"invalid indirect prefix");
            v.offset-=prefix;v.bytes+=prefix;
            require(v.offset%limits.minStorageBufferOffsetAlignment==0,"misaligned storage buffer");
            require(v.bytes&&v.bytes<=limits.maxStorageBufferRange,"invalid storage buffer range");
        }
        result.buffer={v.handle,v.offset,v.bytes};result.identity=v.identity;
        result.origin=r.producer.origin;result.generation=r.producer.generation;
        return result;
    }

    void prepare(const Graph& graph,std::span<const Binding> bindings,std::optional<Binding> command,VkDeviceSize prefix){
        checkQueue(graph);
        require(bindings.size()==kernel->bindings.size(),"compute buffer count or image count mismatch");
        require(bool(guard)==command.has_value(),"indirect work requires validated arguments");
        writes.clear();
        for(uint32_t i=0;i<bindings.size();++i){
            const auto& binding=bindings[i];
            auto& descriptor=next[i];
            descriptor=resolve(graph,i,binding,i?0:prefix);
            if(descriptor.same(views[i])){
                descriptor=views[i];
                continue;
            }
            auto& write=writes.emplace_back(VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET});
            write.dstSet=set;write.dstBinding=i;write.descriptorCount=1;
            if(descriptor.top){
                auto& entry=queryWrites[i];
                entry={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
                entry.accelerationStructureCount=1;entry.pAccelerationStructures=&descriptor.top;
                write.pNext=&entry;write.descriptorType=acceleration;
            }else if(kernel->image(i)){
                const auto type=kernel->images[i].type;
                write.descriptorType=kernel->type(i);
                const auto layout=write.descriptorType==sampledImage?VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
                                                                      VK_IMAGE_LAYOUT_GENERAL;
                descriptor.image={VK_NULL_HANDLE,owner->view(binding,type),layout};
                write.pImageInfo=&descriptor.image;
            }else{
                write.descriptorType=storage;
                write.pBufferInfo=&descriptor.buffer;
            }
        }
        if(command){
            next.back()=resolve(graph,bindings.size(),*command,0);
            for(size_t i=0;i<bindings.size();++i)
                require(next[i].buffer.buffer!=next.back().buffer.buffer,"checked command aliases a user binding");
        }
    }
    uint32_t updateDescriptors(bool command)noexcept{
        const auto updates=uint32_t(writes.size());
        if(updates){
            vkUpdateDescriptorSets(kernel->vk,updates,writes.data(),0,nullptr);
            views.swap(next);
        }else if(command)views.back()=next.back();
        return updates;
    }
    uint32_t apply(std::span<const Binding> bindings,std::optional<Binding> command,VkDeviceSize prefix){
        const auto updates=updateDescriptors(command.has_value());
        for(size_t i=0;i<bindings.size();++i){
            uses[i]=bindings[i];
            // Indirect execution can skip any part of its output.
            if(guard&&uses[i].use==Use::StorageWrite)uses[i].use=Use::StorageUpdate;
        }
        if(command)uses.back()=*command;
        firstPrefix=prefix;
        return updates;
    }

    void allocate(bool command){
        const auto count=uint32_t(kernel->bindings.size());
        const auto n=count+uint32_t(command);
        views.resize(n);next.resize(n);uses.resize(n);writes.reserve(count);
        std::array<VkDescriptorPoolSize,4> sizes{};
        VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        info.maxSets=1;
        if(auto n=count-kernel->imageCount-kernel->queryCount)sizes[info.poolSizeCount++]={storage,n};
        if(kernel->queryCount){
            sizes[info.poolSizeCount++]={acceleration,kernel->queryCount};
            queryWrites=std::make_unique<VkWriteDescriptorSetAccelerationStructureKHR[]>(count);
        }
        if(auto n=kernel->imageCount-kernel->sampledCount)sizes[info.poolSizeCount++]={storageImage,n};
        if(kernel->sampledCount)sizes[info.poolSizeCount++]={sampledImage,kernel->sampledCount};
        info.pPoolSizes=sizes.data();
        STUDIO_VK(vkCreateDescriptorPool(kernel->vk,&info,nullptr,&pool));
        VkDescriptorSetAllocateInfo alloc{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        alloc.descriptorPool=pool;
        alloc.descriptorSetCount=1;
        alloc.pSetLayouts=&kernel->descriptors;
        STUDIO_VK(vkAllocateDescriptorSets(kernel->vk,&alloc,&set));
    }
    void bind(const Graph& graph,std::span<const Binding> bindings,std::span<const std::uint32_t> words,
              Groups groups,std::optional<Binding> command,Resources* resources){
        require(bool(kernel),"missing compute pipeline");
        require(words.size_bytes()==kernel->pushBytes,"compute push constant size mismatch");
        require((!kernel->imageCount&&!kernel->queryCount)||resources,"image and query descriptors require resource ownership");
        owner=resources;
        if(owner)slot=owner->activeSlot(graph);
        checkQueue(graph);
        direct=groups;
        if(!guard)for(size_t i=0;i<3;++i)
            require(direct[i]<=kernel->limits.maxComputeWorkGroupCount[i],"dispatch exceeds device group count");
        push.assign(words.begin(),words.end());
        allocate(command.has_value());
        prepare(graph,bindings,command,firstPrefix);
        apply(bindings,command,firstPrefix);
        if(!owner){
            std::vector<Descriptor>().swap(next);
            std::vector<VkWriteDescriptorSet>().swap(writes);
        }
    }
    void checkView(const Graph& graph,size_t i,Binding b)const{
        const auto expected=i<kernel->bindings.size()?kernel->bindings[i]:Use::Indirect;
        require(b.use==expected,"compute rebind changed access");
        if(kernel->image(i)||expected==Use::QueryAS){
            require(resolve(graph,i,b,0).same(views[i]),"compute rebind changed physical range");
            return;
        }
        const auto& old=views[i];auto v=graph.resolve(b);auto prefix=i?0:firstPrefix;
        const auto& source=graph.resource(b.resource).producer;
        require(v.handle==old.buffer.buffer&&v.offset==old.buffer.offset+prefix&&
                v.bytes==old.buffer.range-prefix&&v.identity==old.identity&&source.origin==old.origin&&source.generation==old.generation,
                "compute rebind changed physical range");
    }
    void record(VkCommandBuffer cmd)const{
        kernel->start(cmd,set,shaderStage,std::as_bytes(std::span(push)));
        if(guard)DispatchGroups::indirect(cmd,views.back().buffer.buffer,views.back().buffer.offset);
        else DispatchGroups{direct}.record(cmd);
    }
};

Dispatch::Dispatch(const Pipeline& pipeline,const Graph& graph,std::span<const Binding> buffers,
                   std::span<const std::uint32_t> push,Groups direct,Resources* owner):
    Dispatch(pipeline,graph,buffers,push,direct,VkDeviceSize{0},owner){}
Dispatch::Dispatch(const Pipeline& pipeline,const Graph& graph,std::span<const Binding> buffers,
                   std::span<const std::uint32_t> push,Groups direct,VkDeviceSize prefix,Resources* owner){
    auto p=std::make_shared<Bound>();
    p->firstPrefix=prefix;
    p->kernel=pipeline.state;
    p->bind(graph,buffers,push,direct,{},owner);
    bound=std::move(p);
}
Dispatch::Dispatch(const Pipeline& pipeline,const Graph& graph,std::span<const Binding> buffers,
                   std::span<const std::uint32_t> push,const IndirectValidator& validator,
                   Binding source,Binding checked,Groups maxGroups,Resources* owner){
    require(pipeline.state&&validator.kernel.state&&pipeline.state->vk==validator.kernel.state->vk,
            "compute pipeline and validator must share a device");
    // A consumer may impose a narrower limit than the shared validator.
    for(size_t i=0;i<3;++i)
        require(maxGroups[i]<=pipeline.state->limits.maxComputeWorkGroupCount[i],"consumer indirect group ceiling");
    auto p=std::make_shared<Bound>();
    p->kernel=pipeline.state;
    p->guard=validation(graph,validator,source,checked,maxGroups,owner).bound;
    p->bind(graph,buffers,push,{},Binding{checked.resource,Use::Indirect,0,sizeof(VkDispatchIndirectCommand)},owner);
    bound=std::move(p);
}
Dispatch Dispatch::validation(const Graph& graph,const IndirectValidator& validator,
                              Binding source,Binding checked,Groups maxGroups,Resources* owner,const TracePipeline* trace,
                              const MeshSupport* mesh,bool task){
    require(validator.kernel.state&&graph.queue().device==validator.kernel.state->vk,
            "indirect validator is missing or belongs to a different device");
    const auto& limits=validator.kernel.state->limits;
    if(mesh){
        require(!trace&&graph.queue().meshShader&&mesh->device==graph.queue().device,"Invalid mesh validation device");
        mesh->validate(maxGroups,task);
    }else if(trace)trace->validate(maxGroups);
    else for(size_t i=0;i<3;++i)
        require(maxGroups[i]&&maxGroups[i]<=limits.maxComputeWorkGroupCount[i],"invalid indirect group count ceiling");
    require(source.use==(trace?Use::TraceIndirect:Use::Indirect),"expected an indirect binding");
    source.use=Use::StorageRead;
    const auto raw=graph.resolve(source);
    require(raw.offset%4==0,"misaligned indirect source");
    require(raw.bytes==sizeof(VkDispatchIndirectCommand),"expected exactly one aligned indirect command");
    require(checked.use==Use::StorageWrite,"expected a checked storage destination");
    const auto dst=graph.resolve(checked);
    require(dst.offset==0&&dst.bytes==16&&graph.resource(checked.resource).buffer.bytes==16
            &&raw.handle!=dst.handle,"expected a dedicated 16-byte checked buffer");
    auto gate=std::make_shared<Bound>();
    gate->kernel=validator.kernel.state;
    gate->firstPrefix=raw.offset%limits.minStorageBufferOffsetAlignment;
    const std::array words{maxGroups[0],maxGroups[1],maxGroups[2],std::uint32_t(gate->firstPrefix/4)};
    const std::array fields{source,checked};
    gate->bind(graph,fields,words,{1,1,1},{},owner);

    return Dispatch(std::move(gate));
}

uint32_t Dispatch::rebind(const Graph& graph,std::span<const Binding> fresh,Resources& owner){
    require(bound&&bound->owner==&owner,"compute rebind requires the original resource pool");
    auto& node=*bound;
    node.checkQueue(graph);
    require(node.scheduled!=graph.generation(),"cannot replace a queued dispatch");
    const size_t n=node.kernel->bindings.size();
    require(fresh.size()==n+(node.guard?2:0),"incomplete compute rebind");
    auto bindings=fresh.first(n);
    graph.validateBindings(bindings);
    if(!node.guard){
        node.prepare(graph,bindings,{},node.firstPrefix);
        return node.apply(bindings,{},node.firstPrefix);
    }
    // Validate both descriptor sets and their alias relationship before any
    // write. The command buffer may change its alignment prefix across frames.
    auto& gate=*node.guard;
    std::array fields{fresh[n],fresh[n+1]};
    require(fields[0].use==Use::Indirect&&fields[1].use==Use::StorageWrite,"indirect access mismatch");
    fields[0].use=Use::StorageRead;
    const auto raw=graph.resolve(fields[0]),dst=graph.resolve(fields[1]);
    require(raw.offset%4==0&&raw.bytes==sizeof(VkDispatchIndirectCommand),"invalid indirect source");
    require(!dst.offset&&dst.bytes==16&&graph.resource(fields[1].resource).buffer.bytes==16&&
            raw.handle!=dst.handle,"invalid indirect guard destination");
    auto prefix=raw.offset%node.kernel->limits.minStorageBufferOffsetAlignment;
    Binding command{fields[1].resource,Use::Indirect,0,sizeof(VkDispatchIndirectCommand)};
    gate.prepare(graph,fields,{},prefix);
    node.prepare(graph,bindings,command,0);
    gate.push[3]=uint32_t(prefix/4);
    const auto guards=gate.apply(fields,{},prefix);
    return guards+node.apply(bindings,command,0);
}
void Dispatch::constants(const Graph& graph,Resources& owner,std::span<const uint32_t> words){
    require(bound&&bound->owner==&owner,"compute constants require the original resource pool");
    auto& node=*bound;
    node.checkQueue(graph);
    require(node.scheduled!=graph.generation(),"cannot edit a queued dispatch");
    require(words.size()==node.push.size(),"push constant layout changed");
    std::ranges::copy(words,node.push.begin());
}
void Dispatch::add(Graph& graph,const char* name,std::span<const Binding> fresh)const{
    require(bool(bound),"missing compute dispatch");
    require(name&&*name,"missing compute label");
    auto& node=*bound;
    node.checkQueue(graph);
    const auto count=node.kernel->bindings.size();
    if(!fresh.empty()){
        require(fresh.size()==count+(node.guard?2:0),"incomplete compute rebind");
        for(size_t i=0;i<count;++i)node.checkView(graph,i,fresh[i]);
    }
    auto append=[&](const char* label,const std::shared_ptr<Bound>& task,std::span<const Binding> uses){
        auto record=[task](VkCommandBuffer cmd){task->record(cmd);};
        if(task->firstPrefix){
            // Only built-in validators bind a wider descriptor. Its start
            // can precede the imported suballocation. Never claim that part.
            std::array<Binding,3> fields;
            require(!uses.empty()&&uses.size()<=fields.size(),"invalid validator bindings");
            std::ranges::copy(uses,fields.begin());
            fields[0].readPrefix=uint32_t(std::min(fields[0].offset,task->firstPrefix));
            graph.task(label,Kind::Compute,std::span(fields).first(uses.size()),std::move(record));
        }else graph.task(label,Kind::Compute,uses,std::move(record));
        if(node.owner)node.scheduled=graph.generation();
    };
    if(!node.guard){
        if(std::ranges::find(node.direct,0u)!=node.direct.end()){
            if(fresh.empty())for(auto& b:node.uses)(void)graph.resource(b.resource);
            return;
        }
        append(name,bound,fresh.empty()?std::span<const Binding>(node.uses):fresh);
        return;
    }

    constexpr auto label="Validate indirect dispatch";
    if(fresh.empty()){
        append(label,node.guard,node.guard->uses);
        append(name,bound,node.uses);
        return;
    }
    std::array fields{fresh[count],fresh[count+1]};
    require(fields[0].use==Use::Indirect,"compute rebind changed access");
    fields[0].use=Use::StorageRead;
    for(size_t i=0;i<fields.size();++i)node.guard->checkView(graph,i,fields[i]);
    require(graph.resource(fields[1].resource).buffer.bytes==16,"expected a dedicated 16-byte checked buffer");
    Binding command{fields[1].resource,Use::Indirect,0,sizeof(VkDispatchIndirectCommand)};
    node.checkView(graph,count,command);
    // Most modules have only a handful of SSBOs. Avoid allocating for
    // them while retaining support for the full device limit.
    std::array<Binding,16> local;
    std::vector<Binding> overflow;
    if(node.uses.size()>local.size())overflow.resize(node.uses.size());
    auto target=std::span(overflow.empty()?local.data():overflow.data(),node.uses.size());
    for(size_t i=0;i<count;++i){
        target[i]=fresh[i];
        target[i].use=node.uses[i].use;
    }
    target.back()=command;
    append(label,node.guard,fields);
    append(name,bound,target);
}

struct FrameDispatch::State {
    Dispatch::Bound node;
    std::vector<uint8_t> referenced;
    uint64_t newest{};

    struct Record {
        std::shared_ptr<State> slot;
        uint64_t epoch;
        void operator()(VkCommandBuffer cmd)const{
            require(slot->node.scheduled==epoch,"stale frame dispatch recording");
            slot->node.record(cmd);
        }
    };
};

FrameDispatch::FrameDispatch(const Pipeline& pipeline){
    const auto& kernel=pipeline.state;
    require(kernel&&!kernel->imageCount&&!kernel->queryCount,"frame dispatch requires storage buffers");
    auto p=std::make_shared<State>();
    p->node.kernel=kernel;
    p->node.push.resize(kernel->pushBytes/sizeof(uint32_t));
    p->referenced.resize(kernel->bindings.size());
    p->node.allocate(false);
    state=std::move(p);
}

uint32_t FrameDispatch::add(Graph& graph,const char* label,std::span<const Binding> uses,
                            std::span<const uint32_t> map,std::span<const uint32_t> push,Groups direct){
    require(state&&label&&*label,"missing frame dispatch or label");
    auto& node=state->node;
    const auto epoch=graph.generation();
    require(node.scheduled!=epoch,"cannot replace a queued frame dispatch");
    // Older graph objects can be populated out of creation order. Do not
    // allow A -> B -> A to reactivate the stale callback owned by graph A.
    if(epoch<=state->newest)for(const auto& task:graph.tasks()){
        auto prior=task.record.target<State::Record>();
        require(!prior||prior->slot!=state,"cannot replace a queued frame dispatch");
    }
    require(push.size()==node.push.size(),"frame push constant size mismatch");
    for(size_t i=0;i<3;++i)
        require(direct[i]&&direct[i]<=node.kernel->limits.maxComputeWorkGroupCount[i],
                "invalid frame dispatch group count");
    require(map.size()==node.uses.size()&&!uses.empty()&&uses.size()<=map.size(),"invalid frame binding count");
    std::fill_n(state->referenced.begin(),uses.size(),0);
    for(size_t i=0;i<map.size();++i){
        const auto index=map[i];
        require(index<uses.size(),"frame descriptor map out of range");
        state->referenced[index]=1;
        node.uses[i]=uses[index];
    }
    for(size_t i=0;i<uses.size();++i){
        require(state->referenced[i],"unused frame binding");
        const auto& b=uses[i];
        if(b.use==Use::StorageWrite||b.use==Use::StorageUpdate){
            const auto owner=graph.resource(b.resource).owner;
            require(owner!=Owner::External&&owner!=Owner::Static&&owner!=Owner::Upload&&owner!=Owner::Initialize,
                    "frame dispatch writes to a read-only resource");
        }else for(size_t j=0;j<i;++j){
            const auto& a=uses[j];
            if(a.resource.index==b.resource.index&&a.offset==b.offset&&a.use==b.use)
                require(graph.resolve(a).bytes!=graph.resolve(b).bytes,"duplicate frame binding");
        }
    }
    // Only scratch storage changes until graph admission succeeds. A failed
    // replacement must not alter a previously queued recording.
    node.prepare(graph,node.uses,{},0);
    graph.task(label,Kind::Compute,uses,State::Record{state,epoch});
    std::ranges::copy(push,node.push.begin());
    node.direct=direct;
    node.scheduled=epoch;
    state->newest=std::max(state->newest,epoch);
    return node.updateDescriptors(false);
}
} // namespace studio::gpu::compute
