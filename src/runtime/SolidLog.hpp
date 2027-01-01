#pragma once
#include "Session.hpp"
#include "character/SurfaceAudit.hpp"
#include <fstream>
#include <iomanip>

namespace studio {
// Shared signed-distance trace. Read a moving body once per logged shape,
// never once per actor, finger or triangle.
class SolidLog {
    std::ofstream out;
    bool digits{};
public:
    explicit SolidLog(const fs::path& file,bool byDigit=false):digits(byDigit){
        if(file.empty())return;
        if(!file.parent_path().empty())fs::create_directories(file.parent_path());
        out.open(file);
        ensure(out.good(),"Cannot create solid audit");
        out<<"frame,tick,epoch,time_s,name,hand,"<<(digits?"digit":"section")
           <<",body,body_name,shape,gap_mm,intersections,crossings,a_x,a_y,a_z,b_x,b_y,b_z,triangle_a";
        if(digits)out<<",local_step_mm";
        out<<'\n'<<std::setprecision(12);
    }
    bool enabled()const{return out.is_open();}
    void sample(const Session& s,const Measure& m,const DrawState& draw,auto&& sections){
        if(!enabled())return;
        auto check=[&](int id,std::string_view label,glm::dvec3 center,glm::dquat rotation,glm::dvec3 half,double radius){
            sections([&](size_t actor,bool left,const char* section,const SurfaceAudit& part,double step=-1.){
                const auto r=radius>0?part.sphere(center,radius):part.box(center,half,rotation);
                if(!std::isfinite(r.gap))return;
                out<<m.frame<<','<<m.tick<<','<<s.epoch<<','<<m.time<<','<<s.cast.names[actor]<<','<<(left?"left":"right")
                   <<','<<section<<','<<id<<",\"";
                for(char c:label){if(c=='"')out<<'"';out<<c;}
                out<<"\","<<(radius>0?"sphere":"box")<<','<<r.gap*1000.<<','<<r.intersections<<','<<r.crossings
                   <<','<<r.a.x<<','<<r.a.y<<','<<r.a.z<<','<<r.b.x<<','<<r.b.y<<','<<r.b.z<<','<<r.triangleA;
                if(digits){
                    out<<',';
                    if(step>=0)out<<step*1000.;
                }
                out<<'\n';
            });
        };
        const auto& cfg=s.cfg;
        if(cfg.enableTable)check(-1,"$table",{cfg.tableCenter.x,cfg.tableTop-tableHalfThickness,cfg.tableCenter.y},
            {1,0,0,0},{cfg.tableHalfExtent.x,tableHalfThickness,cfg.tableHalfExtent.y},0);
        if(cfg.enableProp)check(0,"$prop",draw.physics.prop.position,{1,0,0,0},{},cfg.propRadius);
        for(const auto& b:cfg.bodies){
            auto p=b.position;auto q=b.rotation;
            if(b.mass>0){
                auto pose=draw.bodyPose(b.id);
                ensure(bool(pose),"Missing dynamic body for solid audit");
                p=pose->position;q=pose->rotation;
            }
            check(int(b.id),s.eval.scene.world->names[b.id],p,{q.w,q.x,q.y,q.z},b.halfExtents,
                b.shape==BodyShape::Sphere?b.radius:0.);
        }
        ensure(out.good(),"Failed to write solid audit");
    }
};
}
