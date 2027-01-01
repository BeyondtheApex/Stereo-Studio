#include "JointReports.hpp"
#include <stdexcept>
#include <cmath>
#include <glm/geometric.hpp>

namespace studio::physics_detail {
using namespace physx;

void JointReports::clear(std::span<JointReaction> output) {
    for (auto& out:output) out={out.source,out.id};
}

uint32_t JointReports::request(std::span<JointReaction> output,uint64_t tick,PxScene& scene,
                               PhysicsBuffers* gpu,const SceneBodies& objects,
                               PxD6Joint* hand,PxD6Joint* grip,uint32_t held,bool merge) {
    if (current_!=tick) {current_=tick;used_=0;cpu_.clear();}
    const auto first=used_;
    const auto count=objects.dynamicCount();
    lanes_.clear();
    lanes_.reserve(output.size());
    uint32_t* ids=nullptr;
    for (auto& out:output) {
        auto& lane=lanes_.emplace_back(noBody);
        PxD6Joint* joint=nullptr;
        uint32_t key=noBody;
        if (out.source==JointSource::HandDrive) {
            key=count; joint=hand;
        } else if (out.source==JointSource::Grip) {
            if (out.id!=noBody && out.id!=held) continue;
            key=count+2; joint=grip;
        } else if (out.source==JointSource::BodyDrive) {
            const auto index=objects.dynamicIndex(out.id);
            if (!index) continue;
            key=*index; joint=objects.driveAt(key);
        }
        if (!joint) continue;
        auto& slot=slots_[key];
        if (slot.tick!=tick) {
            if (gpu) {
                const auto id=joint->getGPUIndex();
                if (id==PX_MAX_U32) continue;
                if (!ids) ids=gpu->jointIndices();
                ids[used_]=id;
            } else {
                auto& value=cpu_.emplace_back();
                joint->getConstraint()->getForce(value.force,value.torque);
            }
            slot={tick,used_++};
        }
        lane=slot.lane;
        if (out.source==JointSource::BodyDrive) out.bodyId=out.id;
        if (out.source==JointSource::Grip) out.bodyId=held;
    }
    const uint32_t fresh=used_-first;
    if (gpu && fresh) gpu->requestJoints(scene,first,fresh,merge);
    return fresh;
}

bool JointReports::deliver(std::span<JointReaction> output,const PhysicsBuffers* gpu,bool gripping,uint64_t generation) const {
    bool any=false;
    for (size_t i=0;i<output.size();i++) {
        auto& out=output[i];
        const uint32_t lane=lanes_[i];
        if (lane==noBody) continue;
        if (out.source==JointSource::Grip && !gripping) {
            out.bodyId=noBody;
            continue;
        }
        const auto value=gpu ? gpu->jointValue(lane) : cpu_[lane];
        const auto& f=value.force;
        const auto& t=value.torque;
        if (!f.isFinite() || !t.isFinite()) throw std::runtime_error("non-finite joint report");
        // Both SDKs report actor 0. Grip joins hand to prop. The other
        // constraints join world to the driven body (actor 1).
        const float sign=out.source==JointSource::Grip ? 1.f : -1.f;
        out.force={sign*f.x,sign*f.y,sign*f.z};
        out.torque={sign*t.x,sign*t.y,sign*t.z};
        out.tick=current_;
        out.generation=generation;
        out.observed=any=true;
    }
    return any;
}

} // namespace studio::physics_detail
