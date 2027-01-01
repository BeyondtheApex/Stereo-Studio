#pragma once
#include "Session.hpp"
#include "SurfaceGrid.hpp"
#include <iomanip>

namespace studio {
// Optional offline audit. Resolve the current skinned hand surfaces along the
// common palm normal on a 1 mm raster. Also report near contact before overlap.
// The approximation assumes one solid interval per ray per hand.
class PalmAudit : private SurfaceGrid {
    struct Point {glm::vec3 p{};bool hand{};};
    struct Palm {
        const Session& session;
        const Character& actor;
        glm::vec3 center;
        glm::quat frame;
        bool left;
        static Palm get(const Session& session,const Character& c,bool left){
            return {session,c,left?c.leftHand():c.rightHand(),left?c.leftPalmRotation():c.rightPalmRotation(),left};
        }
    };
    std::ofstream out;
    std::vector<Point> projected;
    std::vector<Range> first,second;

    void scan(const Palm& palm,glm::vec3 origin,const glm::mat3& axes,std::vector<Range>& result){
        const auto& actor=palm.actor;
        const auto& vertices=actor.vertices();
        const auto& triangles=actor.indices();
        result.assign(N*N,Range{});
        projected.resize(vertices.size());
        const auto local=glm::transpose(glm::mat3_cast(palm.frame));
        for(size_t i=0;i<vertices.size();++i){
            auto& dst=projected[i];
            const glm::vec3 w=palm.session.surfacePoint(actor,uint32_t(i));
            const glm::vec3 q=local*(w-palm.center);
            dst.hand=std::abs(q.x)<.105f&&std::abs(q.z)<.082f&&q.y>-.06f&&q.y<.169f;
            if(dst.hand)dst.p=axes*(w-origin)*1000.f+glm::vec3(N*.5f,N*.5f,0);
        }
        for(size_t i=0;i+2<triangles.size();i+=3){
            auto& a=projected[triangles[i]];auto& b=projected[triangles[i+1]];auto& c=projected[triangles[i+2]];
            if(!a.hand||!b.hand||!c.hand)continue;
            raster(result,a.p,b.p,c.p);
        }
    }
    void pair(const Palm& a,const Palm& b,const std::string& firstName,const std::string& secondName,const Measure& m){
        const float distance=glm::distance(a.center,b.center);
        if(distance>.32f)return;
        const glm::vec3 n(0,0,1);
        auto na=a.frame*n,nb=b.frame*n;
        const float opposed=glm::dot(na,-nb);
        auto axis=na-nb;
        if(glm::dot(axis,axis)<.01f)axis=b.center-a.center;
        if(glm::dot(axis,axis)<1.e-8f)axis=na;
        axis=glm::normalize(axis);
        auto u=glm::normalize(glm::cross(axis,std::abs(axis.y)>.9f?glm::vec3(0,0,1):glm::vec3(0,1,0)));
        auto axes=glm::transpose(glm::mat3(u,glm::cross(axis,u),axis));
        auto mid=(a.center+b.center)*.5f;
        scan(a,mid,axes,first);scan(b,mid,axes,second);
        int area=0,near=0,through=0;
        float gap=1.e5f,depth=0;
        for(size_t i=0;i<first.size();++i){
            auto l=first[i],r=second[i];
            if(l.lo>=l.hi||r.lo>=r.hi)continue;
            ++area;
            float d=std::max(l.lo-r.hi,r.lo-l.hi);
            gap=std::min(gap,d);
            const float overlap=std::min(l.hi,r.hi)-std::max(l.lo,r.lo);
            depth=std::max(depth,overlap);
            if(d<=1&&d>=-1)++near;
            if(overlap>1)++through;
        }
        out<<m.frame<<','<<m.tick<<','<<m.time<<','<<firstName<<','<<(a.left?"left":"right")
           <<','<<secondName<<','<<(b.left?"left":"right")<<','<<distance*1000<<','<<opposed<<','<<area<<',';
        if(area)out<<gap;
        out<<','<<depth<<','<<near<<','<<through<<'\n';
    }
public:
    explicit PalmAudit(const fs::path& path){
        if(path.empty())return;
        fs::create_directories(path.parent_path());out.open(path);
        ensure(out.good(),"Cannot create palm audit log");
        out<<"frame,tick,time_s,a,a_side,b,b_side,center_mm,opposition,common_mm2,gap_mm,peak_overlap_mm,within_mm2,over_mm2\n"<<std::setprecision(8);
    }
    void sample(const Session& s,const Measure& m){
        if(!out.is_open())return;
        const auto& cast=s.cast;
        for(size_t i=0;i<cast.members.size();++i)for(size_t j=i+1;j<cast.members.size();++j){
            const auto& a=*cast.members[i].character;
            const auto& b=*cast.members[j].character;
            for(bool l:{false,true})for(bool r:{false,true}){
                if(!(l?a.leftArmAvailable():a.rightArmAvailable())||!(r?b.leftArmAvailable():b.rightArmAvailable()))continue;
                pair(Palm::get(s,a,l),Palm::get(s,b,r),cast.names[i],cast.names[j],m);
            }
        }
        ensure(out.good(),"Failed to write palm audit log");
    }
};
} // namespace studio
