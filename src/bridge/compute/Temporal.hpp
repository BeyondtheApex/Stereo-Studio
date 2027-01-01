#pragma once
#include "Asset.hpp"
#include "gpu/compute/Pipeline.hpp"
#include <vector>

namespace studio::gpu::compute {

// Record identities and endpoint continuity belong to the publisher. The
// dispatch layer needs only graph handles, logical record counts and phase.
struct StreamPair {
    Id previous,current,output;
    uint32_t records{};
};
struct TemporalWork {
    uint32_t groups{},descriptors{};
};
class Temporal final {
    struct Slot {
        FrameDispatch dispatch;
        std::vector<uint32_t> words,map;
        std::vector<Binding> uses;
        Slot(const Pipeline&,const wire::TemporalKernel&);
    };
    std::shared_ptr<const TemporalAsset> asset;
    Pipeline pipeline;
    std::vector<Slot> slots;
public:
    Temporal(VkDevice,const VkPhysicalDeviceLimits&,std::shared_ptr<const TemporalAsset>,uint32_t frames);
    // The calling frame slot must be retired. Empty streams issue no work.
    TemporalWork add(Graph&,uint32_t slot,float phase,std::span<const StreamPair>);
};
} // namespace studio::gpu::compute
