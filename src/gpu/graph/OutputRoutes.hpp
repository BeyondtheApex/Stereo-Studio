#pragma once
#include "Graph.hpp"
#include "Outputs.hpp"

namespace studio::gpu::outputs {

struct BatchImages {
    Id display,linear,depth;
    Id stage(wire::ImageStage)const;
};
struct OutputMetrics {
    uint64_t copies{},blits{},clears{},aliases{},drawPasses{},draws{};
    uint64_t copyBytes{},blitInputBytes{},blitOutputBytes{},clearBytes{};
};

// One instance per output. Keep it at a stable address until Graph::record
// returns. Scratch capacity persists, but each run binds the new frame's ids.
// A host-supplied draw is required for an acquired presentation attachment.
class Routes {
    std::vector<Binding> bindings;
    std::vector<VkImage> sources;
    VkImage destination{};
    void record(VkCommandBuffer,const Target&)const;
public:
    // Unallocated aliases borrow a producer image. A native sink may consume
    // the returned id by declaring more GPU work on the same graph.
    Id schedule(Graph&,const Target&,std::span<const BatchImages>,Id dst,OutputMetrics&,Record draw={});
};

} // namespace studio::gpu::outputs
