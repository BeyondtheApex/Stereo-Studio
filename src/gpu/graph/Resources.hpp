#pragma once
#include "Graph.hpp"
#include "../Timeline.hpp"
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string_view>

namespace studio { struct Device; }
namespace studio::gpu {
struct RayPublication;

// Native physical parameters only. The authoring compiler resolves names,
// strides, element counts, source types and sizes before declaring allocations.
struct ResourceStats {
    uint64_t allocations{},reuses{},growths{},allocatedBytes{},peakBytes{};
    uint64_t uploadBytes{},copiedBytes{},filledBytes{},readbackBytes{};
    uint64_t views{},viewHits{},blitPixels{},resolvePixels{};
    uint64_t migrations{},migratedBytes{}; // Included in growths and copiedBytes.
};
// Collected explicitly, across the entire device allocator.
struct AllocatorStats {
    uint64_t blocks{},allocations{},blockBytes{},allocationBytes{};
};
// Integer texel coordinates in one mip. Zero extent means the remainder.
struct ImageRegion {
    Id resource;
    uint32_t mip{},firstLayer{},layers{VK_REMAINING_ARRAY_LAYERS};
    VkOffset2D offset{};
    VkExtent2D extent{};
    uint32_t z{},depth{}; // 3D texels, zero depth means remainder of this mip.
};
struct ImageScope;
// A restricted immutable sample port, already transitioned for shader reads
// by a submission to this device's queue. The entire view is borrowed. Other
// subresources and layout transitions stay private to the producer.
struct SampledImage {
    VkImage image{};
    VkImageView view{};
    VkImageViewType type{};
    VkFormat format{};
    VkExtent2D extent{};
    VkImageAspectFlags aspect{};
    uint32_t layers{},samples{},mips{1};
    ImageShape shape{};
    // Pool-created publications may expose subviews of this exact range.
    // A manually borrowed handle only permits its original view.
    std::shared_ptr<const ImageScope> scope{};
    // Physical mip zero maps to this level of the declared streamed port.
    uint32_t firstMip{};
};
struct ReadTicket {
    uint32_t slot{},entry{};
    uint64_t generation{};
    // Multiple pools can share one graph, generation and completion point.
    uint64_t allocation{};
};
// Pool-side accounting for requests not yet consumed by a graph. This includes
// the upper bound for allocations still queued in a background executor.
struct GrowthStats {
    VkDeviceSize reservedBytes{};
    uint32_t queued{},allocating{},ready{},canceling{};
};

// Move directly into Jobs::trySubmit. No queue work or graph state is touched
// by the worker. Poll the job ticket, then consume the returned Growth once.
class Growth final {
    friend class Resources;
    struct State;
    std::shared_ptr<State> state;
    explicit Growth(std::shared_ptr<State>);
public:
    Growth(const Growth&)=delete;
    Growth& operator=(const Growth&)=delete;
    Growth(Growth&&)noexcept=default;
    Growth& operator=(Growth&&)noexcept;
    ~Growth();
    uint64_t generation()const noexcept;
    uint64_t allocationNanos()const noexcept;
    bool ready()const noexcept;
    Growth operator()(std::stop_token stop);
};
class Resources final {
public:
    using Index=uint32_t;
    explicit Resources(Device&,uint32_t slots);
    Resources(Device&,uint32_t slots,Queue owner);
    ~Resources();
    Resources(const Resources&)=delete;
    Resources& operator=(const Resources&)=delete;

    // Set before creating storage. Borrowed inputs retain their owner's name.
    void enableDebugNames();
    // Declaration and capacity changes happen outside recording. The pool
    // copies diagnostics. A returned index remains stable over capacity growth.
    Index buffer(VkDeviceSize bytes,VkBufferUsageFlags usage,Owner owner=Owner::Slot,
                 std::string_view name={});
    Index image(VkExtent2D,VkFormat,VkImageUsageFlags,uint32_t layers=1,uint32_t mips=1,
                VkSampleCountFlagBits samples=VK_SAMPLE_COUNT_1_BIT,Owner owner=Owner::Slot,
                std::string_view name={},ImageShape shape={});
    bool grow(Index,VkDeviceSize bytes);
    // Explicitly grow an allocated persistent/history buffer. Call after
    // begin, before bind. Both transfer usages must already be present.
    // Its index is stable. Only initialized ranges migrate; cancel rolls back.
    Id migrate(Index,VkDeviceSize bytes);
    // Request from the owner before binding. The cap includes live pool
    // allocations plus all pending reservations until migration retirement.
    // Driver heap blocks and allocations outside this pool are not included.
    // A newer accepted request supersedes the old one for this index.
    Growth requestGrowth(Index,VkDeviceSize bytes,VkDeviceSize peakLimit);
    void cancelGrowth(Index);
    GrowthStats pendingGrowth()const noexcept;
    Id migrate(Growth&&);

