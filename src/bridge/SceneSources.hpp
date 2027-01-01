#pragma once
#include "PhysicsBindings.hpp"
#include "gpu/graph/Publications.hpp"
#include <string_view>
#include "runtime/animation/Publication.hpp"
#include <algorithm>

namespace studio::bridge {

// Scene adapter. The compute executor and the graph receive no actors,
// simulation leases, time selectors, or scene-specific buffer pointers.
class SceneSources final {
    using Port=gpu::Publications::Port;
    using Channel=PhysicsSample::Buffer;
    struct Physical {
        Port port;
        PhysicsSource source;
        Channel channel;
    };
    struct Variant {
        std::string_view suffix;
        PhysicsSource source;
    };
    static constexpr std::array variants{
        Variant{"",PhysicsSource::Current},
        Variant{".presented",PhysicsSource::Presented},
        Variant{".previousOrCurrent",PhysicsSource::Previous}};
    std::array<Physical,3*PhysicsSample::Count> physical_{};
    Port palette_,morphs_;
public:
    struct Plan {
        std::vector<Physical> physical;
        bool palette{},morphs{};
    };
    // Compile the consumer's historical demand before sizing the physics
    // ring. An inactive optional stream cannot force a second reader.
    struct History {
        std::array<bool,PhysicsSample::Count> sampled{};
        bool raw{};
        bool needsPair() const noexcept{return raw||std::ranges::any_of(sampled,[](bool v){return v;});}
        bool controlPair() const noexcept{return sampled[PhysicsSample::Pose];}
        void select(const wire::TemporalKernel* plan,bool active,bool pad,bool fluid){
            sampled.fill(false);
            if(!plan)return;
            for(const auto& input:plan->streams){
                const auto c=resolveChannel(input);
                sampled[c]=active&&(c==PhysicsSample::Pose||(c==PhysicsSample::Pad?pad:fluid));
            }
        }
    };
    gpu::Publications catalog;

    SceneSources(){
        using namespace contract::sources;
        palette_=catalog.declare(skinPalette.source,skinPalette.format,sizeof(glm::mat4));
        morphs_=catalog.declare(morphWeights.source,morphWeights.format,sizeof(float));
        uint32_t n=0;
        auto add=[&](Channel channel,Name name){
            const auto stride=physicsLayout(channel).strideBytes;
            for(const auto& [suffix,source]:variants){
                auto key=std::string(name.source);
                key.append(suffix);
                physical_[n++]={catalog.declare(key,name.format,stride),source,channel};
            }
        };
        for(unsigned i=0;i<physicsSources.size();++i)add(Channel(i),physicsSources[i]);
    }

    // A dormant optional provider must fail admission, before installing
    // the new scene. Unknown names remain open to other native providers
    // until all registrations are resolved during graph preparation.
    static bool validate(const wire::ComputePlan& plan,bool active,bool pad,bool fluid){
        bool previous=false;
        for(const auto& step:plan.steps){
            const auto* kernel=std::get_if<wire::ComputeKernel>(&step.value);
            if(!kernel)continue;
            for(const auto& port:kernel->ports){
                if(!port.publication)continue;
                const std::string_view source=port.publication->source;
                for(size_t i=0;i<physicsSources.size();++i){
                    const auto name=physicsSources[i].source;
                    if(!source.starts_with(name))continue;
                    const auto it=std::ranges::find(variants,source.substr(name.size()),&Variant::suffix);
                    if(it==variants.end())continue;
                    const auto channel=Channel(i);
                    if(!active||(channel==Channel::Pad&&!pad)||(channel==Channel::Fluid&&!fluid))
                        throw std::invalid_argument("Compute node "+kernel->name+" port "+port.name+
                            ": required physics channel is disabled ("+port.publication->source+
                            ", format "+port.publication->format+")");
                    previous|=it->source==PhysicsSource::Previous;
                    break;
                }
            }
        }
        return previous;
    }

    Plan compile(std::span<const Port> requested)const{
        Plan plan;
        for(const auto& port:requested){
            if(port==palette_)plan.palette=true;
            else if(port==morphs_)plan.morphs=true;
            else if(auto it=std::ranges::find(physical_,port,&Physical::port);it!=physical_.end())
                plan.physical.push_back(*it);
            // Other native sources publish directly into the same catalog.
        }
        return plan;
    }
    void publish(const gpu::Graph& graph,const Plan& plan,const PhysicsBindings& physics,
                 const animation::Receipt& pose,uint64_t display,gpu::Id joints,gpu::Id weights){
        if(pose.displayVersion!=display)throw std::logic_error("Stale animation publication");
        if(plan.palette)catalog.publish(graph,palette_,{joints,pose.version,pose.palette});
        if(plan.morphs)catalog.publish(graph,morphs_,{weights,pose.version,pose.morphs});
        for(const auto& input:plan.physical){
            auto sample=physics.get(input.source,input.channel);
            if(!sample&&input.source==PhysicsSource::Previous)
                sample=physics.get(PhysicsSource::Current,input.channel);
            if(!sample||sample->displayVersion!=display||sample->bufferBytes>UINT32_MAX)
                throw std::logic_error("Missing or invalid published sample");
            const auto& s=*sample;
            catalog.publish(graph,input.port,{s.id,{s.world,s.generation,s.sequence,s.revision},
                {uint32_t(s.firstByte),s.strideBytes,s.elementCount},s.statusByte,
                s.lowerSequence,s.displayVersion});
        }
    }
};
} // namespace studio::bridge
