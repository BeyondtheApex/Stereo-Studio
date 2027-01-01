#pragma once
#include "Session.hpp"
#include <iomanip>

namespace studio {
// Offline audit. Repeat the skin transform on CPU only for an explicit request
// so we can see errors between the actual mesh and an IK or simulation proxy.
class Probes {
    std::ofstream stream;
    void write(glm::vec3 v){stream<<','<<v.x<<','<<v.y<<','<<v.z;}
public:
    explicit Probes(const fs::path& path){
        if(path.empty())return;
        fs::create_directories(path.parent_path());
        stream.open(path);ensure(stream.good(),"Failed to open probe file");
        stream<<"frame,tick,time_s,grabbed,id,grip_fraction";
        for(auto name:{"root","hips","right_sole","left_sole","right_knee","left_knee","right_shoulder","elbow","palm","along","normal","left_palm","ball","proxy"})
            for(auto axis:{"x","y","z"})stream<<','<<name<<'_'<<axis;
        stream<<",right_plant,left_plant,right_error,left_error,hand_ball_gap_m,ball_inside_count,hand_table_gap_m,table_inside_count,ground_y,lowest_x,lowest_y,lowest_z,lowest_local_x,lowest_local_y,lowest_local_z,lowest_vertex,joint0,joint1,weight0,weight1,bind_x,bind_y,bind_z,body_table_inside_count,body_table_overlap_m\n";
        stream<<std::setprecision(9);
    }
    void sample(const Session& s,const Measure& m){
        if(!stream.is_open())return;
        auto& c=s.actor;
        auto right=c.rightLeg(),left=c.leftLeg();
        auto rot=c.rightPalmRotation();
        auto palm=c.rightHand(),prop=s.state.prop.position;
        stream<<m.frame<<','<<m.tick<<','<<m.time<<','<<int(s.state.grabbed)<<','<<s.state.grabbedId<<','<<s.eval.pose.rightGrip;
        for(auto p:{c.root(),c.pelvis(),right.sole,left.sole,right.knee,left.knee,c.rightShoulder(),c.rightElbow(),palm,
                    rot*glm::vec3(0,1,0),rot*glm::vec3(0,0,1),c.leftHand(),prop,m.hand})write(p);
        stream<<','<<int(right.planted)<<','<<int(left.planted)<<','<<right.targetError<<','<<left.targetError;
        float ground=1.e8f,ballGap=1.e8f,tableGap=1.e8f;
        glm::vec3 lowest{};size_t low=0;
        int throughBall=0,throughTable=0,throughBody=0;
        float overlap=0;
        const auto& palette=c.skinMatrices();
        const auto& cfg=s.cfg;
        for(const auto& v:c.vertices()){
            glm::vec4 wp{},rest(glm::vec3(v.position),1);
            if(!c.morphDeltas().empty()){
                const auto row=c.morphRanges().at(size_t(&v-c.vertices().data()));
                for(uint32_t d=0;d<row.y;++d){
                    auto delta=c.morphDeltas().at(row.x+d).position;
                    rest+=glm::vec4(glm::vec3(delta),0)*c.morphWeights().at(size_t(delta.w));
                }
            }
            if(v.uv.w!=0)wp=c.skinMatrix(size_t(&v-c.vertices().data()))*rest;
            else for(int k=0;k<4;++k)if(v.weights[k]>0)wp+=palette.at(v.joints[k])*rest*v.weights[k];
            glm::vec3 p(wp);
            ground=std::min(ground,p.y);
            bool hand=s.contact.belongsToHand(size_t(&v-c.vertices().data()));
            if(!hand){
                if(cfg.enableTable){
                    float d=std::min({cfg.tableHalfExtent.x-std::abs(p.x-cfg.tableCenter.x),
                                     cfg.tableHalfExtent.y-std::abs(p.z-cfg.tableCenter.y),
                                     cfg.tableTop-p.y,p.y-(cfg.tableTop-.052f)});
                    overlap=std::max(overlap,d);throughBody+=d>.002f;
                }
                continue;
            }
            glm::vec3 delta=p-palm;
            if(glm::dot(delta,delta)>.16f*.16f)continue;
            if(cfg.enableProp){
                float gap=glm::distance(p,prop)-cfg.propRadius;
                throughBall+=(gap<-.002f);ballGap=std::min(ballGap,gap);
            }
            if(cfg.enableTable&&std::abs(p.x-cfg.tableCenter.x)<cfg.tableHalfExtent.x&&
               std::abs(p.z-cfg.tableCenter.y)<cfg.tableHalfExtent.y){
                float gap=p.y-cfg.tableTop;
                throughTable+=(gap<-.002f);if(gap<tableGap){tableGap=gap;lowest=p;low=size_t(&v-c.vertices().data());}
            }
        }
        auto gap=[&](float v){stream<<',';if(v<1.e8f)stream<<v;};
        gap(ballGap);stream<<','<<throughBall;gap(tableGap);stream<<','<<throughTable;gap(ground);write(lowest);write(glm::conjugate(rot)*(lowest-palm));
        auto& vertex=c.vertices()[low];
        stream<<','<<low<<','<<vertex.joints.x<<','<<vertex.joints.y<<','<<vertex.weights.x<<','<<vertex.weights.y;
        write(glm::vec3(vertex.position));stream<<','<<throughBody<<','<<overlap<<'\n';
        ensure(stream.good(),"Failed to write probe samples");
    }
};
} // namespace studio
