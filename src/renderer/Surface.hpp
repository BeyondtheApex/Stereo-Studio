#pragma once
#include "Compiled.hpp"
#include "gpu/Device.hpp"

namespace studio::render::detail {
// Only a terminal output can be attached. Other outputs and allocations
// still follow the same resource graph and completion point.
struct SurfacePlan {
    Surface target{};
    uint32_t resource=UINT32_MAX,layers{};
    bool slices{};
    std::vector<Pass> work;
    std::vector<VkImageLayout> layouts;
    gpu::Id bind(gpu::Graph&,const char*,Image&);
    void compile(Device&,const Plan::Data&,Surface);
    void validate(Device&,const Destination&,std::span<const Input>)const;
    static void release(gpu::Graph&,gpu::Id,VkImageLayout);
    static void signals(QueueBatch&,const Destination&);
};
}
