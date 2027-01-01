#pragma once
#include "Session.hpp"
#include "StageAudit.hpp"
#include "SolidLog.hpp"
#include "character/SurfaceAudit.hpp"
#include <fstream>
#include <iomanip>

namespace studio {
// Opt-in geometric diagnostics only. Refit each section once per visible
// pose. A gap between open meshes is unsigned: crossings are reported
// independently. Solid spheres and boxes report signed minimum distances.
class MeshAudit {
    struct Sections {
        std::array<SurfaceAudit,2> hand,leg,forearm;
    };
    std::vector<Sections> actors;
    std::ofstream out;
    SolidLog solids;
    StageAudit stage;
    uint64_t epoch{};
    static const char* side(int i){return i?"left":"right";}
public:
    explicit MeshAudit(const fs::path& path,const fs::path& solidPath={},const fs::path& stagePath={}):solids(solidPath),stage(stagePath){
        if(path.empty())return;
        if(!path.parent_path().empty())fs::create_directories(path.parent_path());
        out.open(path);
        ensure(bool(out),"Cannot create mesh audit");
        out<<"frame,tick,time_s,name,hand,other,section,side,gap_mm,intersections,crossings,a_x,a_y,a_z,b_x,b_y,b_z,triangle_a,triangle_b\n"<<std::setprecision(12);
    }
    void sample(const Session& session,const Measure& m,const DrawState& draw){
        const bool forearms=solids.enabled()||stage.enabled();
        if(!out.is_open()&&!forearms)return;
        const auto& cast=session.cast;
        if(epoch!=session.epoch||actors.size()!=cast.members.size()){
            epoch=session.epoch;actors.clear();actors.resize(cast.members.size());
            if(stage.enabled())stage.bind(session);
            for(size_t i=0;i<actors.size();++i){
                const auto& c=*cast.members[i].character;
                for(int s=0;s<2;++s){
                    actors[i].hand[s].bind(c,LimbSection::Hand,s!=0);
                    if(out.is_open())actors[i].leg[s].bind(c,LimbSection::WholeLeg,s!=0);
                    if(forearms)actors[i].forearm[s].bind(c,LimbSection::Forearm,s!=0);
                }
            }
        }
        for(size_t i=0;i<actors.size();++i){
            const auto& c=*cast.members[i].character;
            for(int s=0;s<2;++s){
                if(i==0&&s==0&&session.compression.packet.active())
                    actors[i].hand[s].refit(c,*session.pressure,session.compression.packet);
                else actors[i].hand[s].refit(c);
                if(out.is_open())actors[i].leg[s].refit(c);
                if(forearms){
                    if(i==0&&s==0&&session.compression.packet.active())
                        actors[i].forearm[s].refit(c,*session.pressure,session.compression.packet);
                    else actors[i].forearm[s].refit(c);
                }
            }
        }
        solids.sample(session,m,draw,[&](const auto& emit){
            for(size_t i=0;i<actors.size();++i)for(int h=0;h<2;++h){
                emit(i,h!=0,"hand",actors[i].hand[h]);
                emit(i,h!=0,"forearm",actors[i].forearm[h]);
            }
        });
        if(stage.enabled()){
            stage.refit(draw);
            for(size_t i=0;i<actors.size();++i)for(int h=0;h<2;++h){
                stage.sample(session,m,actors[i].hand[h],cast.names[i],side(h),"hand");
                stage.sample(session,m,actors[i].forearm[h],cast.names[i],side(h),"forearm");
            }
        }
        if(!out.is_open())return;
        for(size_t i=0;i<actors.size();++i)for(int h=0;h<2;++h){
            auto& hand=actors[i].hand[h];
            auto emit=[&](const SurfaceContact& r,const std::string& other,const char* section,const char* which){
                if(!std::isfinite(r.gap))return;
                out<<m.frame<<','<<m.tick<<','<<m.time<<','<<cast.names[i]<<','<<side(h)<<','<<other<<','<<section<<','<<which
                   <<','<<r.gap*1000.<<','<<r.intersections<<','<<r.crossings
                   <<','<<r.a.x<<','<<r.a.y<<','<<r.a.z<<','<<r.b.x<<','<<r.b.y<<','<<r.b.z<<','<<r.triangleA<<',';
                if(r.triangleB!=~0u)out<<r.triangleB;
                out<<'\n';
            };
            for(int s=0;s<2;++s)emit(hand.query(actors[i].leg[s]),cast.names[i],"leg",side(s));
            // Each unordered hand pair only once, including self contacts.
            for(size_t j=i;j<actors.size();++j)for(int s=j==i?h+1:0;s<2;++s)
                emit(hand.query(actors[j].hand[s]),cast.names[j],"hand",side(s));
            if(session.cfg.enableProp)
                emit(hand.sphere(draw.physics.prop.position,session.cfg.propRadius),"","prop","");
        }
        ensure(out.good(),"Failed to write mesh audit");
    }
};
}
