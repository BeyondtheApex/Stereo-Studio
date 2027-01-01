#pragma once
#include "gpu/Device.hpp"
#include "renderer/Command.hpp"
#include "gpu/graph/Graph.hpp"
#include "runtime/Exposure.hpp"

namespace studio {
// Owned by one submission slot. The accumulator itself lives on the GPU
// across any number of draws, and only completed images cross the bus.
struct ExposureRead {
    Buffer color,depth;
    VkDeviceSize colorBytes{},depthBytes{};
    CaptureVulkanDepth projection{};
    VkExtent2D extent{};
    uint32_t layers{};
    void submit(Capture&,const CaptureFrame&);
};
class ExposurePass {
    struct Scratch {
        Image sum,depth;
        CaptureVulkanDepth projection{};
    };
    Device& vk;
    VkExtent2D size{};
    bool z{};
    uint32_t layers{};
    render::KernelRef pipeline;
    std::vector<Scratch> scratch;
    Image linear;
    VkDeviceSize bytesPerSlot{},budget{};
    void grow();
public:
    explicit ExposurePass(Device& d):vk(d){}
    ExposurePass(const ExposurePass&)=delete;
    void init(render::PipelineCache&,const std::filesystem::path&,VkExtent2D,bool depth,uint32_t layerCount);
    uint64_t schedule(std::span<const ExposureOp>,gpu::Graph&,render::Recorder&,
        gpu::Id radiance,Image& hdr,gpu::Id zImage,Image* depth,CaptureVulkanDepth projection,
        std::span<ExposureRead>);
};
} // namespace studio
