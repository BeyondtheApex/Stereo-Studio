#pragma once
#include "physics/Physics.hpp"

namespace studio_test {
inline void addScaleBodies(studio::PhysicsConfig& cfg,unsigned count) {
    using studio::BodyShape;
    using studio::SceneBody;
    cfg.bodies.reserve(count);
    for (unsigned i=0;i<count;i++) {
        SceneBody item;
        item.id=i+1;
        item.shape=i%2 ? BodyShape::Box : BodyShape::Sphere;
        item.position={1.05f+float(i%24)*.091f,.035f,.21f+float(i/24)*.091f};
        item.halfExtents={.031f,.035f,.028f};
        item.radius=.035f;
        item.mass=.1f;
        cfg.bodies.push_back(item);
    }
}
} // namespace studio_test
