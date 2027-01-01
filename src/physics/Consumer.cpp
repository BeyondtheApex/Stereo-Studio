#include "Physics.hpp"
#include <glm/geometric.hpp>

bool studio::JointIntegral::add(const JointReaction& r,float dt,glm::vec3 lever) noexcept {
    if (!r.observed || !r.generation || !r.tick || !(dt>0) || !std::isfinite(dt)) return false;
    if (steps && (r.generation!=generation || r.tick!=lastTick+1 || r.bodyId!=bodyId || r.source!=source))
        return false;
    const auto linear=impulse+dt*r.force;
    const auto angular=angularImpulse+dt*(r.torque+glm::cross(lever,r.force));
    auto valid=[](glm::vec3 v){return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);};
    if (!valid(linear) || !valid(angular)) return false;
    impulse=linear; angularImpulse=angular;
    generation=r.generation; lastTick=r.tick; source=r.source; bodyId=r.bodyId;
    ++steps;
    seconds+=dt;
    return true;
}
