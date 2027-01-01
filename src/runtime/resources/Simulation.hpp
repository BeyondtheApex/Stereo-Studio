#pragma once
#include "core/ResourceView.hpp"
#include "physics/SimulationStream.hpp"

namespace studio::resources {

// Borrow metadata from a lease. Retention and device synchronization are
// responsibilities of the reader, never of the version value.
inline TickSample publication(const PhysicsRead& read)noexcept{
    if(!read)return {};
    const auto& p=*read;
    return {{p.world,p.state.generation,p.sequence},p.state.tick};
}

} // namespace studio::resources