    // Invoke after Graph::reset. Reusing a pending slot never blocks.
    // Every pool must call submitted or cancel before the next recording.
    // Losing the graph first permits final retirement but prevents reuse
    // because persistent layouts and initialization cannot be reconstructed.
    void begin(Graph&,uint32_t slot,TimelinePoint retired={});
    uint32_t activeSlot(const Graph&)const;
    Id bind(Index);
    // Opt in before the first bind. A reader owns only the allocation and
    // its views, never the publishing pool or any of its upstream inputs.
    void allowPublication(Index,bool subviews=true);
    // Pre-imported dedicated memory. The pool borrows handles and owns
    // views. A publication carries the import lease beyond the executor.
    struct Mounted {
        VkDevice device{};
        VkBuffer buffer{};
        VkImage image{};
        VkDeviceSize size{};
        uint32_t usage{};
        VkFormat format{};
        VkExtent2D extent{};
        uint32_t layers{};
        std::shared_ptr<const void> lease;
    };
    void mount(Index,std::span<const Mounted> slots);
    // A valid prefix may already reference staging data and source pins.
    // Drop its output state but retire allocations at their actual use.
    void abandonPrefix(TimelinePoint lastUse);
    bool pinned(uint32_t slot)const;
    std::shared_ptr<const void> retainOutput(Index,uint32_t slot)const;
    bool needsInitialization(Index)const;
    // End the published lifetime of these immutable buffers, retaining their
    // allocations. No recording or submitted slot may remain. New data must
    // again be initialized by one complete transfer before it can be read.
    void recycleStatic(std::span<const Index> buffers);
    // Repeated requests for the exact same version, range and lease
    // (control block and address) share one graph Id. Each acquiring pool
    // holds one pin in its own slot until cancel or consumer retirement.
    // The native lease retains the local buffer, any imported slot and
    // all timelines. OS handles are consumed before graph admission.
    Id external(BufferView,Producer,std::shared_ptr<const void> lease,std::string_view name={});
    // Several independent indices may point at the same allocation. Keep
    // each index alive even when identical graph imports are coalesced.
    Id sampled(SampledImage,Producer,std::shared_ptr<const void> lease,std::string_view name={},
               const std::shared_ptr<const void>& indexLease={});
    // Query once. If pending or superseded, return nullopt without touching
    // the graph. A dedicated external slot may only be read at its exact
    // value. Other producer timelines can cover many independent ranges.
    // The caller retains the producer bytes and signal through completion.
    // An accepted lease pins both through the consumer's completion point or cancel.
    // Polling chooses a version. The graph still installs the device wait
    // on that version if it is read from a different admitted queue.
    std::optional<Id> tryExternal(BufferView,Producer,TimelinePoint,
                                  const std::shared_ptr<const void>& lease,std::string_view name={},
                                  uint64_t* observed=nullptr);
    // The owning command buffer and graph must be submitted together in
    // QueueBatch. A later, unrelated point from the same queue is rejected.
    void submitted(TimelinePoint);
    bool retire(uint32_t slot);
    // Discard unsubmitted work. After a successful submit, claim the
    // recorded completion point instead so deferred readers remain pinned.
    void cancel();

    // Operations declare ordinary graph nodes. All offsets are relative to
    // the supplied id. The upload source can be destroyed on return.
    void upload(Id dst,std::span<const std::byte> data,VkDeviceSize offset=0);
    void fill(Id dst,uint32_t value=0,VkDeviceSize offset=0,VkDeviceSize bytes=VK_WHOLE_SIZE);
    void copy(Id src,Id dst,VkDeviceSize bytes=VK_WHOLE_SIZE,
              VkDeviceSize srcOffset=0,VkDeviceSize dstOffset=0);
    ReadTicket readback(Id src,VkDeviceSize bytes=VK_WHOLE_SIZE,VkDeviceSize offset=0);
    // Views are owned by the underlying image. Bind their exact range in
    // the task using them. Partial rectangular writes require prior contents.
    VkImageView view(const Binding&,VkImageViewType);
    // The returned view becomes visible to readers with retainOutput() after
    // submission. The view itself never extends the lifetime of a slot.
    SampledImage sampleView(Index,const Binding&,VkImageViewType);
    void clearColor(Id,VkClearColorValue={},VkImageSubresourceRange={});
    void clearDepth(Id,float depth=1.0f,VkImageSubresourceRange={});
    void uploadImage(ImageRegion,std::span<const std::byte>);
    void copyImage(ImageRegion source,ImageRegion target);
    void blitImage(ImageRegion source,ImageRegion target,VkFilter);
    void resolveImage(ImageRegion source,ImageRegion target);
    ReadTicket readImage(ImageRegion);
    // Valid after successful retirement until next begin on this slot.
    std::span<const std::byte> read(ReadTicket);
    // Nonblocking. A valid pending ticket returns nullopt until the
    // point is reached. Completion retires this pool's slot and its leases.
    // Stale, foreign and unsubmitted tickets are errors in either API.
    std::optional<std::span<const std::byte>> tryRead(ReadTicket);
    // Opaque hierarchy view for a query. The full backing range includes
    // the bottom-level objects referenced by the top-level instances.
    VkAccelerationStructureKHR query(const Binding&)const;
    const ResourceStats& stats()const noexcept;
    AllocatorStats allocatorStats()const;
private:
    friend class RayScene;
    Id acquire(BufferView,Producer,std::shared_ptr<const void>,std::string_view,VkAccelerationStructureKHR);
    void publish(RayPublication&);
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace studio::gpu
