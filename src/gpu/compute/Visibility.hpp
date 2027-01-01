#pragma once
#include "Pipeline.hpp"
#include <optional>

namespace studio::gpu::compute {

struct VisibilityLimits {
    std::uint32_t count{};    // Active source records. Zero is valid.
    std::uint32_t capacity{}; // Maximum visible records, at least one.
    std::uint32_t views{};    // Number of frusta, 1..32.
    std::uint32_t vertices{};
    std::uint32_t firstVertex{};
    std::optional<float> uniformRadius; // Replace the fourth component of each input.
};

struct VisibilityStorage {
    VkDeviceSize spheres,planes,masks,blocks,visible,command,status;
};
VisibilityStorage visibilityStorage(const VisibilityLimits&);

// All ranges refer to storage buffers. For count zero the sphere and mask
// views still name one allocated word/record but the shader loads no sphere.
// Use StorageRead for spheres and planes, StorageWrite for every other field.
struct VisibilityBindings {
    Binding spheres; // float4 center.xyz, radius
    Binding planes;  // six inward-facing float4 planes for each view
    Binding masks;   // one uint per source record
    Binding blocks;  // one uint4 per 64 records, at least one
    Binding visible; // uint2(sourceIndex,viewMask) in original source order
    Binding command; // VkDrawIndirectCommand in a 16-byte SSBO
    Binding status;  // overflow or malformed input flags, one uint
};

class VisibilityKernels final {
    Pipeline classify,prefix,scatter;
    friend class Visibility;
public:
    VisibilityKernels(VkDevice,const VkPhysicalDeviceLimits&,VkPipelineCache=VK_NULL_HANDLE);
};

class Visibility final {
    struct State;
    std::shared_ptr<const State> state;
public:
    Visibility(const VisibilityKernels&,const Graph&,const VisibilityBindings&,const VisibilityLimits&);
    // After Graph::reset provide the new ids for the identical physical views.
    // The produced command is a source for DrawGuard. No host count is exposed.
    void add(Graph&)const;
    void add(Graph&,const VisibilityBindings&)const;
};
} // namespace studio::gpu::compute
