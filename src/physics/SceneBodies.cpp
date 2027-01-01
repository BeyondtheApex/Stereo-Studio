#include "SceneBodies.hpp"
#include "dynamics/Dynamics.hpp"
#include <extensions/PxRigidActorExt.h>
#include <extensions/PxRigidBodyExt.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <unordered_set>

namespace studio::physics_detail {
using namespace physx;
namespace {
void require(bool ok,const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}
PxVec3 px(glm::vec3 v) {return {v.x,v.y,v.z};}
PxQuat orientation(const SceneBody& b) {
    auto q=b.rotation;
    return PxQuat(q.x,q.y,q.z,q.w);
}
} // namespace

void SceneBodies::validate(const PhysicsConfig& cfg) {
    std::unordered_set<uint32_t> ids;
    for (const auto& b:cfg.bodies) {
        require(b.id!=noBody && b.id!=propBody && ids.insert(b.id).second,
                "Every custom actor needs a unique non-reserved ID");
        const auto q=orientation(b);
        require(px(b.position).isFinite() && q.isFinite() && q.magnitudeSquared()>1.e-12f &&
                std::isfinite(q.magnitudeSquared()) && std::isfinite(b.mass) && b.mass>=0.f,
                "Invalid body pose or mass");
        if (b.shape==BodyShape::Box) require(PxBoxGeometry(px(b.halfExtents)).isValid(),"Invalid box half extents");
        else require(b.shape==BodyShape::Sphere && PxSphereGeometry(b.radius).isValid(),"Invalid sphere radius or shape");
    }
}

void SceneBodies::build(const PhysicsConfig& cfg,PxPhysics& sdk,PxScene& scene,PxMaterial& material) {
    entries_.reserve(cfg.bodies.size());
    for (const auto& b:cfg.bodies) {
        auto& e=entries_.emplace_back();
        e.def=&b;
        const PxTransform pose(px(b.position),orientation(b).getNormalized());
        if (b.mass>0) {
            e.dynamic=sdk.createRigidDynamic(pose);
            e.actor=e.dynamic;
            e.index=static_cast<uint32_t>(dynamic_.size());
            dynamic_.push_back(&e);
        } else {
            e.actor=sdk.createRigidStatic(pose);
        }
        require(e.actor!=nullptr,"Cannot allocate scene actor");
        auto* shape=(b.shape==BodyShape::Box)
            ? PxRigidActorExt::createExclusiveShape(*e.actor,PxBoxGeometry(px(b.halfExtents)),material)
            : PxRigidActorExt::createExclusiveShape(*e.actor,PxSphereGeometry(b.radius),material);
        require(shape!=nullptr,"Cannot create scene collision geometry");
        shape->setContactOffset(.002f);
        e.shape=shape;
        if (e.dynamic) {
            require(PxRigidBodyExt::setMassAndUpdateInertia(*e.dynamic,b.mass),"Invalid dynamic mass");
            e.dynamic->setRigidBodyFlag(PxRigidBodyFlag::eENABLE_SPECULATIVE_CCD,true);
            e.dynamic->setLinearDamping(.12f);
            e.dynamic->setAngularDamping(.45f);
            e.dynamic->setMaxDepenetrationVelocity(2.f);
            e.dynamic->setSleepThreshold(0.f);
            e.dynamic->setSolverIterationCounts(8,2);
        }
        require(scene.addActor(*e.actor),"Cannot insert scene actor");
        byId_.emplace(b.id,&e);
        contacts_.emplace(uint64_t(size_t(e.actor)),b.id);
    }
    loadIndex_.resize(dynamic_.size()+1);
}

bool SceneBodies::prepareColliders(std::span<const ColliderSize> updates){
    if(updates.size()>entries_.size())return false;
    if(!++colliderBatch_){
        for(auto& body:entries_)body.colliderBatch=0;
        ++colliderBatch_;
    }
    for(const auto& update:updates){
        auto it=byId_.find(update.id);
        if(it==byId_.end())return false;
        auto& body=*it->second;
        // In-place changes are limited to primitives with the same type.
        // A change of mass or shape class requires a new scene generation.
        if(body.colliderBatch==colliderBatch_||body.dynamic||body.def->shape!=update.shape)return false;
        if(update.shape==BodyShape::Box){
            if(!PxBoxGeometry(px(update.halfExtents)).isValid())return false;
        }else if(!PxSphereGeometry(update.radius).isValid())return false;
        body.colliderBatch=colliderBatch_;
    }
    return true;
}

void SceneBodies::applyColliders(std::span<const ColliderSize> updates){
    for(const auto& update:updates){
        auto& body=*byId_.at(update.id);
        // Direct GPU forbids changing the geometry of a shape in the
        // active scene. Keep the exclusive shape alive off-scene and the
        // actor in place so neither its ID nor its contact identity changes.
        auto* shape=body.shape;
        shape->acquireReference();
        body.actor->detachShape(*shape);
        if(update.shape==BodyShape::Box){
            const auto extents=px(update.halfExtents);
            shape->setGeometry(PxBoxGeometry(extents));
        }else shape->setGeometry(PxSphereGeometry(update.radius));
        const bool attached=body.actor->attachShape(*shape);
        shape->release();
        require(attached,"Failed to reattach resized collider");
    }
}

void SceneBodies::clear() {
    for (auto& d:drives_) if (d.joint) d.joint->release();
    drives_.clear(); pendingDrives_.clear(); activeDrives_.clear(); driveBatch_=0;
    for (auto& e:entries_) if (e.actor) e.actor->release();
    entries_.clear(); dynamic_.clear(); byId_.clear(); contacts_.clear();
    cpu_.clear(); loadIndex_.clear(); loads_.clear(); targets_.clear();
}

std::vector<uint32_t> SceneBodies::indices(bool direct) const {
    std::vector<uint32_t> ids;
    ids.reserve(dynamic_.size());
    for (const auto* e:dynamic_) {
        const auto index=direct ? e->dynamic->getGPUIndex() : e->index;
        require(index!=PX_MAX_U32,"Scene actor has no Direct GPU index");
        ids.push_back(index);
    }
    return ids;
}

std::span<const PxTransform> SceneBodies::cpuTransforms() {
    cpu_.resize(dynamic_.size());
    for (const auto* e:dynamic_) cpu_[e->index]=e->dynamic->getGlobalPose();
    return cpu_;
}

SolvedBody SceneBodies::sample(const Entry& e,const PhysicsBuffers* direct,uint32_t slot) {
    if (!e.dynamic) return {e.actor->getGlobalPose(),PxVec3(0.f),PxVec3(0.f)};
    if (direct) return direct->extra(slot,e.index);
    return {e.dynamic->getGlobalPose(),e.dynamic->getLinearVelocity(),e.dynamic->getAngularVelocity()};
}

std::optional<uint32_t> SceneBodies::dynamicIndex(uint32_t id) const {
    if (id==propBody) return uint32_t(dynamic_.size())+1; // after the built-in hand
    const auto it=byId_.find(id);
    if (it==byId_.end() || !it->second->dynamic) return std::nullopt;
    return it->second->index;
}

std::optional<SolvedBody> SceneBodies::state(uint32_t id,const PhysicsBuffers* direct,uint32_t slot) const {
    auto it=byId_.find(id);
    if (it==byId_.end()) return std::nullopt;
    return sample(*it->second,direct,slot);
}

uint32_t SceneBodies::contactId(uint64_t key) const {
    auto it=contacts_.find(key);
    return it==contacts_.end() ? noBody : it->second;
}

Grasp SceneBodies::nearest(const ReachScene& world,const PhysicsBuffers* direct,uint32_t slot) const {
    // Direct dynamic transforms come from the solved slot, not a possibly
    // stale CPU scene query tree. Test the segment to the nearest surface,
    // not to the centre of a rotated or elongated object.
    auto blocked=[&](const PxVec3& point,const PxRigidDynamic* candidate) {
        PxVec3 dir=point-world.hand;
        const float distance=dir.normalize();
        if (!(distance>0)) return false;
        auto hit=[&](const PxGeometry& geometry,const PxTransform& pose) {
            PxGeomRaycastHit contact;
            return PxGeometryQuery::raycast(world.hand,dir,geometry,pose,distance,
                                            PxHitFlag::eDEFAULT,1,&contact) && contact.distance<distance;
        };
        for (auto* rigid:world.fixed) {
            if (!rigid) continue;
            const auto pose=rigid->getGlobalPose();
            PxShape* shapes[16];
            for (PxU32 start=0;start<rigid->getNbShapes();) {
                const auto n=rigid->getShapes(shapes,16,start);
                if (!n) return true;
                for (PxU32 i=0;i<n;i++)
                    if (hit(shapes[i]->getGeometry(),pose*shapes[i]->getLocalPose())) return true;
                start+=n;
            }
        }
        if (world.prop && world.prop!=candidate && hit(PxSphereGeometry(world.propRadius),world.propPose)) return true;
        for (const auto& other:entries_) {
            if (other.actor==candidate) continue;
            if (hit(other.shape->getGeometry(),sample(other,direct,slot).pose)) return true;
        }
        return false;
    };
    Grasp best;
    const float limit=world.handRadius+.012f;
    float closest=limit*limit;
    auto consider=[&](PxRigidDynamic* actor,uint32_t id,const PxGeometry& shape,const PxTransform& pose) {
        PxVec3 point=world.hand;
        const auto d2=PxGeometryQuery::pointDistance(world.hand,shape,pose,&point);
        if (!(d2>=0.f && d2<=closest) || (d2>0.f && blocked(point,actor))) return;
        best={actor,pose,id};
        closest=d2;
    };
    if (world.prop)
        consider(world.prop,propBody,PxSphereGeometry(world.propRadius),world.propPose);
    for (const auto* e:dynamic_) {
        if (e->def->grabbable)
            consider(e->dynamic,e->def->id,e->shape->getGeometry(),sample(*e,direct,slot).pose);
    }
    return best;
}

bool SceneBodies::applyLoads(std::span<const BodyLoad> input,PxRigidDynamic* prop,
                             PxScene& scene,PhysicsBuffers* direct) {
    if (input.empty()) return true;
    loads_.clear(); targets_.clear();
    std::fill(loadIndex_.begin(),loadIndex_.end(),noBody);
    // Direct rejects duplicate nodes. Accumulate all sources and validate
    // the entire command before changing any body on either backend.
    for (const auto& item:input) {
        PxRigidDynamic* target=prop;
        auto index=dynamic_.size();
        if (item.id!=propBody) {
            auto it=byId_.find(item.id);
            if (it==byId_.end()) return false;
            target=it->second->dynamic;
            index=it->second->index;
        }
        if (!target) return false;
        auto& k=loadIndex_[index];
        if (k==noBody) {
            k=static_cast<uint32_t>(loads_.size());
            loads_.push_back({direct ? target->getGPUIndex() : 0,PxVec3(0.f),PxVec3(0.f)});
            targets_.push_back(target);
        }
        auto& dst=loads_[k];
        dst.force+=px(item.force);
        dst.torque+=px(item.torque);
        if (!dst.force.isFinite() || !dst.torque.isFinite()) return false;
    }
    if (direct) direct->applyLoads(scene,loads_);
    else for (size_t i=0;i<loads_.size();i++) {
        targets_[i]->addForce(loads_[i].force);
        targets_[i]->addTorque(loads_[i].torque);
    }
    return true;
}

void SceneBodies::syncPad(Dynamics& pad,const PhysicsBuffers& direct,uint32_t slot,float lead) const {
    for (const auto* e:dynamic_) {
        auto current=direct.extra(slot,e->index);
        current.pose.p+=current.linear*lead;
        pad.setDriver(e->index,current.pose);
    }
}

} // namespace studio::physics_detail
