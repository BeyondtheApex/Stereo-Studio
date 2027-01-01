#pragma once
#include "../graph/Resources.hpp"
#include <array>

namespace studio::gpu {
// One ray-generation record, followed by one or more miss records and
// hit groups, then callable records. Each hit starts with a closest stage,
// optionally followed by any-hit and intersection. The binding layout belongs
// to the caller, exactly
// as for compute and graphics. The graph pins the SBT and pipeline together.
class TracePipeline {
    struct Storage;
    std::shared_ptr<Storage> data;
public:
    using Extent=std::array<uint32_t,3>;
    TracePipeline(Device&,VkPipelineLayout,std::span<const VkPipelineShaderStageCreateInfo>,
                  uint32_t recursion=1,bool dynamicStack=false);
    VkPipeline handle()const noexcept;
    VkDeviceSize tableBytes()const noexcept;
    uint32_t stackBytes()const noexcept;
    Binding table(Graph&,Resources&)const;
    static void validate(const Device&,Extent maximum);
    void validate(Extent maximum)const;
    // Indirect dimensions must be prevalidated or produced by the graph's
    // bounds-checking compute pass. Keep the actual command in device memory.
    VkDeviceAddress address(const Graph&,Binding checked)const;
    void trace(VkCommandBuffer,Extent,VkDeviceAddress indirect=0)const;
};
}
