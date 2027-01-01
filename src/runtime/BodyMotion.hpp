#pragma once
#include "Sequence.hpp"
#include "character/Animation.hpp"
namespace studio {
struct BalancePose {
    SupportOutput output{};
    float groundWeight{};
    void apply(CharacterPose& p)const{
        // Keep stance continuous before, during and after a load. Derive
        // each anchor at this sample, even between two simulation ticks.
        p.supportGround=groundWeight;
        if(!output.active)return;
        p.torsoRotation+=output.torsoRotation;p.pelvisOffset+=output.pelvisOffset;
        p.leftFootOffset+=output.leftFootOffset;p.rightFootOffset+=output.rightFootOffset;
    }
};
// Sampling the unperturbed pose on a fixed clock makes balancing independent
// of presentation cadence and avoids feeding a previous correction back in.
struct BodyMotion {
    BodySupport balance;
    SupportOutput output{};
    float groundWeight{};
    glm::vec3 previous{},velocity{};
    bool initialized=false;
    size_t cursor=0;
    std::vector<size_t> active;
    std::vector<SupportLoad> applied;
    void reset(const Response& r){
        groundWeight=r.enabled?r.defaults.weight:0.f;
        balance.reset();output={};previous={};velocity={};initialized=false;cursor=0;
        active.clear();applied.clear();active.reserve(r.loads.size());applied.reserve(r.loads.size()+std::max(size_t(1),r.actuators.size()));
    }
    void advance(double start,double end,const Response& r,const CharacterPose& p,Character& actor,
                 const Animation& animation,const PhysicsState& result,const Physics* solver,
                 std::span<const BodyDrive> drives,std::span<const JointReaction> joints,
                 Signals& signals,uint64_t epoch,uint64_t tick){
        if(!r.enabled)return;
        auto dt=float(end-start);
        applied.clear();
        while(cursor<r.loads.size()&&r.loads[cursor].at<end-1.e-10)active.push_back(cursor++);
        for(auto i:active){
            auto& span=r.loads[i];
            SupportLoad force=span.value;
            if(span.length>0.){
                double a=std::max(start,span.at),b=std::min(end,span.at+span.length);
                if(b<=a)continue;
                float fraction=std::clamp(float((b-a)/(end-start)),0.f,1.f);
                force.force*=fraction;force.torque*=fraction;force.carriedMass*=fraction;
            }
            applied.push_back(force);
        }
        std::erase_if(active,[&](size_t k){return r.loads[k].at+r.loads[k].length<=end+1.e-10;});
        if(r.reaction==Response::Contact){
            glm::vec3 reaction{};
            if(result.contacts.valid)reaction=r.coupling*result.contacts.handImpulse;
            if(glm::dot(reaction,reaction)>1.e-12f||(result.grabbed&&r.holdMass>0)){
                applied.push_back({.point=result.hand.position,.impulse=reaction,.carriedMass=result.grabbed?r.holdMass:0.f});
            }
        }else if(r.reaction==Response::BodyDrives){
            // A world actuator is held at its authored drive target. Feed its
            // equal and opposite wrench to the carrier at that point. Reports
            // are an ordered subset of active drives, even with tracing on.
            // No extra body reads from a DeviceOnly / AdvanceOnly step.
            size_t lane=0;
            for(const auto& j:joints){
                if(j.source!=JointSource::BodyDrive||!r.driven(j.id)||!j.observed||
                   j.generation!=result.generation||j.tick!=result.tick)continue;
                while(lane<drives.size()&&drives[lane].id!=j.id)++lane;
                ensure(lane<drives.size(),"Missing support drive target");
                applied.push_back({.point=drives[lane++].position,.force=-r.coupling*j.force,
                                   .torque=-r.coupling*j.torque});
            }
        }else if(r.coupling>0){
            const bool grip=r.reaction==Response::Grip;
            // Both reports act on the hand. The body's reaction to driving
            // the proxy has the opposite sign. Grip is anchored at the prop.
            const float scale=grip?r.coupling:-r.coupling;
            for(auto& j:joints){
                if(!j.observed||j.source!=(grip?JointSource::Grip:JointSource::HandDrive)||
                   j.generation!=result.generation||j.tick!=result.tick)continue;
                auto point=result.hand.position;
                if(grip){
                    if(!solver||!result.grabbed||result.grabbedId!=j.bodyId)continue;
                    auto body=solver->bodyState(j.bodyId);if(!body)continue;
                    point=body->position;
                }
                applied.push_back({.point=point,.force=scale*j.force,.torque=scale*j.torque});
                break;
            }
        }
        // With support explicitly enabled, compute base motion every tick so a
        // sudden first impact sees the velocity that actually led into it.
        auto base=p;
        base.supportGround=groundWeight;
        animation.update(actor,base);
        SupportInput q=r.defaults;
        const auto left=actor.leftLeg(),right=actor.rightLeg();
        q.yaw=actor.rootYaw();q.height=p.height;
        const auto hips=actor.pelvis();
        const auto shoulders=(actor.leftShoulder()+actor.rightShoulder())*.5f;
        q.centerOfMass=glm::mix(hips,shoulders,.12f);
        if(initialized)velocity=glm::mix(velocity,(q.centerOfMass-previous)/dt,1-std::exp(-dt*32));
        initialized=true;previous=q.centerOfMass;
        q.velocity=velocity;
        auto support=[&](const LegPose& leg,SupportFoot& f){
            f.position=leg.sole;
            auto dir=leg.rotation*glm::vec3(0,0,1);
            f.yaw=std::atan2(dir.x,dir.z);
            f.weight=leg.available?(leg.planted?1.f:1-glm::smoothstep(.006f,.035f,leg.sole.y-p.feet.y)):0.f;
            f.movable=leg.available&&f.weight>.9f;
        };
        support(left,q.left);support(right,q.right);
        q.seat.weight=end>=r.seated&&end<r.until?1.f:0.f;
        q.loads=applied;
        output=balance.step(dt,q);
        if(signals.wasMoving!=output.stepping){
            signals.wasMoving=output.stepping;
            signals.push({output.stepping?EventType::Step:EventType::Recover,tick,epoch,end,uint32_t(output.stepLeft),signals.last});
        }
    }
    BalancePose pose()const noexcept {return {output,groundWeight};}
    void apply(CharacterPose& p)const {pose().apply(p);}
};
} // namespace studio
