#pragma once
#include "Session.hpp"
#include "character/SurfaceAudit.hpp"
#include "bridge/scene/Stage.hpp"
#include <fstream>
#include <iomanip>

namespace studio {
// Inspect the indexed triangles generated for the room, including decorative
// attachments. Physics collision geometry is independent (see --solid-audit).
// Each moving core and all the ornaments mounted on it are separate queries.
// Otherwise a hand touching the core could hide a smaller gap on the ornaments.
class StageAudit {
    struct Piece {
        uint32_t instance,triangle;
    };
    struct Batch {
        uint32_t parent=noBody;
        std::vector<Piece> source;
        SurfaceAudit mesh;
    };
    struct Mount {
        uint32_t slot;
        glm::vec3 local;
    };
    std::vector<Batch> batches;
    std::vector<glm::vec3> points;
    std::vector<Mount> bindPose;
    std::vector<RigidPose> poses;
    std::ofstream out;

    static std::string_view name(const World& world,uint32_t i){
        if(i==noBody)return "$hand";
        return world.names.at(i);
    }
public:
    explicit StageAudit(const fs::path& path){
        if(path.empty())return;
        if(!path.parent_path().empty())fs::create_directories(path.parent_path());
        out.open(path);
        ensure(out.good(),"Cannot create stage audit");
        out<<"frame,tick,epoch,time_s,name,hand,section,group,body,body_name,instance,instance_name,"
              "gap_mm,intersections,crossings,a_x,a_y,a_z,b_x,b_y,b_z,triangle_a,triangle_b\n"<<std::setprecision(12);
    }
    bool enabled()const{return out.is_open();}
    void bind(const Session& s){
        const auto& world=*s.eval.scene.world;
        std::vector<uint32_t> owners;
        auto scene=s.eval.scene;
        scene.physics=s.cfg;
        auto mesh=makeRoom(scene,&owners);
        size_t count=3;
        for(const auto& actor:world.instances)count=std::max(count,size_t(actor.object)+1);
        poses.resize(count);
        batches.clear();
        batches.resize(count*2);
        batches[2].parent=0;
        for(const auto& b:s.cfg.bodies)if(b.mass>0){
            const auto slot=world.instances.at(b.id-1).object;
            batches.at(2*slot).parent=b.id;
        }
        points.resize(mesh.vertices.size());
        bindPose.resize(points.size());
        for(size_t i=0;i<points.size();++i){
            const auto p=mesh.vertices[i].position;
            bindPose[i]={uint32_t(p.w),glm::vec3(p)};
            points[i]=bindPose[i].local;
        }
        std::vector<std::vector<glm::uvec3>> tris(batches.size());
        uint32_t first=0;
        for(uint32_t i=0;i<owners.size();++i){
            const auto id=owners[i];
            if(i&&id!=owners[i-1])first=i;
            const auto* f=mesh.indices.data()+3*i;
            const auto slot=bindPose[f[0]].slot;
            const bool ornament=id&&id!=noBody&&world.instances[id-1].relative;
            const auto batch=2*slot+ornament;
            tris.at(batch).emplace_back(f[0],f[1],f[2]);
            batches[batch].source.push_back({id,i-first});
        }
        for(size_t j=0;j<batches.size();++j){
            auto& b=batches[j];
            if(tris[j].empty())continue;
            b.mesh.bind(tris[j],points.size());
            if(j==0)b.mesh.refit(points);
        }
    }
    void refit(const DrawState& draw){
        poses[1]={draw.physics.prop.position,draw.physics.prop.rotation};
        poses[2]={draw.physics.hand.position,draw.physics.hand.rotation};
        for(size_t slot=3;slot<poses.size();++slot){
            auto& body=batches[slot*2];
            if(body.source.empty()&&batches[slot*2+1].source.empty())continue;
            auto v=draw.bodyPose(body.parent);
            ensure(bool(v),"Missing stage audit pose");
            poses[slot]=*v;
        }
        for(size_t i=0;i<bindPose.size();++i){
            const auto& v=bindPose[i];
            if(!v.slot)continue;
            const auto& p=poses[v.slot];
            const auto q=p.rotation;
            points[i]=p.position+glm::quat(q.w,q.x,q.y,q.z)*v.local;
        }
        for(size_t j=2;j<batches.size();++j)if(!batches[j].source.empty())
            batches[j].mesh.refit(points);
    }
    void sample(const Session& s,const Measure& m,const SurfaceAudit& arm,std::string_view actor,
                const char* side,const char* section){
        const auto& world=*s.eval.scene.world;
        for(size_t j=0;j<batches.size();++j){
            const auto& b=batches[j];
            if(b.source.empty())continue;
            const auto hit=arm.query(b.mesh);
            if(!std::isfinite(hit.gap))continue;
            const auto& face=b.source.at(hit.triangleB);
            const auto id=batches[j&~size_t(1)].parent;
            const auto label=j?name(world,id):std::string_view("$stage");
            auto quoted=[&](std::string_view text){
                out<<'"';
                for(char c:text){if(c=='"')out<<'"';out<<c;}
                out<<'"';
            };
            out<<m.frame<<','<<m.tick<<','<<s.epoch<<','<<m.time<<','<<actor<<','<<side<<','<<section
               <<','<<(!j?"static":j%2?"parts":"body")<<','<<(!j?-2:id==noBody?-1:int(id))<<',';
            quoted(label);
            out<<','<<(face.instance==noBody?-1:int(face.instance))<<',';
            quoted(name(world,face.instance));
            out<<','<<hit.gap*1000.<<','<<hit.intersections<<','<<hit.crossings
               <<','<<hit.a.x<<','<<hit.a.y<<','<<hit.a.z<<','<<hit.b.x<<','<<hit.b.y<<','<<hit.b.z
               <<','<<hit.triangleA<<','<<face.triangle<<'\n';
        }
        ensure(out.good(),"Failed to write stage audit");
    }
};
} // namespace studio
