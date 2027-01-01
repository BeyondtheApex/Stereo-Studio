#pragma once
#include "gpu/graph/Graph.hpp"
#include <array>
#include <memory>
#include <span>
#include <string_view>

namespace studio::gpu { class Resources; class TracePipeline; struct RaySupport; struct MeshSupport; }
namespace studio::gpu::compute {

using Groups=std::array<std::uint32_t,3>;

// Sparse set-zero metadata. Use::Sample declares a read-only texture
// (no sampler). Other image uses are storage. QueryAS declares a leased
// top-level acceleration structure. Remaining ports are SSBOs.
struct StorageImage {
    std::uint32_t binding{};
    VkFormat format{};
    VkImageViewType type=VK_IMAGE_VIEW_TYPE_2D;
};
// Verified by the package loader. The constructor consumes borrowed views immediately.
struct Module {
    std::span<const std::uint32_t> spirv;
    std::string_view entry;
    Groups workgroup{};
    std::span<const Use> bindings;
    std::uint32_t pushBytes{};
    std::span<const StorageImage> images{};
    const RaySupport* queries{}; // Only consumed while creating the pipeline.
};

class Pipeline final {
    struct State;
    std::shared_ptr<const State> state;
    friend class Dispatch;
    friend class FrameDispatch;
public:
    Pipeline(VkDevice,const VkPhysicalDeviceLimits&,const Module&,VkPipelineCache=VK_NULL_HANDLE);
    Groups groupsForElements(std::uint64_t elements) const;
};

// Share one validator per device at load time. Constructed Dispatch objects
// retain the internal kernel. The validator wrapper may then be released.
class IndirectValidator final {
    Pipeline kernel;
    friend class Dispatch;
public:
    IndirectValidator(VkDevice,const VkPhysicalDeviceLimits&,VkPipelineCache=VK_NULL_HANDLE);
};

// Descriptors for one node and one in-flight slot. The caller owns the
// device, resource leases and a Dispatch until its submission completes.
// Recording never submits, waits, updates descriptors or maps memory.
class Dispatch final {
    struct Bound;
    std::shared_ptr<Bound> bound;
    explicit Dispatch(std::shared_ptr<Bound> prepared):bound(std::move(prepared)){}
    friend class FrameDispatch;
    // Only trusted built-in validation kernels may bind an alignment prefix.
    friend class DrawGuard;
    Dispatch(const Pipeline&,const Graph&,std::span<const Binding>,
             std::span<const std::uint32_t>,Groups,VkDeviceSize prefix,Resources* owner=nullptr);
public:
    Dispatch(const Pipeline&,const Graph&,std::span<const Binding> buffers,
             std::span<const std::uint32_t> push,Groups direct,Resources* owner=nullptr);
    // Source is an initialized 12-byte Use::Indirect at an absolute
    // 4-byte aligned offset in a storage buffer. Checked is a dedicated
    // 16-byte Use::StorageWrite buffer with STORAGE_BUFFER|INDIRECT_BUFFER.
    // Its final word is a GPU status (0 valid, 1 rejected and zeroed).
    // Each declared ceiling must be positive and fit the device limits.
    // A GPU command may contain zero dimensions.
    // StorageWrite outputs of indirect kernels require prior initialization.
    Dispatch(const Pipeline&,const Graph&,std::span<const Binding> buffers,
             std::span<const std::uint32_t> push,const IndirectValidator&,
             Binding source,Binding checked,Groups maxGroups,Resources* owner=nullptr);

    // The same validator can feed a pipeline with a reflected descriptor
    // layout. The caller schedules this command before consuming bytes 0..11.
    // The same three dimensions describe a trace. Its independent per-axis
    // and total limits are checked against the selected tracing pipeline.
    static Dispatch validation(const Graph&,const IndirectValidator&,Binding source,
                               Binding checked,Groups maxGroups,Resources* owner=nullptr,
                               const TracePipeline* trace=nullptr,const MeshSupport* mesh=nullptr,bool task=false);

    // Only an owner-backed dispatch can update descriptors. Call after begin
    // for the same retired slot, before add. Returns Vulkan descriptor writes.
    std::uint32_t rebind(const Graph&,std::span<const Binding> fresh,Resources& owner);
    // CPU copy, consumed by vkCmdPushConstants during recording. Only the
    // original retired slot may edit a not-yet-scheduled dispatch.
    void constants(const Graph&,Resources&,std::span<const std::uint32_t>);
    // After Graph::reset pass fresh ids in descriptor order, followed by
    // source and checked when applicable. Physical ranges must still match.
    // A zero direct grid records no writes and cannot initialize an output.
    void add(Graph&,const char* name,std::span<const Binding> fresh={}) const;
};

// One direct SSBO dispatch per retired presentation slot. The enclosing
// frame owns the device, descriptor slot and buffer leases through GPU
// completion. Discard any earlier recording before reusing this slot.
class FrameDispatch final {
    struct State;
    std::shared_ptr<State> state;
public:
    explicit FrameDispatch(const Pipeline&);
    FrameDispatch(const FrameDispatch&)=delete;
    FrameDispatch& operator=(const FrameDispatch&)=delete;
    FrameDispatch(FrameDispatch&&)noexcept=default;
    FrameDispatch& operator=(FrameDispatch&&)noexcept=default;

    // Declare each real range once in uses. map lists one uses index per
    // descriptor. Missing streams can reuse a matching descriptor only if
    // the authored kernel suppresses access to those lanes. Skip an empty
    // grid at the call site. Returns the number of descriptor writes.
    std::uint32_t add(Graph&,const char* label,std::span<const Binding> uses,
                      std::span<const std::uint32_t> map,
                      std::span<const std::uint32_t> push,Groups direct);
};
} // namespace studio::gpu::compute
