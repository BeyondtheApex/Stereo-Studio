#pragma once
#include "Records.hpp"
#include "physics/SimulationStream.hpp"
#include "renderer/Session.hpp"
#include <array>

namespace studio::bridge {

struct SolverJoint {
    entities::Handle owner;
    JointSource source=JointSource::HandDrive;
    uint32_t id=noBody;
};
struct SolverFeedback {
    float forceN{},torqueNm{};
    uint32_t bodyId=noBody,observed{};
    uint64_t generation{},tick{};
};
static_assert(sizeof(SolverFeedback)==32);

template<size_t Ports> struct SolverValues {
    render::Sample sample;
    uint64_t tick{},topology{};
    std::array<render::HostValue,Ports> ports{};
    uint32_t count{};
    std::span<const render::HostValue> values()const noexcept{return {ports.data(),count};}
};

struct SolverFrame:SolverValues<2> {};

// Bindings for an authored surface layout. A changed physical count needs
// a new plan. All requested views share the raw pose sample and its lease.
struct SolverSurface {
    render::Source source;
    uint32_t count;
};
struct SolverSurfaces {
    std::optional<SolverSurface> deformable,fluid;
};
struct SolverSurfaceFrame:SolverValues<4> {
    uint32_t deformableCount{},fluidCount{};
};

struct SolverCosts {
    uint64_t steps{},bindings{},boundBytes{},feedbackQueries{},feedbackRows{};
    uint64_t leases{},surfaceBindings{},surfaceBytes{};
    // Successful samples only. Feedback time is included in sample time.
    // Clock reads are disabled unless PhysicsConfig::enableProfiling is set.
    uint64_t reserveNs{},sampleNs{},feedbackNs{},tableNs{},maxSampleNs{};
    render::TransferCost transfer;
};

// Single owner. The caller alone schedules simulation steps. A sampled pose
// retains its native lease until all downstream sessions release their input.
// Device and any bound Host must outlive this source.
class SolverSource final {
    struct State;
    std::unique_ptr<State> state_;
    template<class Frame> std::optional<Frame> collect(render::Source,std::optional<render::Source>,
                                                       const SolverSurfaces*);
public:
    SolverSource(Device&,const PhysicsSdk&,PhysicsConfig,PhysicsStreamLimits={});
    ~SolverSource();
    SolverSource(const SolverSource&)=delete;
    SolverSource& operator=(const SolverSource&)=delete;
    // Optional. Installs one fixed, ordered row per joint in an initially
    // empty solverFeedback column. No joint read is requested at bind time.
    // The initial tick may be sampled with observed=false and no impulse.
    void bindFeedback(const render::Plan&,runtime::Host&,std::span<const SolverJoint>,uint32_t pages=3,
                      std::string_view port="feedback");
    // Reserve mapped pages at activation only when a consumer is known.
    void reserveFeedback(uint32_t pages=1);
    // Declare demand before the producer step. Feedback is collected by
    // the solver's existing publication and never queried by sample().
    PhysicsCommit advance(PhysicsInput,bool feedback=false);
    // Returns no frame when no current sample or feedback page is available.
    // Omitting the feedback source also skips all joint and table work.
    std::optional<SolverFrame> sample(render::Source poses,std::optional<render::Source> feedback={});
    // Optional order after the pose and any feedback is deformable, then fluid.
    // A missing channel or mismatched authored count rejects the whole sample.
    std::optional<SolverSurfaceFrame> sample(render::Source poses,std::optional<render::Source> feedback,
                                              const SolverSurfaces&);
    SolverCosts costs()const;
    const SimulationStream& stream()const noexcept;
};
}
