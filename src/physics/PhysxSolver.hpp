#pragma once
#include "Physics.hpp"
#include "native/Solver.h"

namespace studio {
class PhysxContext final {
public:
    PhysxContext();
private:
    friend class PhysxSolver;
    struct Runtime;
    std::shared_ptr<Runtime> runtime_;
};

class PhysxSolver final {
public:
    PhysxSolver(const PhysxContext&,const StudioSolverDevice&,const PhysicsConfig&);
    ~PhysxSolver();
    PhysxSolver(const PhysxSolver&) = delete;
    PhysxSolver& operator=(const PhysxSolver&) = delete;
    PhysicsState step(const PhysicsInput&);
    // When display runs faster than simulation, refresh a retired slot WITHOUT
    // advancing time. Clearing one-shot events avoids double script playback.
    // A deferred AdvanceOnly tick becomes DeviceOnly on first publication.
    PhysicsState publish(uint32_t frameSlot);
    const PhysicsState& state() const;
    // After DeviceOnly or AdvanceOnly a dynamic query explicitly synchronizes
    // one actor on its first successful request per tick and generation.
    // Publication and event state are left untouched.
    std::optional<RigidState> bodyState(uint32_t id) const;
    // Low-frequency query. Reuses reports sampled by step() or another
    // query on this tick. Returns true if at least one source was observed.
    bool readReactions(std::span<JointReaction>,uint64_t generation=0) const;
    PhysicsMetrics metrics() const;
    // Profile-only cumulative queue callback count for the current world.
    // Safe during a step while reset, replacement and destruction are excluded.
    // It signals neither successful publication nor GPU completion.
    uint64_t profiledQueueCalls() const noexcept;
    // Profile-only snapshot. Never waits for or examines a pending worker.
    std::optional<PhysicsStorage> storage(bool standby=false) const;
    // Borrowed until the next step, publish or reset. No SDK query.
    const PhysicsPublishMetrics& lastPublish() const noexcept;
    // Producer only, immediately after a profiled step. Span length must
    // equal sdkTimedSubmissions. Failure never exposes a partial range.
    bool lastComputeIntervals(std::span<PhysicsInterval>) const noexcept;
    // Caller drains all in-flight reads before reset and destruction.
    void reset(const PhysicsConfig&);
    // Stage the next identical scene outside the frame loop. A rewind swaps
    // only after the caller drains every reference to the previous slots.
    void prepareLoop();
    void rewindLoop();
    void finishLoop();
    // A publication slot is immutable until its readers complete. These
    // views may only be attached to a lease by the exclusive producer.
    std::span<const std::byte> mappedTransforms() const;
    gpu::TimelinePoint publicationReady() const noexcept;
    std::optional<uint32_t> packedIndex(uint32_t id) const;
private:
    struct Impl;
    struct Loop;
    struct Dispose {void operator()(Impl*) const noexcept;};
    using World=std::unique_ptr<Impl,Dispose>;
    static World makeWorld(const StudioSolverDevice&);
    World impl_;
    std::unique_ptr<Loop> loop_; // joined and destroyed before the active SDK
};

} // namespace studio
