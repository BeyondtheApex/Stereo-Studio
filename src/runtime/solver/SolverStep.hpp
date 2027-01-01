#pragma once
#include "Records.h"
#include "physics/SimulationStream.hpp"
#include "runtime/Host.hpp"

namespace studio::runtime {

struct SolverBinding {
    entities::Handle owner;
    std::string_view command,observed;
    // Optional dedicated STUDIO_ACCEPT input. A BEFORE system receives the
    // same publication on the same tick. A subscriber is never mandatory.
    std::string_view feedback{};
};
struct SolverResult {
    PhysicsCommit physics;
    Step runtime{}; // empty for a rejected or blocked attempt
};

// Optional owner-side adapter. The embedding host owns the fixed clock and
// outlives this port. A lease obtained from latest() can outlive both of them.
// Construct at tick zero and advance the host exclusively through advance().
class SolverStep final {
    Host& host;
    entities::Handle owner;
    Column command,observed;
    std::optional<Input> feedback;
    resources::Version current;
    std::unique_ptr<SimulationStream> stream;
    bool publishing{};
    void checkBinding()const;
public:
    SolverStep(Host&,SolverBinding,PhysicsProvider&,PhysicsConfig,PhysicsStreamLimits={});
    // Decode an authored target from a typed ECS column in its current dense
    // order. The owner and tick are verified even after removal or reordering.
    static PhysicsInput control(const Host&,std::string_view name,uint32_t capacity,
                                uint32_t row,entities::Handle owner,uint64_t tick);
    // Explicit target tick required. Other PhysicsInput fields (including
    // generation, topology, drives, loads and optional receipt) are preserved.
    SolverResult advance(entities::Handle,PhysicsInput);
    PhysicsRead latest()const{return stream->latest();}
    const Physics& solver()const noexcept{return stream->solver();}
};

} // namespace studio::runtime
