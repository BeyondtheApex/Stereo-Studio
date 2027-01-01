#pragma once
#include "Session.hpp"
#include "SurfaceGrid.hpp"
#include <iomanip>

namespace studio {
// Analyze hand support on clothing. No asset work, CPU deformation or
// readback is requested by the regular player. The full mesh stays on GPU.
class LimbAudit : private SurfaceGrid {
    struct Patch {
        std::vector<glm::uvec3> triangles;
        std::vector<glm::vec3> points;
        std::vector<uint32_t> indices;
        void build(const Character& c,LimbSection part,bool left){
            triangles=c.sectionTriangles(part,left);
            std::vector<uint32_t> slots(c.vertices().size(),~0u);
            for(auto& t:triangles)for(int i=0;i<3;i++){
                auto& slot=slots[t[i]];
                if(slot==~0u){
                    slot=uint32_t(indices.size());
                    indices.push_back(t[i]);
                }
                t[i]=slot;
            }
            points.resize(indices.size());
        }
        void scan(const Session& session,const Character& c,glm::vec3 origin,std::vector<Range>& out){
            out.assign(N*N,Range{});
            for(size_t i=0;i<indices.size();++i){
                auto p=1000.f*(session.surfacePoint(c,indices[i])-origin);
                points[i]={p.x+N*.5f,p.z+N*.5f,p.y};
            }
            for(const auto& t:triangles)raster(out,points[t.x],points[t.y],points[t.z]);
        }
    };
    struct Sections {Patch hands[2],legs[2];};
    std::ofstream out;
    std::vector<Sections> actors;
    std::vector<Range> upper,lower;
    uint64_t epoch=~uint64_t(0);

    void sampleActor(const Session& session,const Character& character,Sections& sections,const std::string& name,const Measure& m){
        for(int h=0;h<2;h++){
            if(sections.hands[h].indices.empty())continue;
            const auto origin=h?character.leftHand():character.rightHand();
            bool drawn=false;
            for(int l=0;l<2;l++){
                const auto leg=l?character.leftLeg():character.rightLeg();
                if(!leg.available||sections.legs[l].indices.empty())continue;
                const auto axis=leg.knee-leg.hip;
                const float k=glm::clamp(glm::dot(origin-leg.hip,axis)/std::max(glm::dot(axis,axis),1.e-6f),0.f,1.f);
                if(glm::distance(origin,leg.hip+k*axis)>.42f)continue;
                if(!drawn)sections.hands[h].scan(session,character,origin,upper);
                drawn=true;
                sections.legs[l].scan(session,character,origin,lower);
                int area=0,nearby=0,through=0;
                glm::vec3 location{};
                const auto along=(h?character.leftPalmRotation():character.rightPalmRotation())*glm::vec3(0,1,0);
                float gap=1.e5f,depth=0,heel=1.e5f,palm=1.e5f,fingers=1.e5f,tips=1.e5f;
                for(int i=0;i<N*N;++i){
                    const auto a=upper[i],b=lower[i];
                    if(a.lo>a.hi||b.lo>b.hi)continue;
                    ++area;
                    const float delta=std::max(a.lo-b.hi,b.lo-a.hi);
                    const float overlap=std::min(a.hi,b.hi)-std::max(a.lo,b.lo);
                    const glm::vec3 point(i%N-N*.5f,a.lo,i/N-N*.5f);
                    const float distance=glm::dot(point,along);
                    float& zone=distance<-32?heel:distance<25?palm:distance<60?fingers:tips;
                    zone=std::min(zone,delta);
                    if(delta<gap){
                        gap=delta;
                        location=origin+glm::vec3(i%N-N*.5f,a.lo>=b.lo?b.hi:b.lo,i/N-N*.5f)*.001f;
                    }
                    if(std::abs(delta)<=2)++nearby;
                    if(overlap>1)++through;
                    depth=std::max(depth,overlap);
                }
                if(!area)continue;
                out<<m.frame<<','<<m.tick<<','<<m.time<<','<<name<<','<<(h?"left":"right")<<','<<(l?"left":"right")
                   <<','<<area<<','<<gap<<','<<depth<<','<<nearby<<','<<through
                   <<','<<location.x<<','<<location.y<<','<<location.z;
                for(auto value:{heel,palm,fingers,tips}){
                    out<<',';
                    if(value<1.e5f)out<<value;
                }
                out<<'\n';
            }
        }
    }
public:
    explicit LimbAudit(const fs::path& path){
        if(path.empty())return;
        fs::create_directories(path.parent_path());out.open(path);
        ensure(out.good(),"Cannot create limb audit");
        out<<"frame,tick,time_s,name,hand,thigh,area_mm2,gap_mm,peak_overlap_mm,near_mm2,over_mm2,leg_x,leg_y,leg_z,heel_mm,palm_mm,knuckles_mm,tips_mm\n"<<std::setprecision(9);
    }
    void sample(const Session& session,const Measure& m){
        if(!out.is_open())return;
        const auto& cast=session.cast;
        if(actors.size()!=cast.members.size()||epoch!=session.epoch){
            epoch=session.epoch;
            actors.clear();actors.resize(cast.members.size());
            for(size_t i=0;i<actors.size();++i)for(int side=0;side<2;side++){
                auto& actor=*cast.members[i].character;
                actors[i].hands[side].build(actor,LimbSection::Hand,side!=0);
                actors[i].legs[side].build(actor,LimbSection::UpperLeg,side!=0);
            }
        }
        for(size_t i=0;i<actors.size();++i)
            sampleActor(session,*cast.members[i].character,actors[i],cast.names[i],m);
        ensure(out.good(),"Failed to write limb audit");
    }
};
} // namespace studio
