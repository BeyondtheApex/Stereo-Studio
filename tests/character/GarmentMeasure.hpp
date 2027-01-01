#pragma once
#include "character/Animation.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <numeric>
#include <map>

namespace studio::test {
using namespace studio;
using glm::vec3;
using glm::mat4;
using Json=nlohmann::json;
namespace fs=std::filesystem;

inline void require(bool ok,const char* message) {if(!ok)throw std::runtime_error(message);}
struct Vertex {vec3 p,n;};
struct Triangle {
    std::array<uint32_t,3> corner;
    std::array<float,3> lengths;
    float signedArea;
};
struct Stats {size_t reversed{};float stretch99{};};
inline Vertex skinned(const Character& c,uint32_t id) {
    const auto& v=c.vertices()[id];
    auto m=c.skinMatrix(id);
    return {vec3(m*v.position),glm::normalize(glm::mat3(m)*vec3(v.normal))};
}
inline float area(const Vertex& a,const Vertex& b,const Vertex& c) {
    return glm::dot(glm::cross(b.p-a.p,c.p-a.p),a.n+b.n+c.n);
}
// Fixed anatomical windows use bind positions, independent of skin weights
// and the importer's separate geometric classification.
struct Window {
    std::vector<Triangle> triangles;
    std::vector<uint32_t> unique;
    std::vector<Vertex> data;
    std::vector<float> ratios;
    std::vector<std::pair<uint32_t,uint32_t>> seams;
    enum class Area { Waist, Right, Left };
    explicit Window(const Character& actor,Area region=Area::Waist) {
        std::vector<Vertex> bind(actor.vertices().size());
        for(uint32_t i=0;i<bind.size();++i)bind[i]=skinned(actor,i);
        std::vector<int> map(bind.size(),-1);
        const auto& ix=actor.indices();
        auto index=[&](uint32_t id) {
            if(map[id]==-1) {
                map[id]=int(unique.size());
                unique.push_back(id);
                // The diagnostic reads the same bind positions and normals
                // as the skin shader. Reject any facial shape rows here.
                if(!actor.morphRanges().empty())require(actor.morphRanges()[id].y==0,"unexpected morph in garment window");
            }
            return uint32_t(map[id]);
        };
        for(size_t j=0;j+2<ix.size();j+=3) {
            const auto& a=bind[ix[j]];const auto& b=bind[ix[j+1]];const auto& c=bind[ix[j+2]];
            const auto center=(a.p+b.p+c.p)/3.f;
            if(region==Area::Waist) {
                if(std::abs(center.x)>=.19f||center.z<=.055f||center.y<=.81f||center.y>=1.14f)continue;
            } else {
                const float x=region==Area::Left?center.x:-center.x;
                if(x<=.081f||x>=.322f||center.y<=.93f||center.y>=1.33f)continue;
            }
            triangles.push_back({
                {index(ix[j]),index(ix[j+1]),index(ix[j+2])},
                {glm::distance(a.p,b.p),glm::distance(b.p,c.p),glm::distance(c.p,a.p)},area(a,b,c)
            });
        }
        std::map<std::array<float,3>,uint32_t> first;
        for(uint32_t j=0;j<unique.size();++j) {
            const auto& v=actor.vertices()[unique[j]];
            auto p=v.position;
            auto [it,fresh]=first.emplace(std::array<float,3>{p.x,p.y,p.z},j);
            if(!fresh&&glm::vec2(v.uv)!=glm::vec2(actor.vertices()[unique[it->second]].uv))
                seams.emplace_back(j,it->second);
        }
        data.resize(unique.size());ratios.resize(triangles.size());
    }
    Stats measure(const Character& actor) {
        for(size_t i=0;i<unique.size();++i)data[i]=skinned(actor,unique[i]);
        for(auto [a,b]:seams)require(glm::distance(data[a].p,data[b].p)<.0001f,"gap across UV seam");
        Stats stats;
        for(size_t i=0;i<triangles.size();++i) {
            const auto& tri=triangles[i];
            const auto& a=data[tri.corner[0]];
            const auto& b=data[tri.corner[1]];
            const auto& c=data[tri.corner[2]];
            const auto d=area(a,b,c);
            require(std::isfinite(d),"nonfinite triangle");
            stats.reversed+=d*tri.signedArea<0;
            ratios[i]=std::max({glm::distance(a.p,b.p)/std::max(1.e-8f,tri.lengths[0]),
                                glm::distance(b.p,c.p)/std::max(1.e-8f,tri.lengths[1]),
                                glm::distance(c.p,a.p)/std::max(1.e-8f,tri.lengths[2])});
        }
        auto quantile=ratios.begin()+ratios.size()*99/100;
        std::nth_element(ratios.begin(),quantile,ratios.end());
        stats.stretch99=*quantile;
        return stats;
    }
};

// Offline replay covers the transform, elbow, palm and grip controls in the
// regression captures. It does not implement contact response or world logic.
inline void controls(const Json& ir,CharacterPose& pose) {
    if(!ir.contains("tracks"))return;
    for(const auto& track:ir.at("tracks")) {
        const auto& name=track.at("target").get_ref<const std::string&>();
        if(!name.starts_with("actor."))continue;
        const auto& keys=track.at("keys");
        size_t k=0;
        while(k+1<keys.size()&&keys[k+1].at("t").get<float>()<=pose.time)++k;
        const auto& l=keys[k];const auto& r=keys[std::min(k+1,keys.size()-1)];
        float u=0;
        if(&l!=&r) {
            auto t=l.at("t").get<float>();
            u=std::clamp((pose.time-t)/(r.at("t").get<float>()-t),0.f,1.f);
            if(l.at("ease")=="smooth")u=u*u*(3-2*u);
            else if(l.at("ease")=="step")u=0;
            else if(l.at("ease")=="inQuad")u=u*u;
            else if(l.at("ease")=="outQuad")u=u*(2-u);
            else if(l.at("ease")=="inOutCubic")u=u<.5f?4*u*u*u:1-4*(1-u)*(1-u)*(1-u);
            else require(l.at("ease")=="linear","actor curve unsupported by diagnostic");
        }
        auto value=[&](){return glm::mix(l.at("value").get<float>(),r.at("value").get<float>(),u);};
        auto position=[&](){
            vec3 p{};
            for(int i=0;i<3;++i)p[i]=glm::mix(l.at("value")[i].get<float>(),r.at("value")[i].get<float>(),u);
            return p;
        };
        auto orientation=[&](){
            auto read=[](const Json& a){
                const auto& q=a.at("value");
                return glm::normalize(glm::quat(q[3].get<float>(),q[0].get<float>(),q[1].get<float>(),q[2].get<float>()));
            };
            return glm::normalize(glm::slerp(read(l),read(r),u));
        };
        if(name=="actor.height")pose.height=value();
        if(name=="actor.feet")pose.feet=position();
        if(name=="actor.yaw")pose.yaw=value();
        if(name=="actor.rightHand")pose.rightTarget=position();
        if(name=="actor.leftHand")pose.leftTarget=position();
        if(name=="actor.rightWeight")pose.rightWeight=value();
        if(name=="actor.leftWeight")pose.leftWeight=value();
        if(name=="actor.rightGrip")pose.rightGrip=value();
        if(name=="actor.leftGrip")pose.leftGrip=value();
        if(name=="actor.rightElbow")pose.rightElbowTarget=position();
        if(name=="actor.leftElbow")pose.leftElbowTarget=position();
        if(name=="actor.rightElbowWeight")pose.rightElbowWeight=value();
        if(name=="actor.leftElbowWeight")pose.leftElbowWeight=value();
        if(name=="actor.rightElbowArc")pose.rightElbowArc=value();
        if(name=="actor.leftElbowArc")pose.leftElbowArc=value();
        if(name=="actor.rightRotation")pose.rightRotation=orientation();
        if(name=="actor.leftRotation")pose.leftRotation=orientation();
        if(name=="actor.rightRotationWeight")pose.rightRotationWeight=value();
        if(name=="actor.leftRotationWeight")pose.leftRotationWeight=value();
        if(name=="actor.lookAt")pose.lookTarget=position();
        if(name=="actor.lookWeight")pose.lookWeight=value();
    }
}
inline void replay(const Json& ir,double time,CharacterPose& p) {
    p={};p.time=float(time);
    p.rightGrip=.06f;
    controls(ir,p);
    if(!ir.contains("sequence"))return;
    auto& seq=ir.at("sequence");
    for(bool left:{false,true}) {
        if(left&&!seq.contains("left"))continue;
        auto& s=left?seq.at("left"):seq;
        if(!s.contains("replay")||!s.contains("ownership"))continue;
        bool enabled=false;
        for(auto& entry:s.at("ownership"))if(entry.at("at").get<double>()<=time&&time<entry.at("until").get<double>())enabled=true;
        if(!enabled)continue;
        auto& keys=s.at("replay");
        if(time<keys[0].at("at").get<double>())continue;
        size_t i=0;
        while(i+1<keys.size()&&keys[i+1].at("at").get<double>()<=time)++i;
        const auto& a=keys[i];
        const auto& b=keys[std::min(i+1,keys.size()-1)];
        float f=0;
        if(&a!=&b&&s.at("sampling")=="linear")
            f=float((time-a.at("at").get<double>())/(b.at("at").get<double>()-a.at("at").get<double>()));
        float w=std::lerp(a.at("weight").get<float>(),b.at("weight").get<float>(),f);
        auto read=[](const Json& obj){
            auto& x=obj.at("position");return vec3(x[0],x[1],x[2]);
        };
        (left?p.leftTarget:p.rightTarget)=glm::mix(read(a),read(b),f);
        (left?p.leftWeight:p.rightWeight)=w;
        if(left)p.leftGrip=std::lerp(p.leftGrip,a.at("grip").get<bool>()?.62f:.06f,w);
        else p.rightGrip=a.at("grip").get<bool>()?.56f:.06f;
        if(a.contains("rotation")) {
            auto q=[](const Json& x){return glm::normalize(glm::quat(x[3],x[0],x[1],x[2]));};
            glm::quat rot=q(a.at("rotation"));
            if(b.contains("rotation"))rot=glm::normalize(glm::slerp(rot,q(b.at("rotation")),f));
            (left?p.leftRotation:p.rightRotation)=rot;
            (left?p.leftRotationWeight:p.rightRotationWeight)=w;
        }
    }
}
} // namespace studio::test
