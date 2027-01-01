#pragma once
#include "Physics.hpp"
#include <array>

namespace studio {

// Size the publication pool from the longest simultaneous read sets, not
// from swapchain depth. Multiple readers may pin the same sample cheaply.
struct PhysicsStreamLimits {
    uint32_t singleReaders=1;
    uint32_t pairReaders=0;
    bool keepPrevious=false;
    uint32_t slots() const;
};

struct PhysicsBufferView {
    VkBuffer buffer{};
    VkDeviceSize offset{},bytes{};
    VkPipelineStageFlags2 stages{};
    VkAccessFlags2 access{};
    VkBufferUsageFlags usage{};
};

struct SampleBody {
    uint32_t id=noBody;
    std::optional<RigidState> state;
};

struct RigidPose {
    glm::vec3 position{};
    glm::vec4 rotation{0,0,0,1};
};

struct PhysicsSample {
    PhysicsSample()=default;
    PhysicsSample(const PhysicsSample&)=delete;
    PhysicsSample& operator=(const PhysicsSample&)=delete;
    // Edges are delivered exactly once by step(). Samples contain only levels.
    PhysicsState state{};
    uint64_t world{};    // execution domain, stable across resets of this stream
    uint64_t sequence{}; // monotonic publication id, NOT a semaphore value
    uint32_t slot{};     // solver publication slot, independent of render frames
    VkDevice device{};
    VkQueue queue{};
    uint32_t queueFamily{};
    enum Buffer : unsigned { Pose, Pad, Fluid, Count };
    std::array<PhysicsBufferView,Count> buffers{};
    // Same-device producer completion, valid while leased. Empty means no
    // outstanding producer work. Readers still own their own retirement.
    gpu::TimelinePoint ready{};
    // Explicit full-state requests, sorted by id with duplicates removed.
    // A requested but absent body has a row with no state.
    std::span<const SampleBody> bodies{};
    // Device-only publications still contain configured rigid rows, but
    // do not expose a host state for these bodies.
    bool handEnabled{},propEnabled{};
    bool handValid() const noexcept{return handEnabled && state.output==PhysicsOutput::Interactive;}
    bool propValid() const noexcept{return propEnabled && state.output==PhysicsOutput::Interactive;}
    bool compatible(VkDevice,VkQueue,uint32_t family) const noexcept;
    bool owns(const PhysicsState&) const noexcept;
    // Full state and velocities are opt-in producer requests. A transform
    // already present in the immutable host-visible slot requires no copy
    // during publication and no later SDK or device request.
    std::optional<RigidState> bodyState(uint32_t id) const noexcept;
    std::optional<RigidPose> bodyPose(uint32_t id) const noexcept;
    bool hasPose(uint32_t id) const noexcept;
private:
    friend struct simulation_detail::Store;
    struct Lane {uint32_t id,index;};
    std::span<const Lane> lanes_;
    std::span<const std::byte> transforms_;
    const std::byte* mappedPose(uint32_t id) const noexcept;
};

namespace simulation_detail { struct Store; }

// Keep one lease per consumer until its last read completes. For Vulkan
// that means fence/timeline completion, not recording or queue submission.
// Device, queue owner and borrowed mutex must outlive all such leases.
class PhysicsRead final {
public:
    PhysicsRead() noexcept=default;
    PhysicsRead(const PhysicsRead&) noexcept;
    PhysicsRead(PhysicsRead&&) noexcept;
    PhysicsRead& operator=(const PhysicsRead&) noexcept;
    PhysicsRead& operator=(PhysicsRead&&) noexcept;
    ~PhysicsRead();
    explicit operator bool() const noexcept {return bool(owner_);}
    const PhysicsSample* operator->() const noexcept;
    const PhysicsSample& operator*() const noexcept {return *operator->();}
    // Both endpoints must identify consecutive, continuous publications from
    // the same store. No mutable state of the advancing solver is consulted.
    bool canBlendTo(const PhysicsRead& high) const noexcept;
    void reset() noexcept;
private:
    friend class SimulationStream;
    PhysicsRead(const std::shared_ptr<simulation_detail::Store>&,uint32_t) noexcept;
    std::shared_ptr<simulation_detail::Store> owner_;
    uint32_t slot_{};
};

enum class PhysicsMatch {
    Exact, Between, Empty, WrongGeneration, TooOld, NotReady, Gap, Discontinuous
};

struct PhysicsMoment {
    uint64_t generation{},tick{};
    double fraction{}; // offset from tick, in [0,1)
};

// a alone for an exact hit. Both reads pin the complete data for Between.
// No extrapolation, synthetic contacts or implicit additional frame of delay.
struct PhysicsBracket {
    PhysicsMatch match=PhysicsMatch::Empty;
    PhysicsRead a,b;
    double alpha{};
    std::optional<RigidPose> handPose() const noexcept;
    std::optional<RigidPose> bodyPose(uint32_t id) const noexcept;
};

enum class PhysicsCommitStatus {
    Published, Advanced, Reused, Rejected, ReaderPressure, ProducerBusy
};

struct PhysicsCommit {
    PhysicsCommitStatus status=PhysicsCommitStatus::ProducerBusy;
    // The synchronous owner consumes these events. No borrowed device handles.
    PhysicsState state{};
    uint32_t slot=UINT32_MAX;
    uint64_t sequence{}; // zero for a step that did not publish
    bool blocked() const noexcept {
        return status==PhysicsCommitStatus::ReaderPressure || status==PhysicsCommitStatus::ProducerBusy;
    }
};

struct PhysicsStreamStats {
    uint32_t slots{},pinned{},available{};
    uint64_t publications{},advanced{},reused{},pressure{},rejected{};
    bool transitioning{},failed{};
    // Logical, visible device bytes. Multiple leases to the same slot
    // count once. This excludes driver padding and dormant allocations.
    uint64_t pinnedBytes{};
    std::array<uint64_t,PhysicsSample::Count> pinnedChannels{};
};

class SimulationStream final {
public:
    // The stream owns a single advancing solver. Each public write is
    // exclusive. Dropping the stream keeps leased buffers alive. Legacy
    // config.frameSlots is replaced with limits.slots().
    SimulationStream(const PhysicsDevice&,PhysicsConfig,PhysicsStreamLimits={},
                     std::span<const uint32_t> initialBodies={});
    SimulationStream(const PhysicsSdk&,const PhysicsDevice&,PhysicsConfig,PhysicsStreamLimits={},
                     std::span<const uint32_t> initialBodies={});
    // PhysX allows one foundation per process. A sibling uses the same
    // SDK and borrowed device, but independent data, context and leases.
    SimulationStream(const SimulationStream& domain,PhysicsConfig,PhysicsStreamLimits={},
                     std::span<const uint32_t> initialBodies={});
    ~SimulationStream();
    SimulationStream(const SimulationStream&)=delete;
    SimulationStream& operator=(const SimulationStream&)=delete;

