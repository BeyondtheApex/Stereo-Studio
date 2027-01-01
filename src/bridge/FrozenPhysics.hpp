#pragma once
#include "PhysicsBindings.hpp"
#include "gpu/graph/Resources.hpp"
#include <initializer_list>

namespace studio::bridge {

// For a slow consumer only. Its resource pool, graph and fences are supplied
// by the existing job owner. Give the capture an independent, bounded pool
// lifetime. In-frame consumers continue to share PhysicsBindings directly.
// Capture keeps no leases. As for a draw, the submitter retains the inputs
// and any interpolated slot through the fence for the initial copy.
class FrozenPhysics final {
    using Channel=PhysicsSample::Buffer;
    struct Entry {
        gpu::Resources::Index index{};
        VkDeviceSize bytes{};
        PhysicsBinding metadata{};
    };
    gpu::Resources& pool_;
    std::array<Entry,Channel::Count> entries_{};
    const uint64_t world_,generation_;
    uint64_t recording_{};
public:
    static constexpr auto usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|
                                VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    // An empty selection means all channels present in this world.
    // Declare only on the cold path, before Resources::begin.
    FrozenPhysics(gpu::Resources& pool,const PhysicsSample& shape,std::initializer_list<Channel> selected={})
        :pool_(pool),world_(shape.world),generation_(shape.state.generation) {
        auto select=[&](Channel i){
            if(i>=Channel::Count || entries_[i].bytes)throw std::invalid_argument("Invalid frozen physics channel");
            const auto& v=shape.buffers[i];
            if(!v.buffer || !v.bytes)throw std::invalid_argument("Missing frozen physics channel");
            if(!(v.usage&VK_BUFFER_USAGE_TRANSFER_SRC_BIT))
                throw std::invalid_argument("Physical channel cannot be frozen without TRANSFER_SRC");
            entries_[i].bytes=v.bytes;
        };
        if(selected.size())for(auto i:selected)select(i);
        else for(unsigned i=0;i<Channel::Count;++i)if(shape.buffers[i].buffer)select(Channel(i));
        bool any=false;
        for(auto& entry:entries_)if(entry.bytes){
            entry.index=pool_.buffer(entry.bytes,usage,gpu::Owner::Static,"Frozen physics");
            any=true;
        }
        if(!any)throw std::invalid_argument("Empty physical capture");
    }
    FrozenPhysics(const FrozenPhysics&)=delete;
    FrozenPhysics& operator=(const FrozenPhysics&)=delete;

    // A cancelled recording may retry on a fresh graph epoch. Once submitted
    // the allocation is immutable and may serve any number of graph readers.
    // On failure call Resources::cancel, as for any failed graph recording.
    void capture(const PhysicsBindings& input,PhysicsSource source){
        const auto& graph=input.graph();
        if(recording_==graph.generation())throw std::logic_error("Repeated physical capture");
        std::array<PhysicsBinding,Channel::Count> pending{};
        for(unsigned i=0;i<Channel::Count;++i)if(const auto& e=entries_[i];e.bytes){
            if(!pool_.needsInitialization(e.index))throw std::logic_error("Frozen physics already published");
            const auto b=input.get(source,Channel(i));
            if(!b || b->world!=world_ || b->generation!=generation_ || b->bufferBytes!=e.bytes)
                throw std::invalid_argument("Wrong physical capture source");
            if(!(graph.resource(b->id).buffer.usage&VK_BUFFER_USAGE_TRANSFER_SRC_BIT))
                throw std::invalid_argument("Physical capture needs a TRANSFER_SRC view");
            pending[i]=*b;
        }
        for(unsigned i=0;i<Channel::Count;++i)if(auto& e=entries_[i];e.bytes){
            pool_.copy(pending[i].id,pool_.bind(e.index),e.bytes);
            e.metadata=pending[i];
            e.metadata.id={}; // imported ids never escape their graph
        }
        recording_=graph.generation();
    }

    // Call only after delivery or explicit cancellation of every reader.
    // Retire all submissions first. Keep the allocations for the next request
    // with this shape. The old metadata must never identify the next copy.
    void recycle(){
        if(!recording_)throw std::logic_error("No physical capture to recycle");
        std::array<gpu::Resources::Index,Channel::Count> buffers{};
        size_t count=0;
        for(const auto& entry:entries_)if(entry.bytes)buffers[count++]=entry.index;
        pool_.recycleStatic({buffers.data(),count});
        recording_=0;
        for(auto& entry:entries_)entry.metadata={};
    }

    std::optional<PhysicsBinding> get(Channel channel) const {
        const auto& entry=entries_.at(channel);
        if(!entry.bytes)return {};
        if(!recording_ || pool_.needsInitialization(entry.index))
            throw std::logic_error("Unsubmitted physical capture");
        auto result=entry.metadata;
        result.id=pool_.bind(entry.index);
        return result;
    }
};
} // namespace studio::bridge
