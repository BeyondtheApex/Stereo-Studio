#pragma once
#include "gpu/Device.hpp"
#include "gpu/graph/Outputs.hpp"
#include <glm/glm.hpp>

namespace studio {
// Predictions describe the image for this frame. Neither the view order
// nor how the host obtained this sample is tied to a display runtime.
struct PredictedViews {
    std::span<const glm::mat4> vp;
    std::span<const glm::vec3> eyes;
    float nearPlane{},farPlane{};
    int64_t predictedTimeNs{};
};
struct AcquiredOutput {
    Image* image{};
    uint64_t version{};
    std::optional<PredictedViews> projections;
    VkSemaphore ready{},complete{}; // binary, owned by the endpoint
    VkPipelineStageFlags2 waitStages=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    // Undefined leaves the image at its last declared graph use.
    VkImageLayout finalLayout=VK_IMAGE_LAYOUT_UNDEFINED;
};
struct OutputReceipt {
    gpu::TimelinePoint point;
    uint64_t version;
    uint32_t slot;
};
struct OutputChange {
    enum State {Current,Unavailable,Replace} state=Current;
    VkExtent2D extent{};
    VkImageUsageFlags usage{};
    VkFormat format{};
};
// One native dispatch per endpoint operation, never per draw. Probe is
// read-only with respect to a live swapchain. Rejected negotiations do not
// call replace. After a successful acquire, exactly one of abandon or
// submitted owns the receipt, including on exceptions and skipped frames.
struct OutputOps {
    OutputChange (*probe)(void*,bool optional){};
    bool (*replace)(void*){};
    bool (*acquire)(void*,uint32_t slot,bool optional,AcquiredOutput&){};
    bool (*current)(void*,const AcquiredOutput&){};
    VkResult (*abandon)(void*)noexcept{};
    void (*submitted)(void*,OutputReceipt)noexcept{};
    void (*present)(void*){};
    VkResult (*finish)(void*,bool wait)noexcept{};
};
struct OutputAdapter {
    gpu::outputs::Endpoint target;
    // Operations and owner must outlive the renderer or successful detach.
    // Without acquire, prepare() receives this entry from the caller instead.
    const OutputOps* ops{};
    void* owner{};
    bool optional{};
    // Reusing an image before slot retirement requires an independent
    // acquisition protocol, e.g. an acquire semaphore or a compositor wait.
    bool synchronizedReuse{};
};
} // namespace studio
