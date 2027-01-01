#pragma once
#include "Session.hpp"
#include <charconv>
#include <string>
#include <type_traits>

namespace studio {
// Optional skeletal audit. Sampling these landmarks never reads a GPU buffer.
class ActorLog {
    std::ofstream out;
    std::string row;

    // Keep the existing nine significant digits, including exponents and
    // signed zero. Format the row once instead of entering the stream for
    // each individual component of every landmark.
    template<class T> void field(const T& value){
        if(!row.empty())row.push_back(',');
        if constexpr(std::is_convertible_v<const T&,std::string_view>)row.append(value);
        else if constexpr(std::is_same_v<T,bool>)row.push_back(value?'1':'0');
        else{
            char buffer[32];
            std::to_chars_result written;
            if constexpr(std::is_floating_point_v<T>)
                written=std::to_chars(buffer,buffer+sizeof(buffer),double(value),std::chars_format::general,9);
            else written=std::to_chars(buffer,buffer+sizeof(buffer),value);
            ensure(written.ec==std::errc{},"Cannot format actor landmark");
            row.append(buffer,written.ptr);
        }
    }
    template<class... T> void fields(const T&... values){(field(values),...);}
public:
    explicit ActorLog(const fs::path& path){
        if(path.empty())return;
        fs::create_directories(path.parent_path());
        out.open(path);ensure(out.good(),"Cannot open actor log");
        out<<"frame,tick,epoch,time_s,animation_s,name,local_s,yaw";
        for(const char* key:{"root","pelvis","eyes","gaze","target","right_sole","left_sole",
                             "right_shoulder","right_elbow","right_wrist","right_palm","right_fingers","right_normal",
                             "left_shoulder","left_elbow","left_wrist","left_palm","left_fingers","left_normal"})
            for(const char* axis:{"x","y","z"})out<<','<<key<<'_'<<axis;
        out<<",right_plant,left_plant,right_error,left_error,attention,right_sleeve,left_sleeve";
        out<<",right_reach,right_goal_x,right_goal_y,right_goal_z,left_reach,left_goal_x,left_goal_y,left_goal_z"
           <<",camera_pivot_x,camera_pivot_y,camera_pivot_z,camera_eye_x,camera_eye_y,camera_eye_z,focus_m,convergence_m,headset"
           <<",reach_assist,reach_torso_x,reach_torso_y,reach_torso_z"
           <<",reach_right_x,reach_right_y,reach_right_z,reach_left_x,reach_left_y,reach_left_z"
           <<",right_surface_x,right_surface_y,right_surface_z,left_surface_x,left_surface_y,left_surface_z";
        for(const char* side:{"right","left"})
            for(const char* field:{"available","minimum","maximum","distance","error","saturated"})
                out<<','<<side<<"_palm_"<<field;
        out<<'\n';
        row.reserve(2048);
    }
    void sample(const Session& s,const Measure& m){
        if(!out.is_open())return;
        auto& cast=s.cast;
        for(size_t i=0;i<cast.members.size();++i){
            auto& c=*cast.members[i].character;
            const auto& pose=i?cast.roles[i-1].pose.pose:s.eval.pose;
            row.clear();
            fields(m.frame,m.tick,s.epoch,m.time,m.animationSeconds,cast.names[i],pose.time,c.rootYaw());
            const auto r=c.rightLeg(),l=c.leftLeg();
            auto a=c.rightPalmRotation(),b=c.leftPalmRotation();
            float weight=cast.gazes.empty()?0:cast.gazes[i].weight;
            glm::vec3 y(0,1,0),z(0,0,1);
            for(auto p:{c.root(),c.pelvis(),c.eyeCenter(),c.gazeDirection(),weight>0?cast.gazes[i].target:pose.lookTarget,
                        r.sole,l.sole,c.rightShoulder(),c.rightElbow(),c.rightWrist(),c.rightHand(),a*y,a*z,
                        c.leftShoulder(),c.leftElbow(),c.leftWrist(),c.leftHand(),b*y,b*z})
                fields(p.x,p.y,p.z);
            fields(r.planted,l.planted,r.targetError,l.targetError,weight,c.sleeveBlend().x,c.sleeveBlend().y);
            auto point=[&](glm::vec3 p){fields(p.x,p.y,p.z);};
            const auto& constraints=cast.direction.constraints;
            for(size_t arm=2*i;arm<2*i+2;++arm){
                const auto link=constraints.empty()?Direction::Constraint{}:constraints[arm];
                field(link.weight);
                point(link.target);
            }
            point(s.sampleCamera.pivot);point(s.sampleCamera.eye());
            fields(s.focusDistance,s.sampleCamera.convergence,s.headsetActive,pose.reach.weight);
            const auto& adjustment=c.reachAdjustment();
            point(adjustment.torso);
            for(auto v:adjustment.shoulders)point(v);
            for(size_t arm=2*i;arm<2*i+2;++arm)point(constraints.empty()?glm::vec3(0):constraints[arm].shift);
            for(size_t arm=2*i;arm<2*i+2;++arm){
                const auto link=constraints.empty()?Direction::Constraint{}:constraints[arm];
                auto result=link.weight>0?c.palmReach(arm%2!=0,link.target+link.shift):std::nullopt;
                const auto range=result.value_or(PalmReach{});
                fields(result.has_value(),range.minimum,range.maximum,range.distance,range.error,range.saturated());
            }
            row.push_back('\n');
            out.write(row.data(),std::streamsize(row.size()));
        }
        ensure(out.good(),"Failed to write actor log");
    }
};
} // namespace studio
