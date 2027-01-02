#pragma once
#include "PassSet.hpp"
#include "../RenderPass.h"
#include "gpu/Device.hpp"

namespace studio::render::modules {
StudioRenderPort describePort(Device&,const Plan::Data&,const wire::RenderPassPort&);
bool enabled(const Device&,std::string_view);
bool samePort(const StudioRenderPort&,const StudioRenderPort&);
class SubmitSet final {
    struct Node;
    struct Commands {
        VkCommandBuffer prefix{},cancel{},next{};
        uint64_t receipt{};
    };
    Device& device;
    PassCosts& stats;
    std::vector<std::unique_ptr<Node>> nodes;
    struct Range {uint32_t first{},end{};};
    std::vector<Range> byStep,groups;
    std::vector<VkSemaphoreSubmitInfo> readySignals,returnedWaits;
    std::vector<Commands> commands;
    VkCommandPool recovery{};
    uint32_t slot{};
    std::span<Commands> frame(uint32_t);
public:
    SubmitSet(Device&,const Plan::Data&,uint32_t,PassCosts&,Activation&,const SubmitSet*);
    ~SubmitSet();
    void mount(gpu::Resources&,std::span<const gpu::Resources::Index>);
    void allocate(uint32_t,VkCommandPool,VkCommandBuffer);
    void add(uint32_t,gpu::Graph&,std::span<const gpu::Id>,uint32_t,const Sample&);
    VkCommandBuffer begin(uint32_t,const VkCommandBufferBeginInfo&);
    void submit(QueueBatch&,gpu::TimelinePoint&);
    void complete(gpu::TimelinePoint)noexcept;
    bool available()const noexcept;
    bool quiescent()const noexcept;
    void reset(std::string_view instance={},std::string_view view={});
    bool timing(uint32_t,double&)const;
};
}
