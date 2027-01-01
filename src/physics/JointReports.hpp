#pragma once
#include "SceneBodies.hpp"

namespace studio::physics_detail {

// The scene owns all joints. Cache only current-tick lane numbers, never
// actor pointers, D6 handles or GPU indices across scene edits.
class JointReports {
public:
    explicit JointReports(uint32_t dynamicCount):slots_(size_t(dynamicCount)+3) {}
    static void clear(std::span<JointReaction> output);
    uint32_t request(std::span<JointReaction>,uint64_t tick,physx::PxScene&,PhysicsBuffers*,
                     const SceneBodies&,physx::PxD6Joint* hand,physx::PxD6Joint* grip,uint32_t held,bool merge);
    bool deliver(std::span<JointReaction>,const PhysicsBuffers*,bool gripping,uint64_t generation) const;
private:
    struct Slot {uint64_t tick=UINT64_MAX;uint32_t lane{};};
    std::vector<Slot> slots_;
    std::vector<uint32_t> lanes_;
    std::vector<JointValue> cpu_;
    uint64_t current_=UINT64_MAX;
    uint32_t used_{};
};

} // namespace studio::physics_detail
