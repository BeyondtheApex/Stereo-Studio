#include "SamplePass.hpp"
#include "PhysicsBindings.hpp"
#include "gpu/graph/Transfers.hpp"
#include <algorithm>
#include <atomic>

namespace studio::bridge {
namespace {
constexpr auto usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
uint64_t nextRevision(){
    // A plan can be replaced while the physics world and display version
    // survive. Recreating a sampler must not reuse the previous content id.
    static std::atomic_uint64_t value{};
    const auto revision=value.fetch_add(1,std::memory_order_relaxed)+1;
    ensure(revision!=0,"Transform version exhausted");
    return revision;
}
}
std::vector<SamplePass::Stream> SamplePass::resolve(const gpu::compute::TemporalAsset& asset){
    std::vector<Stream> names;
    for(const auto& input:asset.plan().streams){
        const auto channel=resolveChannel(input);
        const auto layout=physicsLayout(channel);
        const auto prefix=layout.statusByte!=UINT32_MAX?layout.statusByte/layout.strideBytes:0u;
        ensure(input.headerRecords.value_or(prefix)==prefix,"Unexpected temporal header records");
        names.push_back({channel,prefix,input.name.c_str()});
    }
    return names;
}
SamplePass::SamplePass(Device& device,uint32_t frames,std::shared_ptr<const gpu::compute::TemporalAsset> asset):
    vk(device),streams(asset?resolve(*asset):throw std::invalid_argument("Missing temporal asset")),
    slots(frames),kernel(device.dev,device.props.limits,std::move(asset),frames){}

void SamplePass::prepare(uint32_t slot,const PhysicsRead& previous,const PhysicsRead& current,
                         float fraction,PhysicsState& presentation){
    ensure(previous.canBlendTo(current) && PhysicsImports::compatible(vk.graphQueue(),*previous) &&
           PhysicsImports::compatible(vk.graphQueue(),*current) && current->owns(presentation),
           "Mismatched simulation sampling inputs");
    ensure(fraction>=0 && fraction<1,"Invalid simulation sampling fraction");
    auto& dst=slots.at(slot);
    dst.sequence=0;
    for(const auto& stream:streams){
        const auto channel=stream.channel;
        const auto& src=current->buffers[channel];
        auto& rows=dst.records[channel];
        rows=0;
        if(!src.buffer)continue;
        const auto count=physicsElements(current->state,channel);
        const auto layout=physicsLayout(channel);
        const auto bytes=layout.firstByte+VkDeviceSize(layout.strideBytes)*count;
        ensure(bytes&&src.bytes==bytes&&bytes<=vk.props.limits.maxStorageBufferRange&&
               count<=UINT32_MAX-stream.prefix,"Unexpected simulation buffer topology or range");
        rows=count+stream.prefix;
        auto& out=dst.outputs[channel];
        if(out.bytes!=bytes)out=vk.buffer(bytes,usage);
        if(channel==PhysicsSample::Pose)presentation.gpu.buffer=out.handle;
        else if(channel==PhysicsSample::Pad)presentation.dynamics.pad={out.handle,0,bytes};
        else presentation.dynamics.fluid={out.handle,0,bytes};
    }
    dst.phase=fraction;
    dst.world=current->world;
    dst.revision=nextRevision();
    dst.sequence=current->sequence;
}

PhysicsPresentation SamplePass::schedule(gpu::Graph& g,uint32_t slot,PhysicsImports& low,PhysicsImports& high){
    ensure(&low.graph()==&g && &high.graph()==&g,"Mismatched sampling graph");
    const auto& previous=low.read();
    const auto& current=high.read();
    const auto& dst=slots.at(slot);
    ensure(previous.canBlendTo(current) && current->world==dst.world && current->sequence==dst.sequence,
           "Stale sampling endpoints");
    PhysicsPresentation result{};
    result.graph_=&g;
    result.epoch_=g.generation();
    result.world_=current->world;
    result.lower_=previous->sequence;
    result.upper_=current->sequence;
    result.revision_=dst.revision;
    std::array<gpu::compute::StreamPair,PhysicsSample::Count> pairs{};
    for(size_t i=0;i<streams.size();++i){
        const auto& s=streams[i];
        const auto c=s.channel;
        if(!dst.records[c])continue;
        auto& pair=pairs[i];
        pair.previous=low.channel(s.label,c);
        pair.current=high.channel(s.label,c);
        pair.output=result.channels_[c]=gpu::bind(g,s.label,dst.outputs[c]);
        pair.records=dst.records[c];
    }
    const auto work=kernel.add(g,slot,dst.phase,std::span(pairs).first(streams.size()));
    result.groups_=work.groups;
    result.updates_=work.descriptors;
    return result;
}
} // namespace studio::bridge
