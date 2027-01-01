#pragma once
#include "Character.hpp"
#include <limits>

namespace studio {

// World-space metres. The body normal points outwards. Away from ties,
// translating the palm along normal by (desiredGap - gap) closes the gap.
struct HandHit {
    float gap=std::numeric_limits<float>::infinity();
    glm::vec3 hand{},body{},normal{};
    int digit=-1; // dominant finger on the nearest corner, or -1 for palm
};

// Bind once for each asset and hand. Copies share a read-only topology.
// Queries sample the current skin, including authored morphs and overrides,
// before any renderer-only pressure effect. No query allocations or state.
class HandProbe {
public:
    void bind(const Character&,bool left);
    size_t triangleCount()const noexcept;
    size_t storageBytes()const noexcept;
    HandHit sphere(const Character&,glm::vec3 center,float radius)const;
    HandHit box(const Character&,glm::vec3 center,glm::vec3 halfExtents,
                glm::quat rotation={1,0,0,0})const;
private:
    struct Data;
    std::shared_ptr<const Data> data_;
};

} // namespace studio
