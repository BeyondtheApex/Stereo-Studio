#pragma once
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <span>

namespace studio {

// World Y up. yaw about +Y. halfExtents are the local X,Z sole or seat half
// dimensions in metres. weight describes current support, independently of IK.
struct SupportFoot {
    glm::vec3 position{};
    float yaw{};
    glm::vec2 halfExtents{.049f,.113f};
    float weight=1.f;
    bool movable=true;
};

struct SupportLoad {
    glm::vec3 point{};    // application point in world metres
    glm::vec3 force{};    // world N, while applied
    glm::vec3 impulse{};  // world N s for this fixed step only
    glm::vec3 torque{};   // world N m, in addition to the force arm
    float carriedMass{};  // attached kg, includes its own weight
};

struct SupportInput {
    // Base motion before applying any output of this controller.
    glm::vec3 centerOfMass{0,.95f,0}, velocity{};
    SupportFoot left{},right{};
    float mass=62.f,height=1.72f,yaw{};
    glm::vec3 inertia{}; // facing principal inertia in kg m^2, zero selects estimate
    bool allowStep=true;
    std::span<const SupportLoad> loads{};
    float weight=1.f;     // authored response blend [0,1]
    SupportFoot seat{{},0.f,{.17f,.15f},0.f,false};
    float recoveryHz=1.3f,dampingRatio=.9f;
};

struct SupportOutput {
    // Add to CharacterPose. Pelvis metres and torso rotation-vector radians
    // are in the actor's facing frame. Foot deltas are in world metres.
    glm::vec3 pelvisOffset{},torsoRotation{},leftFootOffset{},rightFootOffset{};
    float balanceMargin{},stepPhase{}; // signed metres (+ inside), [0,1]
    bool active{},stepping{},stepLeft{},unsupported{};
    glm::vec3 capturePoint{}; // world point on the effective support plane
};

class BodySupport {
public:
    SupportOutput step(float dt,const SupportInput&);
    bool active() const {return active_;}
    void reset() {*this={};}
private:
    glm::vec3 offset_{},speed_{},rotation_{},spin_{};
    glm::vec3 recovery_{};
    float phase_{},stepTime_{};
    bool active_{},stepping_{},left_{};
};
} // namespace studio
