#pragma once
#include "contracts/generated/Outputs.hpp"
#include <vulkan/vulkan.h>
#include <cstdint>
#include <span>
#include <optional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace studio::gpu::outputs {

inline constexpr uint32_t none=~0u;

// Runtime endpoints come from the adapter that owns acquisition, release and
// presentation. Projection order is independent of the shader's ViewIndex.
struct Endpoint {
    std::string_view name;
    wire::TargetKind kind;
    VkExtent2D extent;
    VkFormat format;
    wire::TargetColor color;
    uint32_t layers;
    VkImageUsageFlags usage;
    std::span<const uint32_t> projections{};
};
struct Capabilities {
    VkExtent2D extent{},maxExtent{};
    uint32_t maxLayers{},multiviewWidth{},shaderWidth{};
    uint32_t cameraViews{},xrViews{};
    VkSampleCountFlags sampleCounts{};
    uint32_t samples{};
    std::span<const Endpoint> endpoints;
    bool linearEncoder{}; // The player accepts internal linear targets.
};

// All names are resolved once at load. The record path uses dense indices.
// Indices in a batch address the logical view vector of its parent pipeline.
struct Location { uint32_t batch=none,lane=none; };
struct View {
    std::string name;
    wire::ViewSource source;
    uint32_t index=none;
    Location where,previous;
    std::optional<wire::Camera> camera; // Immutable authored camera, also part of temporal identity.
};
struct Batch {
    uint32_t pipeline;
    uint32_t mask;               // zero for a non-Multiview draw
    std::vector<uint32_t> views; // position is physical ViewIndex
};
struct Schedule {
    wire::RenderClock clock=wire::RenderClock::Display;
    wire::SnapshotPolicy snapshot=wire::SnapshotPolicy::Current;
    double intervalSeconds{};
    std::string event;
    uint32_t budgetUs{};
    bool operator==(const Schedule&)const=default;
};
struct MaterialRead {
    std::string object;
    wire::MaterialPlane plane;
    Location source;
};
struct Pipeline {
    std::string name;
    VkExtent2D extent{};
    VkSampleCountFlagBits samples{};
    Schedule schedule;
    std::vector<View> views;
    std::vector<uint32_t> batches;
    std::vector<uint32_t> after;
    bool needsDisplay{},needsLinear{},needsDepth{};
    std::vector<MaterialRead> materials;
    std::vector<uint32_t> sampledBatches; // One graph read per producer array, including all referenced lanes.
};
struct Route {
    uint32_t pipeline,view;      // logical producer
    Location source;             // physical batch and layer
    wire::ImageStage stage;
    uint32_t layer;              // destination layer
    VkRect2D read,write;
    VkExtent2D sourceExtent{};
    VkViewport viewport{}; // viewport and destination scissor map a cropped source
};
enum class Transfer : uint8_t { Alias,Copy,Blit,Draw };
struct Target {
    std::string name;
    wire::TargetKind kind;
    VkExtent2D extent{};
    VkFormat format{};
    wire::TargetColor color;
    uint32_t layers{};
    VkImageUsageFlags usage{};
    std::vector<Route> routes;
    Transfer transfer{};
    uint32_t adapter=none;
    uint32_t stream=none; // Local writer index. Explicit adapters always stay external.
    uint32_t aliasBatch=none;
    uint32_t drawMask{};  // acquired layers can share the original producer's ViewIndex
    bool clear{};
    // A plane with no independent consumer, clock or mutable routing.
    std::shared_ptr<const Target> depth;
};
// One bit per logical pipeline (the OutputPlan contract permits 64).
// Targets may fan out, so a mask is indexed by producer, never by endpoint.
using Demand=uint64_t;
constexpr Demand bit(uint32_t pipeline)noexcept{return Demand{1}<<pipeline;}
struct Stream {
    uint32_t target{};
    Demand demand{}; // complete current dependencies, including material reads
    double frequencyHz{};
    uint32_t frozen=none;
    std::string event; // The application binds this immutable name to a trigger.
};
struct Plan {
    std::vector<Pipeline> pipelines;
    using Phase=std::vector<uint32_t>;
    using Phases=std::vector<Phase>;
    Phases phases; // physical batches grouped by predecessor depth
    std::vector<Batch> batches;
    std::vector<Target> targets;
    std::vector<uint32_t> materialImages; // Producer arrays requiring descriptor sets.
    std::vector<Stream> streams;
    Demand foreground=~Demand{},all=~Demand{},frozen{},predicted{};
    bool canFreeze(const Target&)const noexcept;
    bool runnable()const noexcept;
    // The caller owns the reusable selection. Recording independent frames
    // does not mutate the plan or enumerate subsets of the stream set.
    std::span<const Phase> active(Demand,Phases& scratch)const;
    const Schedule& schedule(const Stream& stream)const noexcept{
        return pipelines[targets[stream.target].routes.front().pipeline].schedule;
    }
};

VkFormat format(wire::ImageStage);
wire::TargetColor color(wire::ImageStage);
bool same(VkExtent2D a,VkExtent2D b) noexcept;
Plan compile(const wire::OutputPlan&,const Capabilities&,const Plan* previous=nullptr);

} // namespace studio::gpu::outputs
