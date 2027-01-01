#pragma once
#include "ContactArea.hpp"
#include "Session.hpp"
#include "SolidLog.hpp"
#include "character/SurfaceAudit.hpp"
#include <iomanip>

namespace studio {
// Offline measurements on the deformed hand. Each triangle belongs to one
// digit (majority skin label), or to the palm when no digit is dominant.
class FingerAudit {
    struct Part {
        SurfaceAudit mesh;
        double step=-1.;
        std::vector<glm::uvec3> triangles;
    };
    struct Hand {
        std::vector<uint32_t> source;
        std::vector<glm::vec3> position,previous;
        std::vector<float> distance;
        std::array<Part,6> parts;
        void bind(const Character& actor,bool left){
            const auto triangles=actor.sectionTriangles(LimbSection::Hand,left);
            std::vector<uint32_t> remap(actor.vertices().size(),~0u);
            for(auto f:triangles){
                int a=actor.handDigit(f.x,left),b=actor.handDigit(f.y,left),c=actor.handDigit(f.z,left);
                int finger=(a==b||a==c)?a:(b==c?b:-1);
                for(int i=0;i<3;++i){
                    auto& slot=remap.at(f[i]);
                    if(slot==~0u){slot=uint32_t(source.size());source.push_back(f[i]);}
                    f[i]=slot;
                }
                parts.at(size_t(finger+1)).triangles.push_back(f);
            }
            position.resize(source.size());
            for(auto& part:parts)if(!part.triangles.empty())part.mesh.bind(part.triangles,source.size());
        }
        void refit(const Session& s,const Character& actor){
            for(size_t i=0;i<source.size();++i)position[i]=s.surfacePoint(actor,source[i]);
            for(auto& part:parts)if(!part.triangles.empty())part.mesh.refit(position);
        }
        // Compare identical skin vertices in the moving palm's coordinates.
        // A change of which triangle is closest must not register as a jump.
        void track(const Character& actor,bool left){
            const auto palm=left?actor.leftHand():actor.rightHand();
            const auto local=glm::conjugate(left?actor.leftPalmRotation():actor.rightPalmRotation());
            const bool first=previous.empty();
            previous.resize(source.size());
            distance.resize(source.size());
            for(size_t i=0;i<source.size();++i){
                const auto point=local*(position[i]-palm);
                if(!first)distance[i]=glm::distance(previous[i],point);
                previous[i]=point;
            }
            if(!first)for(auto& part:parts){
                float peak=0;
                for(auto f:part.triangles)
                    peak=std::max({peak,distance[f.x],distance[f.y],distance[f.z]});
                part.step=peak;
            }
        }
        std::array<double,3> area(const Part& part,glm::dvec3 center,double radius)const{
            std::array<double,3> result{};
            for(const auto& f:part.triangles){
                const auto a=glm::dvec3(position[f.x])-center;
                const auto b=glm::dvec3(position[f.y])-center;
                const auto c=glm::dvec3(position[f.z])-center;
                const auto outside=glm::max(glm::dvec3(0),glm::max(glm::min(a,glm::min(b,c)),-glm::max(a,glm::max(b,c))));
                if(glm::dot(outside,outside)>(radius+.001)*(radius+.001))continue;
                result[0]+=audit::areaInsideSphere(a,b,c,radius);
                result[1]+=audit::areaInsideSphere(a,b,c,radius+.00025);
                result[2]+=audit::areaInsideSphere(a,b,c,radius+.001);
            }
            return result;
        }
    };
    std::ofstream out;
    SolidLog solids;
    std::vector<Hand> hands;
    uint64_t epoch=~uint64_t(0);
public:
    explicit FingerAudit(const fs::path& file,const fs::path& digitFile={}):solids(digitFile,true){
        if(file.empty())return;
        if(!file.parent_path().empty())fs::create_directories(file.parent_path());
        out.open(file);
        ensure(out.good(),"Cannot open finger audit");
        out<<"frame,tick,epoch,time_s,name,hand,digit,grabbed,gap_mm,crossings,inside_mm2,within_025_mm2,within_1_mm2,"
             "x,y,z,pressure_strength,preload_mm,pressure_path,fallback,vertices,faces,iterations\n";
        out<<std::setprecision(11);
    }
    void sample(const Session& s,const Measure& m,const DrawState& draw){
        const bool pressure=out.is_open()&&s.cfg.enableProp;
        if(!pressure&&!solids.enabled())return;
        const auto& cast=s.cast;
        if(s.epoch!=epoch){
            epoch=s.epoch;hands.clear();hands.resize(2*cast.members.size());
            for(size_t h=0;h<hands.size();++h)hands[h].bind(*cast.members[h/2].character,h%2!=0);
        }
        const glm::dvec3 center(s.state.prop.position);
        const double radius=s.cfg.propRadius;
        static constexpr const char* labels[]={"palm","thumb","index","middle","ring","little"};
        static constexpr const char* paths[]={"idle","sparse","full"};
        static constexpr const char* reasons[]={"none","requested","directed","uncalibrated","radius","scale","load","pose","coverage","unsafe"};
        const PressureResult empty{};
        for(size_t h=0;h<hands.size();++h){
            auto& hand=hands[h];
            const auto& actor=*cast.members[h/2].character;
            hand.refit(s,actor);
            if(solids.enabled())hand.track(actor,h%2!=0);
            if(!pressure)continue;
            const auto& compression=h==0?s.compression:empty;
            for(size_t i=0;i<hand.parts.size();++i){
                const auto& part=hand.parts[i];
                if(part.triangles.empty())continue;
                const auto hit=part.mesh.sphere(center,radius);
                const auto area=hit.gap<.001?hand.area(part,center,radius):std::array<double,3>{};
                out<<m.frame<<','<<m.tick<<','<<s.epoch<<','<<m.time<<','<<cast.names[h/2]<<','<<(h%2?"left":"right")
                   <<','<<labels[i]<<','<<(s.state.grabbed&&s.state.grabbedId==propBody)<<','<<hit.gap*1000<<','<<hit.crossings
                   <<','<<area[0]*1e6<<','<<std::max(0.,area[1]-area[0])*1e6<<','<<std::max(0.,area[2]-area[0])*1e6
                   <<','<<hit.a.x<<','<<hit.a.y<<','<<hit.a.z<<','<<compression.packet.profile.y
                   <<','<<compression.packet.law.x*1000<<','<<paths[size_t(compression.path)]
                   <<','<<reasons[size_t(compression.fallback)]<<','<<compression.vertices<<','<<compression.triangles
                   <<','<<compression.passes<<'\n';
            }
        }
        solids.sample(s,m,draw,[&](const auto& emit){
            for(size_t h=0;h<hands.size();++h){
                const auto& parts=hands[h].parts;
                for(size_t i=0;i<parts.size();++i){
                    if(parts[i].triangles.empty())continue;
                    emit(h/2,h%2!=0,labels[i],parts[i].mesh,parts[i].step);
                }
            }
        });
        if(pressure)ensure(out.good(),"Failed to write finger audit");
    }
};
}
