#pragma once
#include "ScaleBodies.hpp"
#include "physics/SimulationStream.hpp"
#include <bit>

namespace studio_test {
inline std::vector<uint32_t> readScene(studio::PhysicsConfig& cfg,unsigned n){
    addScaleBodies(cfg,n);
    // Keep the existing scale grid in free fall. The test measures explicit
    // state requests, without introducing simultaneous impact spikes.
    for(auto& b:cfg.bodies){
        b.position.y+=3.f;
        b.id=0x80000000u+13*b.id;
    }
    std::vector<uint32_t> ids(n);
    for(uint32_t i=0;i<n;++i)ids[i]=cfg.bodies[(2*i)%n].id;
    return ids;
}

inline uint64_t stateDigest(const studio::PhysicsSample& s,std::span<const uint32_t> queries) {
    uint64_t result=14695981039346656037ull;
    for(uint32_t id:queries) {
        auto found=s.bodyState(id);
        if(!found)throw std::logic_error("Published state not found");
        auto add=[&](auto value){
            for(int j=0;j<value.length();++j)
                result=(result^std::bit_cast<uint32_t>(value[j]))*1099511628211ull;
        };
        add(found->position);add(found->rotation);
        add(found->linearVelocity);add(found->angularVelocity);
    }
    return result;
}

} // namespace studio_test
