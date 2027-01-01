#pragma once
#include "gpu/graph/Graph.hpp"
#include "runtime/resources/Simulation.hpp"
#include <array>
#include <stdexcept>
#include <string>

namespace studio::bridge {

// The same native buffer and completion metadata serve a direct session
// input and the application graph. The caller retains the associated lease.
struct SolverBuffer {
    gpu::BufferView view;
    gpu::Producer producer;
    resources::Version version;
};
inline SolverBuffer solverBuffer(const PhysicsSample& sample,size_t channel,const char* name){
    const auto& v=sample.buffers.at(channel);
    if(!v.buffer||!v.bytes||!v.usage)
        throw std::invalid_argument(std::string(name)+": missing physics channel");
    resources::Version id{sample.world,sample.state.generation,sample.sequence};
    return {{v.buffer,v.offset,v.bytes,v.usage},
        {{sample.device,sample.queue,sample.queueFamily},{v.stages,v.access},
         id.sequence,id.world,id.generation,sample.ready},id};
}

// Only the sampling stage can attach graph resources to a pair.
// Equal-sized channels from a second world may coexist in this recording.
// A reader can share these ids but cannot replace one output independently.
class PhysicsPresentation final {
    friend class SamplePass;
    friend class PhysicsBindings;
    std::array<gpu::Id,PhysicsSample::Count> channels_{};
    const gpu::Graph* graph_{};
    uint64_t epoch_{},world_{},lower_{},upper_{},revision_{};
    uint32_t groups_{},updates_{};
public:
    uint32_t groups() const noexcept{return groups_;}
    uint32_t descriptorUpdates() const noexcept{return updates_;}
    gpu::Id at(size_t index) const {return channels_.at(index);}
    gpu::Id operator[](size_t index) const noexcept{return channels_[index];}
};

// One importer per published sample in a single graph recording. The frame's
// Prepared object and then the completion fence retain the actual read lease.
// This object owns neither the world nor the driver allocation. Publication
// precedes this graph's submission. A peer queue supplies its release point. A second consumer must reuse the original resource.
class PhysicsImports final {
public:
    PhysicsImports(gpu::Graph& graph,const PhysicsRead& lease) noexcept:
        graph_(graph),epoch_(graph.generation()),lease_(lease),version_(resources::publication(lease).version){}
    PhysicsImports(gpu::Graph&,PhysicsRead&&)=delete;
    PhysicsImports(const PhysicsImports&)=delete;
    PhysicsImports& operator=(const PhysicsImports&)=delete;

    static bool compatible(gpu::Queue consumer,const PhysicsSample& sample)noexcept{
        const gpu::Queue producer{sample.device,sample.queue,sample.queueFamily};
        if(!consumer.admits(producer))return false;
        for(const auto& b:sample.buffers)if(b.buffer&&
           !consumer.acceptsProducer(producer,sample.ready,{b.stages,b.access}))return false;
        return true;
    }
    const gpu::Graph& graph() const noexcept{return graph_;}
    bool available() const {
        if(!version_&&!lease_)return false;
        (void)read();
        return true;
    }
    const PhysicsRead& read() const {
        if(graph_.generation()!=epoch_)throw std::logic_error("Physics import uses a stale graph");
        if(!version_ || resources::publication(lease_).version!=version_)
            throw std::logic_error("Missing or replaced physics publication");
        return lease_;
    }
    gpu::Id channel(const char* name,uint32_t index){
        const auto& sample=*read();
        auto& id=ids_.at(index);
        if(id){
            // Resource validation also rejects an importer retained across reset.
            (void)graph_.resource(id);
            return id;
        }
        const auto buffer=solverBuffer(sample,index,name);
        id=graph_.external(name,buffer.view,buffer.producer);
        return id;
    }
    gpu::Id channel(const char* name,uint32_t index,gpu::BufferView expected){
        const auto& v=read()->buffers.at(index);
        if(v.buffer!=expected.handle || v.offset!=expected.offset || v.bytes!=expected.bytes)
            throw std::invalid_argument(std::string(name)+": published physics buffer range mismatch");
        return channel(name,index);
    }
private:
    gpu::Graph& graph_;
    const uint64_t epoch_;
    const PhysicsRead& lease_;
    const resources::Version version_;
    std::array<gpu::Id,PhysicsSample::Count> ids_{};
};
}
