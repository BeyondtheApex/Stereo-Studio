#include "Pipeline.hpp"
#include "MeshInterface.hpp"
#include "gpu/ImageFormats.hpp"
#include <algorithm>
#include <bit>
#include <compare>
#include <mutex>
#include <tuple>

namespace studio::render {
using namespace wire;
namespace {
// The module hash was verified against the bytes by Plan::load. Keeping the
// entry and reflected layout here also covers shaders sharing one module.
struct ProgramKey {
    std::string module,entry;
    RenderStage stage{};
    uint32_t pushWords{};
    auto operator<=>(const ProgramKey&)const=default;
};
struct Key {
    ProgramKey first,second;
    std::optional<ProgramKey> task;
    std::vector<ProgramKey> rayGroups;
    uint32_t recursion{};
    bool dynamicStack{};
    std::vector<std::tuple<uint32_t,VkDescriptorType,VkShaderStageFlags,VkImageViewType,uint32_t,uint32_t,VkDescriptorBindingFlags>> bindings;
    std::vector<std::pair<VkFormat,RenderBlend>> colors;
    std::optional<std::tuple<VkFormat,RenderCompare,bool>> depth;
    std::optional<std::pair<float,float>> bias;
    uint32_t stride{};
    std::vector<std::tuple<uint32_t,VkFormat,uint32_t>> attributes;
    uint32_t mask{};
    VkSampleCountFlagBits samples{};
    RenderCull cull{};
    RenderTopology topology{};
    auto operator<=>(const Key&)const=default;
};
ProgramKey program(const RenderShader& s){
    return {s.module,s.entry,s.stage,uint32_t(s.constants.size())};
}

// Ranges, dispatch size, dimensions and draw offsets are dynamic. Recheck
// device admission even on hits so an older legal plan cannot authorize them.
Key admit(Device& device,const Plan::Data& plan,const Pass& pass){
    const auto& limits=device.props.limits;
    const auto& step=plan.ir.steps[pass.index].value;
    Key key;
    ensure(device.images.permits(pass.images),"Shader requires unavailable image features");
    ensure(device.arithmetic.permits(pass.arithmetic),"Shader requires unavailable 16-bit arithmetic features");
    ensure(!pass.sampledImageIndexing||device.sampledImageIndexing,
        "Sampled image table requires enabled Vulkan sampled image indexing");
    for(auto* stage:{pass.first,pass.second,pass.task})
        ensure(!stage||!stage->drawParameters||device.shaderDrawParameters,"Shader requires Vulkan shaderDrawParameters");
    std::map<VkFormat,gpu::ImageSupport> checked;
    for(const auto& a:pass.arguments){
        const bool uniform=a.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        if(uniform||a.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER){
            const auto alignment=uniform?limits.minUniformBufferOffsetAlignment:limits.minStorageBufferOffsetAlignment;
            const auto bound=uniform?limits.maxUniformBufferRange:limits.maxStorageBufferRange;
            ensure(a.slice.first%alignment==0&&a.slice.count<=bound,"Renderer buffer descriptor range");
        }
        if((a.linear||a.comparison)&&!plan.storage.empty()){
            const auto format=plan.storage.at(a.slice.index).format;
            auto [it,added]=checked.try_emplace(format);
            if(added)it->second=gpu::imageSupport(device.gpu,format,0);
            ensure(!a.linear||it->second.linear(),"Linear filtering unavailable for image format");
            ensure(!a.comparison||it->second.comparison(),"Depth comparison unavailable for image format");
        }
        if(!a.element)key.bindings.emplace_back(a.binding,a.type,a.stages,a.imageType,a.stride,a.descriptorCount,a.flags);
    }
    std::ranges::sort(key.bindings);
    if(const auto* compute=std::get_if<RenderDispatch>(&step)){
        uint64_t total=1;
        for(size_t i=0;i<3;++i){
            const auto n=pass.first->local[i];
            ensure(n&&n<=limits.maxComputeWorkGroupSize[i]&&compute->groups[i]<=limits.maxComputeWorkGroupCount[i],
                   "Compute size exceeds device limit");
            total*=n;
        }
        ensure(total<=limits.maxComputeWorkGroupInvocations,"Work group invocation limit");
        key.first=program(compute->kernel);
    }else if(const auto* rays=std::get_if<RenderTrace>(&step)){
        gpu::TracePipeline::validate(device,rays->extent);
        key.first=program(rays->generation);
        key.recursion=rays->recursion;
        key.dynamicStack=rays->budget&&rays->budget->stackBytes;
        ensure(pass.attributeBytes<=device.raySupport->traceLimits.maxRayHitAttributeSize,
               "Ray hit attributes exceed the device limit");
        // SBT order is observable. Keep record order and stage tags in the
        // key, even when one module is reused by multiple groups.
        for(const auto& s:rays->misses)key.rayGroups.push_back(program(s));
        for(const auto& h:rays->hits){
            key.rayGroups.push_back(program(h.closest));
            if(h.any)key.rayGroups.push_back(program(*h.any));
            if(h.intersection)key.rayGroups.push_back(program(*h.intersection));
        }
        for(const auto& s:rays->callables)key.rayGroups.push_back(program(s));
    }else{
        const auto& d=std::get<RenderDraw>(step);
        ensure(std::bit_width(d.mask)<=device.maxMultiviewViewCount&&
            (!d.mask||d.mesh||d.firstInstance+(d.instances-1)<=device.maxMultiviewInstanceIndex),"Multiview mask or instance limit");
        ensure(d.colors.size()<=limits.maxColorAttachments&&pass.extent.width<=limits.maxFramebufferWidth&&
            pass.extent.height<=limits.maxFramebufferHeight,"Attachment limit");
        if(d.mesh){
            ensure(device.meshSupport&&pass.mesh,"Mesh stage unavailable");
            pass.mesh->admit(*device.meshSupport,d);
            key.first=program(d.mesh->shader);
            if(d.mesh->task)key.task=program(*d.mesh->task);
        }else key.first=program(*d.vertex);
        key.second=program(d.fragment);
        key.mask=d.mask;
        key.samples=pass.samples;
        key.cull=d.cull;
        key.topology=d.topology;
        if(d.stream){
            key.stride=d.stream->stride;
            ensure(limits.maxVertexInputBindings&&key.stride<=limits.maxVertexInputBindingStride,
                   "Vertex stream stride limit");
            for(const auto& a:pass.attributes){
                ensure(a.location<limits.maxVertexInputAttributes&&a.offset<=limits.maxVertexInputAttributeOffset,
                       "Vertex attribute location or offset limit");
                key.attributes.emplace_back(a.location,a.format,a.offset);
            }
        }
        for(size_t i=0;i<d.colors.size();++i){
            const auto blend=d.colors[i].blend;
            const auto f=pass.colorFormats[i];
            ensure(blend==RenderBlend::Opaque||gpu::imageSupport(device.gpu,f,0).blend(),
                   "Attachment does not support blending");
            key.colors.emplace_back(f,blend);
        }
        if(const auto& z=d.depth)
            key.depth.emplace(pass.depthFormat,z->compare,z->write);
        if(d.depth&&d.depth->bias)key.bias.emplace(d.depth->bias->constant,d.depth->bias->slope);
    }
    return key;
}
struct Entry {
    std::shared_ptr<const Pipeline> pipeline;
    uint64_t lastUsed;
};
}

struct PipelineCache::Data {
    VkDevice device;
    uint32_t capacity;
    uint64_t clock{};
    std::mutex mutex;
    std::map<Key,Entry> items;
    struct SampleEntry {std::shared_ptr<const Sampler> owner;uint64_t lastUsed;};
    std::map<Sampling,SampleEntry> samplers;
    Data(VkDevice d,uint32_t n):device(d),capacity(n){}
};
PipelineCache::PipelineCache(Device& d,uint32_t capacity):
    owner_(d),data_(std::make_unique<Data>(d.dev,capacity)){
    ensure(d.dev&&capacity,"Pipeline cache needs a device and a positive capacity");
}
PipelineCache::~PipelineCache()=default;
uint32_t PipelineCache::size()const{
    std::lock_guard lock(data_->mutex);
    return uint32_t(data_->items.size());
}
void PipelineCache::clear(){
    std::lock_guard lock(data_->mutex);
    data_->items.clear();
    data_->samplers.clear();
}
std::shared_ptr<const Sampler> Sampler::acquire(PipelineCache& cache,Sampling s,Costs& stats){
    auto& data=*cache.data_;
    const auto& d=cache.owner_;
    const auto& limits=d.props.limits;
    ensure(d.dev==data.device,"Sampler cache device has changed");
    if(!s.anisotropy)s.anisotropy=d.anisotropy?std::min(4.f,limits.maxSamplerAnisotropy):1.f;
    ensure(s.anisotropy==1||(d.anisotropy&&s.anisotropy<=limits.maxSamplerAnisotropy),
        "Sampler anisotropy unavailable or above device limit");
    ensure(std::abs(s.bias)<=limits.maxSamplerLodBias,"Sampler LOD bias exceeds device limit");
    std::lock_guard lock(data.mutex);
    if(auto it=data.samplers.find(s);it!=data.samplers.end()){
        it->second.lastUsed=++data.clock;
        ++stats.samplerHits;
        return it->second.owner;
    }
    VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    ci.addressModeU=s.u;ci.addressModeV=s.v;ci.addressModeW=s.w;
    ci.minFilter=s.min;ci.magFilter=s.mag;ci.mipmapMode=s.mip;
    ci.minLod=s.minLod;ci.maxLod=s.maxLod;ci.mipLodBias=s.bias;
    ci.anisotropyEnable=s.anisotropy>1;ci.maxAnisotropy=s.anisotropy;
    ci.compareEnable=s.compare.has_value();ci.compareOp=s.compare.value_or(VK_COMPARE_OP_ALWAYS);
    auto sampler=std::make_shared<Sampler>();
    sampler->device=d.dev;
    STUDIO_VK(vkCreateSampler(d.dev,&ci,nullptr,&sampler->handle));
    data.samplers.emplace(s,PipelineCache::Data::SampleEntry{sampler,++data.clock});
    if(data.samplers.size()>data.capacity){
        auto oldest=std::ranges::min_element(data.samplers,{},[](const auto& p){return p.second.lastUsed;});
        data.samplers.erase(oldest);
    }
    ++stats.samplerBuilds;
    return sampler;
}
std::shared_ptr<const Pipeline> Pipeline::acquire(PipelineCache& cache,const Plan::Data& plan,
                                                   const Pass& pass,Costs& stats){
    auto& data=*cache.data_;
    ensure(cache.owner_.dev==data.device,"Pipeline cache device has changed");
    auto key=admit(cache.owner_,plan,pass);
    // Cache access occurs only during construction, never while recording.
    // A failed candidate leaves all previously usable entries intact.
    std::lock_guard lock(data.mutex);
    auto limits=[&](const Pipeline& p){
        if(!p.trace)return;
        const auto& budget=std::get<RenderTrace>(plan.ir.steps[pass.index].value).budget;
        if(budget){
            ensure(!budget->tableBytes||p.trace->tableBytes()<=*budget->tableBytes,"SBT budget");
            ensure(!budget->stackBytes||p.trace->stackBytes()<=*budget->stackBytes,"Ray stack budget");
        }
        stats.shaderTableBytes+=p.trace->tableBytes();
        stats.maxTraceStackBytes=std::max<uint64_t>(stats.maxTraceStackBytes,p.trace->stackBytes());
    };
    if(auto it=data.items.find(key);it!=data.items.end()){
        limits(*it->second.pipeline);
        it->second.lastUsed=++data.clock;
        ++stats.pipelineHits;
        return it->second.pipeline;
    }
    auto result=std::make_shared<Pipeline>(cache.owner_);
    result->build(plan,pass);
    limits(*result);
    data.items.emplace(std::move(key),Entry{result,++data.clock});
    if(data.items.size()>data.capacity){
        auto oldest=std::ranges::min_element(data.items,{},[](const auto& p){return p.second.lastUsed;});
        data.items.erase(oldest);
    }
    ++stats.pipelineBuilds;
    return result;
}
}
