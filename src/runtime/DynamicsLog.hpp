#pragma once
#include "Launch.hpp"
#include "World.hpp"
#include <fstream>
#include <iomanip>

namespace studio {
// Opt-in inspection. Probe the state at display time only after the final
// fixed step has published. A diagnostic query can introduce an extra wait.
class DynamicsLog {
    std::ofstream joints,bodies;
    static void begin(std::ofstream& out,const fs::path& path){
        if(!path.empty()){
            if(path.has_parent_path())fs::create_directories(path.parent_path());
            out.exceptions(std::ios::badbit|std::ios::failbit);
            out.open(path);out<<std::setprecision(10);
        }
    }
    static void xyz(std::ostream& s,glm::vec3 v){s<<','<<v.x<<','<<v.y<<','<<v.z;}
    static void rotation(std::ostream& s,glm::vec4 v){s<<','<<v.x<<','<<v.y<<','<<v.z<<','<<v.w;}
    static void pose(std::ostream& s,const auto& p){
        xyz(s,p.position);rotation(s,p.rotation);xyz(s,p.linearVelocity);xyz(s,p.angularVelocity);
    }
public:
    explicit DynamicsLog(const Options& o){
        begin(joints,o.jointLog);begin(bodies,o.bodyLog);
        if(joints.is_open())joints<<"epoch,generation,tick,physical_s,animation_s,source,body,observed,fx,fy,fz,tx,ty,tz,"
            "target_x,target_y,target_z,target_qx,target_qy,target_qz,target_qw,vx,vy,vz,wx,wy,wz,max_force,max_torque\n";
        if(bodies.is_open())bodies<<"epoch,generation,frame,tick,physical_s,body,x,y,z,qx,qy,qz,qw,vx,vy,vz,wx,wy,wz\n";
    }
    bool traceJoints()const{return joints.is_open();}
    bool traceBodies()const{return bodies.is_open();}
    void fixed(uint64_t epoch,double at,double local,const PhysicsState& snapshot,
               std::span<const BodyDrive> drives,std::span<const JointReaction> reports){
        size_t i=0;
        for(auto& r:reports){
            const bool body=r.source==JointSource::BodyDrive;
            auto id=body?r.id:r.bodyId;
            joints<<epoch<<','<<snapshot.generation<<','<<snapshot.tick<<','<<at<<','<<local<<','
                  <<(body?"body":r.source==JointSource::Grip?"grip":"handDrive")<<',';
            if(id!=noBody)joints<<id;
            joints<<','<<int(r.observed);
            xyz(joints,r.force);xyz(joints,r.torque);
            if(body){
                auto& d=drives[i++];pose(joints,d);
                joints<<','<<d.maxForce<<','<<d.maxTorque;
            }else joints<<",,,,,,,,,,,,,,,";
            joints<<'\n';
        }
    }
    void published(uint64_t epoch,uint64_t frame,double at,const PhysicsState& s,const PhysicsConfig& cfg,const Physics& solver){
        auto probe=[&](uint32_t id){
            auto p=solver.bodyState(id);
            ensure(p.has_value(),"Missing dynamic body in published state");
            bodies<<epoch<<','<<s.generation<<','<<frame<<','<<s.tick<<','<<at<<','<<id;
            pose(bodies,*p);bodies<<'\n';
        };
        if(cfg.enableProp)probe(propBody);
        for(auto& b:cfg.bodies)if(b.mass>0)probe(b.id);
    }
};
} // namespace studio