    // frameSlot is chosen by the stream. A blocked call consumes no input
    // and advances no tick. Supply only explicitly requested host bodies.
    PhysicsCommit step(PhysicsInput,std::span<const uint32_t> bodies={},bool cut=false);
    // Materializes a deferred GPU-only tick. A repeated call is a pure
    // reuse and cannot add new CPU requests to an immutable publication.
    PhysicsCommit publish(std::span<const uint32_t> bodies={});
    PhysicsRead latest() const;
    PhysicsBracket bracket(PhysicsMoment) const;
    // Select the retained interval ending at the current publication. Unlike
    // bracket(), alpha==0 still checks for a discontinuity at the upper tick.
    PhysicsBracket presentation(const PhysicsRead& high,double alpha) const;
    PhysicsStreamStats stats() const;

    // A pending reader prevents replacement. Reset commits tick zero
    // for the new generation. Prepared standby worlds never tick.
    PhysicsCommitStatus reset(PhysicsConfig,std::span<const uint32_t> initialBodies={});
    PhysicsCommitStatus rewindLoop(std::span<const uint32_t> initialBodies={});
    void prepareLoop();
    void finishLoop();

    // Producer-only inspection during the scheduler's protected phase.
    // Readers must query their captured sample instead.
    const Physics& solver() const noexcept;
private:
    std::shared_ptr<simulation_detail::Store> owner_;
};

} // namespace studio
