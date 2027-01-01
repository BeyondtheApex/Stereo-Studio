#include "SceneBodies.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace studio::physics_detail {
using namespace physx;
namespace {
constexpr float tau=2.f*std::numbers::pi_v<float>;
// The quaternion error Jacobian has spectral norm at most 1/2. Capping
// each of the three row impulses by 2/sqrt(3) times the desired torque
// gives an upper bound on the norm of the combined torque.
constexpr float angularScale=2.f/std::numbers::sqrt3_v<float>;
PxVec3 px(glm::vec3 v) {return {v.x,v.y,v.z};}
PxQuat orientation(glm::vec4 q) {return {q.x,q.y,q.z,q.w};}

bool valid(const BodyDrive& d) {
    const float w=tau*d.frequencyHz;
    const auto q=orientation(d.rotation);
    return d.frequencyHz>0 && d.dampingRatio>=0 && std::isfinite(w*w) &&
           std::isfinite(2.f*d.dampingRatio*w) &&
           d.maxForce>=0 && d.maxTorque>=0 && (d.maxForce>0 || d.maxTorque>0) &&
           std::isfinite(d.maxForce) && std::isfinite(d.maxTorque*angularScale) &&
           px(d.position).isFinite() && px(d.linearVelocity).isFinite() &&
           px(d.angularVelocity).isFinite() && q.magnitudeSquared()>1.e-12f &&
           std::isfinite(q.magnitudeSquared());
}

PxD6Joint* attach(PxPhysics& sdk,PxRigidDynamic& actor) {
    auto* joint=PxD6JointCreate(sdk,nullptr,PxTransform(PxIdentity),&actor,PxTransform(PxIdentity));
    if (!joint || joint->getConstraint()->getScene()!=actor.getScene()) {
        if (joint) joint->release();
        throw std::runtime_error("Unable to attach animation drive");
    }
    // D6 defaults to locked axes. Free all six so disabled channels stay
    // completely unconstrained, including orientation on a positional drive.
    for (unsigned i=0;i<6;i++) joint->setMotion(PxD6Axis::Enum(i),PxD6Motion::eFREE);
    joint->setAngularDriveConfig(PxD6AngularDriveConfig::eSLERP);
    joint->setConstraintFlag(PxConstraintFlag::eDRIVE_LIMITS_ARE_FORCES,true);
    return joint;
}

// The SLERP Jacobian loses its component about the rotation axis at a
// half turn. For a discontinuous target, insert one geodesic midpoint.
// Use the previous command (authored initial pose on activation), never a
// host read of the moving body. The angular rate resolves the tie. Without
// one, equivalent q and -q choose the same dominant positive axis.
PxQuat targetRotation(const PxQuat& previous,PxQuat goal,const PxVec3& rate) {
    if (std::abs(previous.dot(goal))>=1.e-4f) return goal;
    auto delta=(goal*previous.getConjugate()).getImaginaryPart();
    auto sign=delta.dot(rate);
    if (!sign) {
        sign=std::abs(delta.x)>std::abs(delta.y) ? delta.x : delta.y;
        if (std::abs(delta.z)>std::abs(sign)) sign=delta.z;
    }
    if (sign<0) goal=-goal;
    return (previous+goal).getNormalized();
}

void tune(PxD6Joint& joint,const BodyDrive& target,bool reports) {
    const float w=tau*target.frequencyHz;
    const auto spring=[&](float limit) {
        if (!limit) return PxD6JointDrive{};
        PxD6JointDrive result(w*w,2.f*target.dampingRatio*w,limit,true);
        if (reports) result.flags|=PxD6JointDriveFlag::eOUTPUT_FORCE;
        return result;
    };
    for (unsigned i=0;i<3;i++) joint.setDrive(PxD6Drive::Enum(i),spring(target.maxForce));
    joint.setDrive(PxD6Drive::eSLERP,spring(target.maxTorque*angularScale));
}
} // namespace

// Resolve all IDs and validate every target BEFORE any force or drive is
// submitted. Failed commands cannot partially remove or retarget a joint.
bool SceneBodies::prepareDrives(std::span<const BodyDrive> targets,bool enableProp) {
    if (targets.size()>dynamic_.size()+size_t(enableProp)) return false;
    if (drives_.empty()) drives_.resize(dynamic_.size()+1);
    pendingDrives_.clear();
    ++driveBatch_;
    for (const auto& d:targets) {
        if (!valid(d)) return false;
        auto index=uint32_t(dynamic_.size());
        if (d.id==propBody) {
            if (!enableProp) return false;
        } else {
            const auto it=byId_.find(d.id);
            if (it==byId_.end() || !it->second->dynamic) return false;
            index=it->second->index;
        }
        auto& slot=drives_[index];
        if (slot.seen==driveBatch_) return false;
        slot.seen=driveBatch_;
        pendingDrives_.push_back(index);
    }
    return true;
}

PxD6Joint* SceneBodies::driveAt(uint32_t index) const {
    if (drives_.empty()) return nullptr;
    if (index==dynamic_.size()+1) return drives_.back().joint; // prop follows hand in Direct indices
    return index<dynamic_.size() ? drives_[index].joint : nullptr;
}

void SceneBodies::applyDrives(PxPhysics& sdk,PxRigidDynamic* prop,std::span<const BodyDrive> targets,bool reports) {
    std::erase_if(activeDrives_,[&](uint32_t index) {
        auto& s=drives_[index];
        if (!targets.empty() && s.seen==driveBatch_) return false;
        s.joint->release();
        s={};
        return true;
    });
    for (size_t i=0;i<targets.size();i++) {
        const auto& d=targets[i];
        const auto index=pendingDrives_[i];
        auto& s=drives_[index];
        if (!s.joint) {
            auto* body=index==dynamic_.size() ? prop : dynamic_[index]->dynamic;
            s.joint=attach(sdk,*body);
            activeDrives_.push_back(index);
        }
        auto q=orientation(d.rotation).getNormalized();
        if (d.maxTorque>0) {
            if (!s.torque) s.previous=index==dynamic_.size() ? PxQuat(PxIdentity) :
                orientation(dynamic_[index]->def->rotation).getNormalized();
            q=targetRotation(s.previous,q,px(d.angularVelocity));
            s.previous=q;
        }
        if (s.frequency!=d.frequencyHz || s.damping!=d.dampingRatio ||
            s.force!=d.maxForce || s.torque!=d.maxTorque) {
            tune(*s.joint,d,reports);
            s.frequency=d.frequencyHz; s.damping=d.dampingRatio;
            s.force=d.maxForce; s.torque=d.maxTorque;
        }
        s.joint->setDrivePosition(PxTransform(px(d.position),q),false);
        s.joint->setDriveVelocity(px(d.linearVelocity),px(d.angularVelocity),false);
    }
}

} // namespace studio::physics_detail
