#pragma once
#include "Graph.hpp"
#include "../DebugLabels.hpp"
#include <stdexcept>
#include <string>

namespace studio::gpu {
struct Compiled {
    std::vector<uint64_t> key;
    std::vector<Lifetime> lifetime;
    std::vector<Transition> transitions;
    std::vector<uint32_t> offsets;
    std::vector<VkImageLayout> initialLayouts,finalLayouts;
    std::vector<std::vector<ByteRange>> initialized;
    struct Input {uint32_t id;VkPipelineStageFlags2 stages;};
    std::vector<Input> inputs;
    uint64_t lastUse{};
    uint32_t coalesced{};
};
struct State {
    Queue queue{};
    uint64_t epoch{};
    VkCommandBuffer commands{};
    const DebugLabels* labels{};
    const char* activeLabel{};
    void beginLabel(const char* name)noexcept{
        VkDebugUtilsLabelEXT info{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT};
        info.pLabelName=activeLabel=name;
        labels->begin(commands,&info);
    }
    void endLabel()noexcept{
        labels->end(commands);
        activeLabel=nullptr;
    }
    // A recording may be split at explicitly authorized queue handoffs.
    // Only the last segment publishes the graph and consumes its returns.
    std::vector<VkCommandBuffer> prefixes;
    size_t accepted{};
    TimelinePoint partial{};
    TimelinePoint submission{};
    Stats stats{};
    std::vector<Task> tasks;
    std::vector<Binding> uses;
    std::vector<Resource> resources;
    // Layouts must be disjoint even for images with different handles.
    struct LayoutSpan {const VkImageLayout* begin;const VkImageLayout* end;};
    std::vector<LayoutSpan> layouts;
    // Recording-local resource indices. Never store a pointer into resources.
    std::vector<uint32_t> imageBuckets;
    std::vector<uint64_t> key;
    std::vector<Compiled> cache;
    Compiled* plan{};
    bool recorded=false,recording=false,failed=false,published=false;
    std::vector<VkImageMemoryBarrier2> images;
    std::vector<VkBufferMemoryBarrier2> buffers;
    std::vector<VkSemaphoreSubmitInfo> waits,signals;
    std::vector<const ExternalSlot*> returns;
    struct Claim {
        Graph** active;
        TimelinePoint* pending;
        bool* orphaned;
        uint64_t epoch;
    };
    std::vector<Claim> claims;
    // Sparse, recording-only references into attached pool slots. Their
    // deque entries stay put until a reset, submission or failed detach.
    struct Import {
        uint32_t index;
        const std::shared_ptr<const void>* pin;
    };
    std::vector<Import> imports;
    void mutableOnly()const{
        if(plan||failed)throw std::logic_error("Reset the GPU graph before changing a compiled or invalid stream");
    }
};
[[noreturn]]inline void fail(const char* label,const char* reason){
    throw std::invalid_argument(std::string("GPU graph '")+(label?label:"<unnamed>")+"' "+reason);
}
void compileSync(const Graph&,Compiled&,const Queue&);
void recordSync(State&,std::span<const PassRange>);
} // namespace studio::gpu
