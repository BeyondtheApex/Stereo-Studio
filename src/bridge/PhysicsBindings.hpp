#pragma once
#include "PhysicsImports.hpp"
#include "contracts/generated/Outputs.hpp"
#include "contracts/generated/Sources.hpp"
#include <algorithm>
#include "PhysicsLayout.hpp"
#include <optional>

namespace studio::bridge {

inline constexpr std::array physicsSources{
    contract::sources::rigid,contract::sources::deformable,contract::sources::fluid};
static_assert(physicsSources.size()==PhysicsSample::Count);

inline PhysicsSample::Buffer resolveChannel(const wire::TemporalStream& input){
    const auto it=std::ranges::find(physicsSources,input.source,&contract::sources::Name::source);
    if(it==physicsSources.end()||it->format!=input.format)
        throw std::invalid_argument("Unresolved temporal publication "+input.source);
    return PhysicsSample::Buffer(it-physicsSources.begin());
}

enum class PhysicsSource : uint8_t { Current,Previous,Presented };

// Native, per-recording metadata. Offsets are relative to a descriptor on
// the complete imported buffer, including status and compatibility rows.
// Never store an Id outside its graph epoch. Retain the source publications
// and presented frame slot through the final consuming submission.
struct PhysicsBinding {
    gpu::Id id{};
    uint64_t world{},generation{},tick{},sequence{},lowerSequence{},displayVersion{};
    VkDeviceSize firstByte{},byteLength{},bufferBytes{};
    uint32_t statusByte=UINT32_MAX,strideBytes{},elementCount{};
    uint32_t handByte=UINT32_MAX,propByte=UINT32_MAX;
    uint64_t revision{},topology{};
};

class PhysicsBindings final {
    PhysicsImports& current_;
    const PhysicsPresentation presented_;
    PhysicsImports& previous_;
    uint64_t version_;
public:
    PhysicsBindings(PhysicsImports& current,const PhysicsPresentation& presented,
                    PhysicsImports& previous,uint64_t displayVersion) noexcept
        :current_(current),presented_(presented),previous_(previous),version_(displayVersion){}
    PhysicsBindings(const PhysicsBindings&)=delete;
    PhysicsBindings& operator=(const PhysicsBindings&)=delete;
    const gpu::Graph& graph() const noexcept{return current_.graph();}

    std::optional<PhysicsBinding> get(PhysicsSource source,PhysicsSample::Buffer channel) const {
        if(channel>=PhysicsSample::Count)throw std::invalid_argument("Unknown simulation channel");
        if(source!=PhysicsSource::Current&&source!=PhysicsSource::Previous&&source!=PhysicsSource::Presented)
            throw std::invalid_argument("Unknown simulation source");
        if(!current_.available())return {};
        auto& input=source==PhysicsSource::Previous?previous_:current_;
        if(!input.available())return {};
        const bool display=source==PhysicsSource::Presented;
        const bool pair=display&&previous_.available();
        if((pair || source==PhysicsSource::Previous) &&
           (&current_.graph()!=&previous_.graph() || !previous_.read().canBlendTo(current_.read())))
            throw std::logic_error("Unrelated simulation publications");
        const auto& sample=*input.read();
        if(display&&presented_.graph_&&(!pair||presented_.graph_!=&current_.graph()||
           presented_.epoch_!=current_.graph().generation()||presented_.world_!=sample.world||
           presented_.lower_!=previous_.read()->sequence||presented_.upper_!=sample.sequence))
            throw std::logic_error("Stale or unrelated physics presentation");
        // A plan can read history without deriving any output, or transform
        // only selected streams. Every untouched stream aliases its source.
        const bool blended=display&&bool(presented_.at(channel));
        const auto& view=sample.buffers[channel];
        if(!view.buffer)return {};
        constexpr const char* names[]={"Rigid poses","FEM vertices","Fluid particles"};
        const auto id=blended?presented_.at(channel):input.channel(names[channel],channel);
        if(!id)throw std::logic_error("Missing presented channel");
        const auto& resource=input.graph().resource(id);
        if(resource.owner!=(blended?gpu::Owner::Slot:gpu::Owner::External) || !resource.buffer.handle ||
           resource.buffer.bytes!=view.bytes ||
           !(resource.buffer.usage&VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))
            throw std::logic_error("Invalid physical buffer range or usage");
        PhysicsBinding result{id,sample.world,sample.state.generation,sample.state.tick,sample.sequence,
                              blended?previous_.read()->sequence:0,version_};
        result.topology=sample.state.topology;
        if(blended)result.revision=presented_.revision_;
        result.bufferBytes=resource.buffer.bytes;
        const auto layout=physicsLayout(channel);
        result.firstByte=layout.firstByte;
        result.strideBytes=layout.strideBytes;
        result.statusByte=layout.statusByte;
        result.elementCount=physicsElements(sample.state,channel);
        if(channel==PhysicsSample::Pose){
            if(sample.handEnabled)result.handByte=0;
            if(sample.propEnabled)result.propByte=STUDIO_POSE_STRIDE;
        }
        result.byteLength=VkDeviceSize(result.strideBytes)*result.elementCount;
        if(result.firstByte>result.bufferBytes || result.byteLength!=result.bufferBytes-result.firstByte)
            throw std::logic_error("Simulation payload exceeds declared buffer");
        return result;
    }
};
} // namespace studio::bridge
