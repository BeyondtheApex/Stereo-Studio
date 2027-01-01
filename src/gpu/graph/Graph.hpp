#pragma once
#include "../Timeline.hpp"
#include "../ImageShape.hpp"
#include <atomic>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace studio { struct Device; }
namespace studio::gpu {

// Declarations belong to one command stream on one queue. Handles identify
// allocations, not semantic names. No ownership is transferred to this graph.
enum class Owner : uint8_t {
    Slot,          // reusable after the slot retires
    Upload,        // host writes flushed before queue submission
    Static,        // immutable until scene retirement
    History,       // shared between submissions on this queue
    External,      // immutable lease on the same queue or an explicitly admitted producer
    Output,        // externally acquired image, returned by host
    Readback,      // copy destination, HOST_READ before fence consumption
    Transient,     // undefined at each frame, reusable after slot completion
    Persistent,    // same-queue state retained across submissions
    Initialize     // initial transfer into each immutable range in the pool
};
enum class Kind : uint8_t { Compute, Graphics, Copy, Boundary, Build, Publish, Trace, Mesh };
enum class Use : uint8_t {
    Uniform, StorageRead, StorageWrite, StorageUpdate, Sample,
    Vertex, Index, Indirect, Color, Depth, CopySrc, CopyDst,
    HostRead, Present, BuildInput, BuildAS, ReadAS, BuildScratch, QueryAS, TraceAS,
    InactiveSample, // bound descriptor, disabled shader branch, no texel read
    CopyUpdate,    // partial destination rectangle, preserve initialized texels outside it
    UpdateAS,      // in-place refit reads the previous hierarchy and replaces its contents
    ShaderTable, TraceIndirect
};
// Required native creation bits. Host access and presentation add no
// creation bit. An access for the wrong resource kind is invalid.
VkBufferUsageFlags bufferUsage(Use);
VkImageUsageFlags imageUsage(Use);
struct Access {
    VkPipelineStageFlags2 stages{};
    VkAccessFlags2 access{};
};
struct Queue {
    VkDevice device{};
    VkQueue handle{};
    uint32_t family=VK_QUEUE_FAMILY_IGNORED;
    bool accelerationStructure=false, rayTracingPipeline=false, rayQuery=false;
    VkQueue peer{};
    uint32_t peerFamily=VK_QUEUE_FAMILY_IGNORED;
    bool computeOnly{},meshShader{};
    // A semaphore does not transfer exclusive queue-family ownership.
    // Across families require matching endpoints AND concurrent storage.
    bool admits(const Queue& other,bool concurrent=false)const noexcept{
        const bool shared=concurrent&&peerFamily==other.family&&other.peerFamily==family&&
                          other.peer==handle&&other.family!=VK_QUEUE_FAMILY_IGNORED;
        return sameQueue(other)||(device&&handle&&peer&&device==other.device&&
               (peerFamily==VK_QUEUE_FAMILY_IGNORED||peerFamily==other.family)&&
               handle!=peer&&peer==other.handle&&family!=VK_QUEUE_FAMILY_IGNORED&&(family==other.family||shared));
    }
    bool acceptsProducer(const Queue& other,TimelinePoint ready,Access written={},bool concurrent=false)const noexcept{
        if(bool(ready.timeline)!=bool(ready.value)||!admits(other,concurrent))return false;
        const bool host=written.stages==VK_PIPELINE_STAGE_2_HOST_BIT&&written.access==VK_ACCESS_2_HOST_WRITE_BIT;
        return handle==other.handle||ready||host;
    }
    bool sameQueue(const Queue& other)const noexcept{
        return device&&handle&&family!=VK_QUEUE_FAMILY_IGNORED&&
               device==other.device&&handle==other.handle&&family==other.family;
    }
};
class ExternalSlot;
struct Producer {
    Queue queue{};
    Access writes{};
    // Version identifies contents. Origin and generation identify the owner
    // lifetime even when a driver recycles a numeric VkBuffer handle.
    uint64_t version{},origin{},generation{};
    // The native owner retains the timeline and buffer together. Only publish
    // a point after a successful submit. Versions in one timeline may share
    // a point or skip values. It is not a clock tick or an allocation id.
    TimelinePoint ready{};
    // The slot belongs to the object pinned by Resources::external.
    // An out-of-process producer has no local VkQueue.
    const ExternalSlot* external{};
};
struct Id {
    uint32_t index=~0u;
    uint64_t epoch{};
    explicit operator bool()const{return index!=~0u;}
};
struct Binding {
    Id resource;
    Use use;
    // Relative to the imported resource. Image ranges default to the full
    // aspect/layer/mip set. Byte offsets are never baked into descriptors twice.
    VkDeviceSize offset{},bytes{VK_WHOLE_SIZE};
    VkImageSubresourceRange subresources{};
    // Additional in-view alignment padding covered by a read-only storage
    // descriptor. Synchronize preceding writes without exposing these bytes
    // through resolve() or requiring the padding to be initialized.
    uint32_t readPrefix{};
};
struct ByteRange {VkDeviceSize offset{},bytes{};};
struct BufferView {
    VkBuffer handle{};
    VkDeviceSize offset{},bytes{};
    VkBufferUsageFlags usage{};
    // Previously submitted persistent contents, relative to this view.
    std::span<const ByteRange> initialized{};
    // A reusable native handle may represent a different allocation later.
    uint64_t identity{};
    bool concurrent{}; // Buffer created for this graphics/compute family pair.
};
// A local, exclusive Vulkan buffer imported from a different device
// instance. The slot owns two independent timelines. The producer releases
// the complete range and signals ready=N. The last reader returns ownership
// and signals consumed=N. The pool lease outlives both signals.
class ExternalSlot final {
    friend class Graph;
    mutable std::atomic_uint64_t issued_{};
public:
    const Queue destination;
    const BufferView range;
    const VkSemaphore ready,consumed;
    ExternalSlot(Queue,BufferView,VkSemaphore ready,VkSemaphore consumed);
    ExternalSlot(const ExternalSlot&)=delete;
    uint64_t issued()const noexcept{return issued_.load(std::memory_order_acquire);}
    bool accepts(const Queue&,const BufferView&,TimelinePoint)const noexcept;
};
struct ImageView {
    VkImage handle{};
    VkImageLayout* layout{};
    VkFormat format{};
    VkExtent2D extent{};
    VkImageAspectFlags aspect=VK_IMAGE_ASPECT_COLOR_BIT;
    uint32_t layers=1,mips=1,samples=1;
    VkImageUsageFlags usage{};
    // Required for partial image views. Indexed by layer * mips + mip.
    std::span<VkImageLayout> layouts{};
    ImageShape shape{};
};
struct Resource {
    const char* name{};
    Owner owner{};
    BufferView buffer{};
    ImageView image{};
    Producer producer{};
};
using Record=std::function<void(VkCommandBuffer)>;
struct Task {
    const char* name{};
    Kind kind{};
    uint32_t first{},count{};
    Record record;
};
// One IR step can produce zero or several contiguous tasks. Labels and
// inspection share this mapping. Neither changes the graph's cache key.
struct PassRange {
    const char* name{};
    size_t first{},count{};
};
struct Lifetime {
    uint32_t first=~0u,last=~0u; // execution ordinals, inclusive
};
// A transition is the exact compiled Sync2 scope after adjacent range
// coalescing. Its bytes are relative to resource.buffer.offset. Scope masks
// cover every consumer until the next incompatible access, including readers
// in later tasks. A read-modify-write can contribute multiple hazards.
struct Hazards {
    bool readAfterWrite{},writeAfterRead{},writeAfterWrite{},layoutChange{};
    bool memory()const{return readAfterWrite||writeAfterRead||writeAfterWrite;}
};
struct Scope {
    Access memory{};
    VkImageLayout layout=VK_IMAGE_LAYOUT_UNDEFINED;
    bool writes{};
};
enum class Ownership : uint8_t { Local, Acquire, Release };
struct Transition {
    uint32_t id{};
    Scope src{},dst{};
    ByteRange bytes{};
    VkImageSubresourceRange subresources{};
    Ownership ownership{};
    Hazards hazards()const;
};
struct Synchronization {
    uint32_t batches{},buffers{},images{},readAfterWrite{},writeAfterRead{},writeAfterWrite{};
    uint32_t layoutChanges{},layoutOnly{},unclassified{},acquires{},releases{};
};
struct Stats {
    uint32_t resources{},tasks{},batches{},bufferBarriers{},imageBarriers{},coalesced{};
    uint64_t transitionCapacity{}; // reserved transitions in the active plan
    uint64_t cacheHits{},compilations{},cacheEntries{};
};
struct Compiled;
struct State;
struct DebugLabels;
class Graph final {
public:
    explicit Graph(Queue={});
    ~Graph();
    Graph(const Graph&)=delete;
    Graph& operator=(const Graph&)=delete;
    // Invalidate all ids and callbacks, but keep cached transitions and capacity.
    void reset();
    uint64_t generation()const noexcept;
    Queue queue()const noexcept;
    bool recorded()const noexcept;
    // A discarded slot may be imported only after retirement or with
    // the same-queue prior access declared explicitly. Neither authorizes
    // reading the old contents.
    Id buffer(const char*,BufferView,Owner=Owner::Slot,Producer={});
    // Use when the enclosing frame owns a read lease. Identical roots in
    // this recording resolve to one id. Derive smaller ranges via Binding.
    // For a pool-managed root, use Resources::external for all importers.
    Id external(const char*,BufferView,Producer);
    // Keep imported layout pointers stable through submission or reset.
    Id image(const char*,ImageView,Owner=Owner::Slot);
    void validateBindings(std::span<const Binding>)const;
    void task(const char*,Kind,std::span<const Binding>,Record);
    void task(const char* label,Kind kind,std::initializer_list<Binding> uses,Record record){
        task(label,kind,std::span(uses.begin(),uses.size()),std::move(record));
    }
    // A command with no declared resource access, e.g. timestamp boundaries.
    // It never substitutes for a Vulkan memory dependency.
    void cut(const char* label,Record record){task(label,Kind::Boundary,{},std::move(record));}
    void compile();
    // Record returns this generation. Publish physical state immediately
    // after successful queue submission, before resetting or releasing any
    // imports. More than one pool may acknowledge the same submission.
    uint64_t record(VkCommandBuffer,const DebugLabels* labels=nullptr,std::span<const PassRange> passes={});
    // Within an out-of-rendering callback, continue subsequent graph
    // commands in another primary recording. All segments are submitted
    // via the same graph in order. A prefix is never a publication.
    void resumeIn(VkCommandBuffer next);
    TimelinePoint partial()const noexcept;
    bool submitted(uint64_t generation);
    // Nonempty only for this recording's accepted queue submission.
    TimelinePoint completion()const noexcept;
    // Borrowed from this recording, excluding the optional WSI semaphore.
    std::span<const VkSemaphoreSubmitInfo> dependencies()const noexcept;
    std::span<const VkSemaphoreSubmitInfo> returns()const noexcept;
    std::span<const Transition> finalBarriers()const;
    const Stats& stats()const;
    // Inspect an already compiled plan on demand. Spans expire on reset.
    std::span<const Transition> barriersBefore(uint32_t taskOrdinal)const;
    Synchronization synchronization()const;
    std::span<const Lifetime> lifetimes()const;
    std::span<const Resource> resources()const;
    const Resource& resource(Id)const;
    BufferView resolve(const Binding&)const;
    std::span<const ByteRange> initialized(Id)const;
    VkImageSubresourceRange imageRange(const Binding&)const;
    std::span<const Task> tasks()const;
    std::span<const Binding> bindings(const Task&)const;
private:
    friend struct ::studio::Device;
    friend class Resources;
    // Pool addresses stay stable until detach. A successful queue submit
    // installs lifetime protection even before owner metadata is committed.
    void attach(Graph*& active,TimelinePoint& pending,bool& orphaned);
    void detach(Graph*& active)noexcept;
    Id findImage(VkImage)const noexcept;
    Id importBuffer(const char*,BufferView,Owner,Producer,bool share,
                    const std::shared_ptr<const void>* pin=nullptr);
    bool accepts(VkCommandBuffer)const noexcept;
    void issued(TimelinePoint)noexcept;
    bool canReturn()const noexcept;
    std::span<const VkSemaphoreSubmitInfo> signals(std::span<const VkSemaphoreSubmitInfo>)noexcept;
    std::span<const VkSemaphoreSubmitInfo> waits(const VkSemaphoreSubmitInfo&)noexcept;
    std::unique_ptr<State> p;
};
} // namespace studio::gpu
