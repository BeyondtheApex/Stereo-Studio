#pragma once
#include "Resources.hpp"
#include <optional>

namespace studio::gpu {

// Mutable only on the thread owning the resource pool. Publication follows
// a successful queue submission. Canceling leaves the prior version valid.
struct RayPublication {
    Producer contents{};
    bool recording{};
};
enum class RayGeometry { Fixed, Deforming, Compactable };
bool validTransform(const VkTransformMatrixKHR&)noexcept;

struct RayMesh {
    uint32_t count{},stride{},indices{}; // vertex count or AABB count
    bool opaque{true},bounds{};
};
struct RayRecords {
    // One bit per SBT record. A plan can address up to 64 hit groups.
    uint64_t triangles{UINT64_MAX},bounds{UINT64_MAX};
};
struct RayStreams {Binding positions;std::optional<Binding> indices;};
struct RayBudget {
    VkDeviceSize storage{VK_WHOLE_SIZE},scratch{VK_WHOLE_SIZE};
};

// One BLAS per distinct geometry range. A TLAS instance selects one BLAS
// and an affine transform. The submission lease covers the complete hierarchy.
class RayScene final {
    struct State;
    std::shared_ptr<State> state;
    explicit RayScene(std::shared_ptr<State> s):state(std::move(s)){}
    Id write(Graph&,std::span<const RayStreams>,std::span<const VkTransformMatrixKHR>,bool update,
             const RayScene* source=nullptr);
public:
    // Copy a submitted version for the receiving thread. Its immutable
    // backing cannot be overwritten while a copy or a GPU reader exists.
    class View {
        std::shared_ptr<const State> scene;
        explicit View(std::shared_ptr<const State> s):scene(std::move(s)){}
        friend class RayScene;
    public:
        View()=default;
        Producer publication()const noexcept;
        bool compatible(RayRecords)const noexcept;
        Id read(Graph&,Resources& consumer)const;
    };
    RayScene(Device&,Resources&,uint32_t vertexCount,uint32_t stride,
             std::span<const VkAccelerationStructureInstanceKHR>,RayGeometry=RayGeometry::Fixed);
    RayScene(Device&,Resources&,std::span<const RayMesh>,std::span<const VkAccelerationStructureInstanceKHR>,
             std::span<const uint32_t> meshIndices,RayGeometry=RayGeometry::Fixed,RayBudget={});
    RayScene(const RayScene&)=delete;
    RayScene& operator=(const RayScene&)=delete;
    // Position is the first float3 at the requested byte offset.
    // Rebuilding while a previous recording owns the storage is an error.
    Id build(Graph&,Binding positions);
    // Only for a previously built deforming stream with the same primitive
    // count, topology and active triangles. A new shape needs a new scene.
    Id update(Graph&,Binding positions);
    // AABB inputs contain two finite, ordered float3 corners at 8-byte
    // aligned offsets. The producer must preserve that invariant at runtime.
    // Index input is an immutable, prevalidated uint32 range retained by the
    // caller. A different topology requires a new hierarchy. Nonempty
    // transforms replace all instance matrices for
    // the recorded version only. A rejected recording preserves the old view.
    Id build(Graph&,std::span<const RayStreams>,std::span<const VkTransformMatrixKHR> transforms={});
    Id update(Graph&,std::span<const RayStreams>,std::span<const VkTransformMatrixKHR> transforms={});
    Id refit(Graph&,std::span<const VkTransformMatrixKHR> transforms);
    // Only for a retired Compactable build with fixed instance transforms.
    // Returns an independent immutable hierarchy, readable after submission.
    // The source remains valid on cancellation. No commands and a null result
    // if the aligned copy saves no storage or the two allocations exceed the
    // original peak storage budget or the supplied extra byte limit.
    std::unique_ptr<RayScene> compact(Graph&,VkDeviceSize extraBytes=VK_WHOLE_SIZE)const;
    // Multiple graphs may read a submitted version. Each pins the hierarchy
    // independently until its own completion, even if the owner is dropped.
    Id read(Graph&,Resources& consumer)const;
    View view()const;
    Producer publication()const noexcept;
    bool busy()const noexcept;
    VkDeviceSize storageBytes()const noexcept;
    VkDeviceSize scratchBytes()const noexcept;
    VkDeviceSize bottomBytes()const noexcept;
};
}
