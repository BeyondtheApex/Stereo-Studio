#pragma once
#include "PhysicsImports.hpp"
#include "gpu/Device.hpp"
#include "bridge/compute/Temporal.hpp"
#include <array>
#include <vector>

namespace studio::bridge {

// Lower named time-series inputs once, before scene activation. This adapter
// authenticates the samples and retains slot-local storage. No sampling math
// or shader-specific entry points live here.
class SamplePass final {
    using Channel=PhysicsSample::Buffer;
    struct Stream {
        Channel channel;
        uint32_t prefix;
        const char* label;
    };
    struct Slot {
        std::array<Buffer,PhysicsSample::Count> outputs;
        std::array<uint32_t,PhysicsSample::Count> records{};
        uint64_t world{},sequence{},revision{};
        float phase{};
    };
    Device& vk;
    std::vector<Stream> streams;
    std::vector<Slot> slots;
    gpu::compute::Temporal kernel;
    static std::vector<Stream> resolve(const gpu::compute::TemporalAsset&);
public:
    SamplePass(Device&,uint32_t slots,std::shared_ptr<const gpu::compute::TemporalAsset>);
    SamplePass(const SamplePass&)=delete;
    SamplePass& operator=(const SamplePass&)=delete;
    void prepare(uint32_t slot,const PhysicsRead& previous,const PhysicsRead& current,
                 float fraction,PhysicsState& presentation);
    PhysicsPresentation schedule(gpu::Graph&,uint32_t slot,PhysicsImports& previous,PhysicsImports& current);
};
} // namespace studio::bridge
