#include "Command.hpp"
#include "Descriptors.hpp"
#include "Pipeline.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace studio::render {
using namespace wire;

VkRenderingAttachmentInfo Rendering::attachment(VkImageView view,bool depth,RenderLoad load,bool store){
    VkRenderingAttachmentInfo a{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    a.imageView=view;
    a.imageLayout=depth?VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    a.loadOp=load==RenderLoad::Load?VK_ATTACHMENT_LOAD_OP_LOAD:
        load==RenderLoad::Discard?VK_ATTACHMENT_LOAD_OP_DONT_CARE:VK_ATTACHMENT_LOAD_OP_CLEAR;
    a.storeOp=store?VK_ATTACHMENT_STORE_OP_STORE:VK_ATTACHMENT_STORE_OP_DONT_CARE;
    return a;
}
void Rendering::resolve(VkRenderingAttachmentInfo& dst,VkImageView view,VkResolveModeFlagBits mode){
    dst.resolveMode=mode;
    dst.resolveImageView=view;
    dst.resolveImageLayout=dst.imageLayout;
}
void Rendering::begin(VkCommandBuffer cmd,std::optional<VkRect2D> area)const{
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea.extent=extent;info.layerCount=1;info.viewMask=mask;
    info.colorAttachmentCount=uint32_t(colors.size());info.pColorAttachments=colors.data();
    info.pDepthAttachment=depth;
    vkCmdBeginRendering(cmd,&info);
    viewport(cmd,area.value_or(info.renderArea));
}
void Rendering::viewport(VkCommandBuffer cmd,VkRect2D area){
    VkViewport view{float(area.offset.x),float(area.offset.y),float(area.extent.width),float(area.extent.height),0,1};
    viewport(cmd,view,area);
}
void Rendering::viewport(VkCommandBuffer cmd,const VkViewport& view,VkRect2D area){
    vkCmdSetViewport(cmd,0,1,&view);
    vkCmdSetScissor(cmd,0,1,&area);
}
void Draw::record(VkCommandBuffer cmd,bool indexed)const{
    if(indexed)vkCmdDrawIndexed(cmd,count,instances,first,base,firstInstance);
    else vkCmdDraw(cmd,count,instances,first,firstInstance);
}
void Draw::vertices(VkCommandBuffer cmd,VkBuffer buffer,VkDeviceSize offset){
    vkCmdBindVertexBuffers(cmd,0,1,&buffer,&offset);
}
void Draw::indices(VkCommandBuffer cmd,VkBuffer buffer,VkDeviceSize offset){
    vkCmdBindIndexBuffer(cmd,buffer,offset,VK_INDEX_TYPE_UINT32);
}

Parameter Parameter::buffer(const Buffer& b){
    return buffer(VkDescriptorBufferInfo{b.handle,0,b.bytes},b.identity);
}
Parameter Parameter::buffer(gpu::BufferView b){
    return buffer(VkDescriptorBufferInfo{b.handle,b.offset,b.bytes},b.identity);
}
Parameter Parameter::buffer(VkDescriptorBufferInfo b,uint64_t id){
    Parameter result{};
    result.bytes=b;result.identity=id;
    return result;
}
Parameter Parameter::image(const Image& im,VkImageViewType type,uint64_t id){
    return image(im.view,type,im.format,im.samples,id);
}
Parameter Parameter::image(VkImageView view,VkImageViewType type,VkFormat f,VkSampleCountFlagBits samples,uint64_t id){
    return {{},view,type,f,samples,id};
}

struct Kernel::Data {
    Device& device;
    std::shared_ptr<const Pipeline> pipe;
    std::vector<std::shared_ptr<const Sampler>> samplers;
    std::vector<Argument> arguments;
    std::vector<VkDescriptorPoolSize> counts;
    std::array<uint32_t,3> local{};
    VkShaderStageFlags stages{};
    uint32_t constants{},stride{};
    explicit Data(Device& d):device(d){}
};
Kernel::Kernel(std::unique_ptr<Data> data):data_(std::move(data)){}
Kernel::~Kernel()=default;
uint32_t Kernel::constantBytes()const{return data_->constants;}
uint32_t Kernel::streamStride()const{return data_->stride;}
std::array<uint32_t,3> Kernel::localSize()const{return data_->local;}

KernelRef Kernel::graphics(PipelineCache& cache,const std::filesystem::path& doc,
        RenderShader vertex,RenderShader fragment,RasterState state){
    ensure((state.color||state.depth)&&(!state.depth||state.depth==VK_FORMAT_D32_SFLOAT)&&
        state.color!=VK_FORMAT_D32_SFLOAT&&std::has_single_bit(uint32_t(state.samples))&&state.samples<=64,
        "Invalid raster targets");
    ensure(!state.bias||(state.depth&&std::isfinite(state.bias->constant)&&std::isfinite(state.bias->slope)),
           "Invalid raster depth bias");
    ensure(size_t(state.compare)<std::size(RenderCompareNames)&&size_t(state.topology)<std::size(RenderTopologyNames)&&
        size_t(state.cull)<std::size(RenderCullNames)&&size_t(state.blend)<std::size(RenderBlendNames)&&
        (state.blend==RenderBlend::Opaque||(state.color&&state.color!=VK_FORMAT_R32_UINT)),
        "Invalid raster state");
    RenderDraw d;
    d.vertex=std::move(vertex);d.fragment=std::move(fragment);d.stream=std::move(state.stream);
    d.mask=state.mask;d.instances=1;d.topology=state.topology;d.cull=state.cull;
    if(state.color)d.colors.emplace_back().blend=state.blend;
    if(state.depth){
        auto& z=d.depth.emplace();
        z.compare=state.compare;z.write=state.depthWrite;z.bias=state.bias;
    }
    return make(cache,doc,RenderStep{std::move(d)},state);
}
KernelRef Kernel::compute(PipelineCache& cache,const std::filesystem::path& doc,RenderShader kernel){
    RenderDispatch k;
    k.kernel=std::move(kernel);
    return make(cache,doc,RenderStep{std::move(k)},{});
}
KernelRef Kernel::make(PipelineCache& cache,const std::filesystem::path& doc,RenderStep&& step,const RasterState& state){
    Plan::Data data;
    auto& command=data.ir.steps.emplace_back(std::move(step));
    Pass p;
    p.samples=state.samples;p.colorFormats[0]=state.color;p.depthFormat=state.depth;
    reflectCommand(data,p,doc);
    auto kernel=std::make_unique<Data>(cache.owner_);
    Costs counts{};
    kernel->pipe=Pipeline::acquire(cache,data,p,counts);
    kernel->stages=p.constantStages;
    kernel->constants=p.constants?uint32_t(p.constants->size()*sizeof(uint32_t)):0;
    if(auto* draw=std::get_if<RenderDraw>(&command.value)){
        if(draw->stream)kernel->stride=draw->stream->stride;
    }else kernel->local=p.first->local;
    kernel->arguments=std::move(p.arguments);
    kernel->samplers.resize(data.samplers.size());
    std::map<VkDescriptorType,uint32_t> totals;
    for(const auto& a:kernel->arguments){
        ++totals[a.type];
        if(a.type!=VK_DESCRIPTOR_TYPE_SAMPLER)continue;
        auto& sampler=kernel->samplers.at(a.sampler);
        if(!sampler)sampler=Sampler::acquire(cache,data.samplers.at(a.sampler),counts);
    }
    for(auto [type,n]:totals)kernel->counts.push_back({type,n});
    return KernelRef(new Kernel(std::move(kernel)));
}

struct Recorder::State {
    // One bank per kernel and in-flight slot. A sparse pass may be skipped
    // without moving any other pass into an incompatible descriptor layout.
    struct Bank {
        VkDevice device{};
        std::weak_ptr<const Kernel> key;
        KernelRef active;
        uint32_t used{};
        std::vector<detail::DescriptorSet> sets;
        std::vector<VkDescriptorPool> pools;
        explicit Bank(VkDevice d,const KernelRef& k):device(d),key(k),active(k){}
        ~Bank(){for(auto p:pools)if(p)vkDestroyDescriptorPool(device,p,nullptr);}
        detail::DescriptorSet& acquire(const Kernel::Data& data){
            if(used<sets.size())return sets[used];
            // Grow only when the number of simultaneous binds exceeds the
            // previous high-water mark. Most passes need just a single set.
            const auto n=std::clamp(uint32_t(sets.size()),1u,32u);
            auto counts=data.counts;
            for(auto& c:counts)c.descriptorCount*=n;
            VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            info.maxSets=n;info.poolSizeCount=uint32_t(counts.size());info.pPoolSizes=counts.data();
            pools.reserve(pools.size()+1);
            sets.reserve(sets.size()+n);
            VkDescriptorPool pool{};
            STUDIO_VK(vkCreateDescriptorPool(device,&info,nullptr,&pool));
            pools.push_back(pool);
            for(uint32_t i=0;i<n;++i){
                detail::DescriptorSet set;
                set.written.resize(data.arguments.size());
                set.allocate(device,pool,data.pipe->descriptors);
                sets.push_back(std::move(set));
            }
            return sets[used];
        }
    };
    VkCommandBuffer cmd{};
    Device* device{};
    std::vector<std::unique_ptr<Bank>> banks;
    Bank* last{};
    uint64_t writes{};
    std::array<VkWriteDescriptorSet,128> batch;
    Bank& bank(const KernelRef& kernel){
        for(auto& b:banks){
            if(b->active==kernel)return *b;
            if(!b->active&&!b->key.owner_before(kernel)&&!kernel.owner_before(b->key)){
                b->active=kernel;
                return *b;
            }
        }
        return *banks.emplace_back(std::make_unique<Bank>(device->dev,kernel));
    }
};
Recorder::Recorder()=default;
Recorder::~Recorder()=default;
Recorder::Recorder(Recorder&&)noexcept=default;
Recorder& Recorder::operator=(Recorder&&)noexcept=default;
void Recorder::reset(){state_.reset();}
void Recorder::begin(Device& d,VkCommandBuffer cmd){
    ensure(d.dev&&cmd,"Cannot begin an unbound recording");
    if(!state_)state_=std::make_unique<State>();
    auto& s=*state_;
    ensure(!s.device||s.device==&d,"Recording changed device");
    s.device=&d;s.cmd=cmd;s.last=nullptr;
    for(auto& b:s.banks){b->active.reset();b->used=0;}
    std::erase_if(s.banks,[](const auto& b){return b->key.expired();});
}
uint64_t Recorder::descriptorWrites()const{return state_?state_->writes:0;}

void Recorder::bind(const KernelRef& kernel,std::span<const Parameter> slots,std::span<const std::byte> constants){
    record(kernel,slots,constants,false);
}
void Recorder::Sequence::bind(const KernelRef& kernel,std::span<const Parameter> slots,std::span<const std::byte> constants){
    owner.record(kernel,slots,constants,started);
    started=true;
}
void Recorder::record(const KernelRef& kernel,std::span<const Parameter> slots,
                      std::span<const std::byte> constants,bool consecutive){
    ensure(state_&&kernel&&state_->device==&kernel->data_->device,"Wrong recording device or kernel");
    const auto& k=*kernel->data_;
    ensure(constants.size()==k.constants,"Incorrect push constant range");
    auto& s=*state_;
    const bool same=consecutive&&s.last&&s.last->active==kernel;
    auto& bank=same?*s.last:s.bank(kernel);
    VkDescriptorSet descriptor{};
    if(k.pipe->descriptors){
        const auto& limits=s.device->props.limits;
        auto describe=[&](const Argument& a){
            detail::Descriptor next;
            if(a.type==VK_DESCRIPTOR_TYPE_SAMPLER){
                next.image.sampler=k.samplers[a.sampler]->handle;
            }else{
                ensure(a.binding<slots.size(),"Missing renderer binding");
                const auto& v=slots[a.binding];
                next.identity=v.identity;
                if(a.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER||a.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER){
                    const bool uniform=a.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
                    const auto align=uniform?limits.minUniformBufferOffsetAlignment:limits.minStorageBufferOffsetAlignment;
                    const auto bound=uniform?limits.maxUniformBufferRange:limits.maxStorageBufferRange;
                    auto& b=v.bytes;
                    ensure(b.buffer&&b.range&&b.range<=bound&&b.range>=a.minimum&&!(b.offset%align)&&
                        (!a.stride||!(b.range%a.stride)),"Invalid renderer buffer parameter");
                    next.buffer=b;
                }else{
                    ensure(v.view&&v.type==a.imageType&&v.samples&&v.format&&
                        (v.samples!=VK_SAMPLE_COUNT_1_BIT)==a.multisampled&&
                        (!a.comparison||v.format==VK_FORMAT_D32_SFLOAT)&&
                        (v.format==VK_FORMAT_R32_UINT)==a.unsignedTexels&&(!a.storageFormat||v.format==a.storageFormat),
                        "Invalid renderer image parameter");
                    next.image.imageView=v.view;
                    next.image.imageLayout=a.use==gpu::Use::Sample?VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
                        VK_IMAGE_LAYOUT_GENERAL;
                }
            }
            return next;
        };
        // The preceding set stays immutable. A different parameter gets
        // another set, even when the old set was bound only one draw ago.
        auto unchanged=[&]{
            const auto& written=bank.sets[bank.used-1].written;
            for(size_t i=0;i<k.arguments.size();++i){
                const auto& a=k.arguments[i];
                if(a.type==VK_DESCRIPTOR_TYPE_SAMPLER)continue;
                const auto next=describe(a);
                if(!next.identity||!(next==written[i]))return false;
            }
            return true;
        };
        if(same&&unchanged()){
            k.pipe->parameters(s.cmd,{},k.stages,constants);
            return;
        }
        auto& set=bank.acquire(k);
        // A rejected later argument must not make an earlier staged write
        // look current in a subsequent recording of this slot.
        const bool retry=std::exchange(set.pending,true);
        auto& batch=s.batch;
        uint32_t count{};
        for(size_t i=0;i<k.arguments.size();++i){
            const auto& a=k.arguments[i];
            const auto next=describe(a);
            const bool force=a.type!=VK_DESCRIPTOR_TYPE_SAMPLER&&!next.identity;
            if(set.stage(batch[count],i,a,next,force||retry))++count;
        }
        if(count){
            vkUpdateDescriptorSets(s.device->dev,count,batch.data(),0,nullptr);
            s.writes+=count;
        }
        set.pending=false;
        ++bank.used;
        descriptor=set.set;
    }
    if(same)k.pipe->parameters(s.cmd,descriptor,k.stages,constants);
    else k.pipe->start(s.cmd,descriptor,k.stages,constants);
    s.last=&bank;
}
void Recorder::dispatch(const KernelRef& kernel,std::span<const Parameter> slots,Dispatch job,
                        std::span<const std::byte> constants){
    ensure(state_&&kernel&&kernel->data_->pipe->bindPoint==VK_PIPELINE_BIND_POINT_COMPUTE,
           "Dispatch requires a compute kernel");
    for(size_t i=0;i<job.groups.size();++i)
        ensure(job.groups[i]<=state_->device->props.limits.maxComputeWorkGroupCount[i],"Dispatch exceeds device limit");
    bind(kernel,slots,constants);
    job.record(state_->cmd);
}
}
