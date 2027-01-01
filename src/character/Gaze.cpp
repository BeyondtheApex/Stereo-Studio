#include "Internal.hpp"

namespace studio {
using namespace rig;
namespace {
quat orthogonal(const mat3& frame) {
    auto forward=unit(frame[2],Z);
    auto right=unit(glm::cross(frame[1],forward),perpendicular(forward));
    return glm::normalize(glm::quat_cast(mat3(right,glm::cross(forward,right),forward)));
}
vec2 angles(vec3 v) {
    return {std::atan2(v.x,v.z),-std::atan2(v.y,std::hypot(v.x,v.z))};
}
quat turn(vec2 angle) {
    return glm::angleAxis(angle.x,Y)*glm::angleAxis(angle.y,X);
}
constexpr vec2 eyeRange{.0043f/.012f,.0027f/.012f};
} // namespace

void CharacterBuilder::prepareGaze() {
    if(head==none)return;
    const auto& n=nodes[head];
    if(std::abs(glm::determinant(mat3(n.bind)))<1.e-14f)return;
    auto basis=glm::mat3_cast(glm::angleAxis(-facing,Y));
    gaze.headAxes=glm::inverse(mat3(n.bind))*basis;
    if(spine!=none&&std::abs(glm::determinant(mat3(nodes[spine].bind)))>1.e-14f) {
        gaze.spineAxes=glm::inverse(mat3(nodes[spine].bind))*basis;
        gaze.torso=true;
    }
    if(!gaze.calibrated)
        gaze.bindEyes=position(n.bind)+basis*vec3(0,.057f,.057f)*nativeHeight;
    gaze.localEyes=point(glm::inverse(n.bind),gaze.bindEyes);
    for(size_t i=0;i<slots.size();++i) {
        const int child=nodes[slots[i].node].begin;
        if(child>=n.begin&&child<n.end)gaze.slots.push_back(i);
    }
    gaze.nodeCount=size_t(n.end-n.begin);
}

void Character::Data::recordGaze(const CharacterPose& pose) {
    gaze.body=glm::angleAxis(rootYaw,Y);
    gaze.fallback=root+Y*(.91f*pose.height);
    if(gaze.original.empty())return;
    const auto& n=asset->nodes[asset->head];
    const auto snapshot=[&]{
        for(int i=n.begin;i<n.end;++i)gaze.original[i-n.begin]=world[asset->order[i]];
        for(int i=0;i<2;++i)if(asset->gaze.channel[i]!=none)
            gaze.weights[i]=morphWeights[asset->gaze.channel[i]];
    };
    if(asset->gaze.torso)gaze.body=orthogonal(mat3(world[asset->spine])*asset->gaze.spineAxes);
    gaze.mutableEyes=pose.morphValues.empty();
    gaze.enabled=!pose.bindPose;
    snapshot();
    // Subsequent attention cues are a layer over the clip's own eye target.
    // Iterative partner solves must all start from that same authored sample.
    if(pose.trackEyes&&pose.lookWeight>0&&trackGaze(pose.lookTarget,pose.lookWeight))snapshot();
}

vec3 Character::Data::eyeCenter() const {
    return gaze.original.empty()?gaze.fallback:point(world[asset->head],asset->gaze.localEyes);
}
quat Character::Data::headOrientation() const {
    return gaze.original.empty()?gaze.body:orthogonal(mat3(world[asset->head])*asset->gaze.headAxes);
}
vec3 Character::Data::gazeDirection() const {
    vec2 offset(0);
    for(int i=0;i<2;++i)if(asset->gaze.channel[i]!=none) {
        const auto w=std::clamp(morphWeights[asset->gaze.channel[i]],-1.f,1.f);
        offset[i]=std::asin(eyeRange[i]*w);
    }
    return headOrientation()*(turn({offset.x,-offset.y})*Z);
}

bool Character::Data::trackGaze(vec3 target,float weight) {
    check(finite(target)&&finite(weight),"invalid eye target or influence");
    if(!gaze.enabled||gaze.original.empty())return false;
    const auto& n=asset->nodes[asset->head];
    // Every request starts from the cached post-animation pose. Retargeting a
    // second time cannot accumulate rotation or re-run hand and contact solves.
    for(int i=n.begin;i<n.end;++i)world[asset->order[i]]=gaze.original[i-n.begin];
    for(int i=0;i<2;++i)if(asset->gaze.channel[i]!=none)
        morphWeights[asset->gaze.channel[i]]=gaze.weights[i];
    const quat source=headOrientation(),body=gaze.body;
    const auto pivot=joint(asset->head),eyes=eyeCenter();
    const auto delta=target-eyes;
    const auto initial=glm::conjugate(body)*unit(delta,Z);
    // Fade out the ambiguous direction directly behind the actor. This avoids
    // a left/right flip as an observer crosses the opposite meridian.
    const float amount=saturate(weight)*glm::smoothstep(.025f,.12f,glm::length(delta))*
                       glm::smoothstep(-.96f,-.58f,initial.z);
    if(amount>0) {
        const auto baseline=glm::conjugate(body)*source;
        const auto roll=glm::conjugate(turn(angles(baseline*Z)))*baseline;
        const bool eyesControlled=gaze.mutableEyes&&asset->gaze.channel[0]!=none&&asset->gaze.channel[1]!=none;
        quat goal=source;
        auto adjusted=eyes;
        // Find the eye origin after head rotation, not the direction from the
        // head joint. Close conversations can change the bearing by many degrees.
        const int passes=eyesControlled?3:7;
        for(int i=0;i<passes;++i) {
            const auto bearing=angles(glm::conjugate(body)*(target-adjusted));
            const auto limits=glm::clamp(bearing*(eyesControlled?.79f:1.f),
                                         vec2(-.94f,-.34f),vec2(.94f,.50f));
            goal=glm::normalize(body*turn(limits)*roll);
            adjusted=pivot+(goal*glm::conjugate(source))*(eyes-pivot);
        }
        const auto finalOrientation=glm::normalize(glm::slerp(source,goal,amount));
        rotate(asset->head,glm::normalize(finalOrientation*glm::conjugate(source)));
        if(eyesControlled) {
            const auto residual=angles(glm::conjugate(goal)*(target-adjusted));
            const auto values=glm::clamp(glm::sin(vec2(residual.x,-residual.y))/eyeRange,vec2(-1),vec2(1));
            for(int i=0;i<2;++i)
                morphWeights[asset->gaze.channel[i]]=glm::mix(gaze.weights[i],values[i],amount);
        }
    }
    for(auto slot:asset->gaze.slots)palette[slot]=world[asset->slots[slot].node]*asset->slots[slot].inverseBind;
    return true;
}

bool Character::trackGaze(vec3 target,float weight) {
    check(loaded(),"load the actor before tracking a gaze target");
    return data_->trackGaze(target,weight);
}
vec3 Character::eyeCenter() const {return data().eyeCenter();}
vec3 Character::headDirection() const {return data().headOrientation()*Z;}
vec3 Character::gazeDirection() const {return data().gazeDirection();}
} // namespace studio
