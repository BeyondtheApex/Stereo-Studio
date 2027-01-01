#pragma once
#include "Compiled.hpp"
#include "gpu/Device.hpp"
#include "gpu/PipelineState.hpp"
#include "gpu/trace/Pipeline.hpp"

namespace studio::render {
struct Sampler final {
    VkDevice device{};
    VkSampler handle{};
    static std::shared_ptr<const Sampler> acquire(PipelineCache&,Sampling,Costs&);
    ~Sampler(){if(handle)vkDestroySampler(device,handle,nullptr);}
};
struct Pipeline final : gpu::PipelineState {
    Device& device;
    std::unique_ptr<gpu::TracePipeline> trace;
    explicit Pipeline(Device& d):PipelineState(d.dev),device(d){}
    static std::shared_ptr<const Pipeline> acquire(PipelineCache&,const Plan::Data&,const Pass&,Costs&);
    void start(VkCommandBuffer,VkDescriptorSet,const Pass&)const;
    using PipelineState::start;
private:
    void build(const Plan::Data&,const Pass&);
};
}
