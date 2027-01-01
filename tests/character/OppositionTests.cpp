#include "Score.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>

namespace {
using namespace studio;
using glm::vec3;
using glm::quat;
void require(bool ok,const char* error) {if(!ok)throw std::runtime_error(error);}
vec3 point(const Character& c,uint32_t i) {return vec3(c.skinMatrix(i)*c.vertices()[i].position);}
template<class F>void rejects(F test) {
    try{test();}catch(const std::runtime_error&){return;}
    throw std::runtime_error("unvalidated thumb control");
}

void audit(const std::filesystem::path& file) {
    Character baseline,actor;
    baseline.load(file,{.refineThumbOpposition=false});
    actor.load(file);
    const auto slots=actor.skinMatrices().size();
    const auto vertexCount=actor.vertices().size();
    auto clone=actor.instance();
    require(slots==baseline.skinMatrices().size()+actor.oppositionSlots(true)+actor.oppositionSlots(false),
            "unexpected helper count");
    require(!baseline.oppositionSlots(false)&&!baseline.oppositionSlots(true),"disabled opposition modified palette");
    CharacterPose p;
    p.yaw=-.65f;
    p.feet={.5f,0,-.2f};
    std::vector<uint32_t> used;
    std::array<std::vector<glm::uvec3>,2> triangles;
    for(int side=0;side<2;++side) {
        triangles[side]=actor.handTriangles(side!=0);
        require(triangles[side]==baseline.handTriangles(side!=0),"rest hand surface changed");
        for(auto face:triangles[side])for(int j=0;j<3;++j)used.push_back(face[j]);
    }
    std::ranges::sort(used);used.erase(std::unique(used.begin(),used.end()),used.end());
    float restError=0;
    for(int frame=0;frame<20;++frame) {
        p.time=.071f*frame;
        p.bindPose=frame==0;
        p.rightGrip=frame/19.f;p.leftGrip=1-p.rightGrip;
        p.rightFingers[2]=p.leftFingers[3]=.54f;
        actor.update(p);baseline.update(p);
        for(auto i:used)restError=std::max(restError,glm::distance(point(actor,i),point(baseline,i)));
    }
    require(restError<.000002f,"adding support slots changed existing finger animation");
    Animation animation;
    studio::score_test::compileScore(animation,nlohmann::json::parse(R"({"duration":2,"skeleton":{"fingers":[
        {"target":"right.thumb","keys":[{"t":0,"value":0.36}]},
        {"target":"left.index","keys":[{"t":0,"value":0.67}]}]}})"),actor);
    require(animation.hasFingerTrack(false,0)&&animation.hasFingerTrack(true,1)&&
            !animation.hasFingerTrack(true,0)&&!animation.hasFingerTrack(false,1)&&
            !animation.hasFingerTrack(true,6),"incorrect authored control mask");
    p={};p.rightGrip=.39f;p.time=.5f;
    animation.update(actor,p);
    auto preserved=actor.skinMatrices();
    p.rightThumb={glm::angleAxis(1.35f,vec3(1,0,0)),1};
    p.rightThumb.flexion=.70f;
    animation.update(actor,p);
    require(actor.skinMatrices()==preserved,"explicit thumb track was overridden");
    for(float amount:{-.01f,1.16f,std::numeric_limits<float>::quiet_NaN()}){
        p.rightThumb.flexion=amount;
        rejects([&]{actor.update(p);});
    }
    p.rightThumb.flexion=0;
    p.rightThumb.weight=1.1f;
    rejects([&]{actor.update(p);});
    p.rightThumb.weight=std::numeric_limits<float>::quiet_NaN();
    rejects([&]{actor.update(p);});
    p.rightThumb={quat(0,0,0,0),1};
    rejects([&]{actor.update(p);});
    for(float flexion:{0.f,.70f,1.15f})for(int side=0;side<2;++side) {
        p={};
        auto& control=side?p.leftThumb:p.rightThumb;
        vec3 turn{1.49f,.29f,-.18f};
        if(side)turn*=vec3(1,-1,-1);
        control.flexion=flexion;
        control.rotation=glm::angleAxis(glm::length(turn),glm::normalize(turn));
        clone.update(p);
        std::vector<vec3> rest(vertexCount),last(vertexCount);
        for(auto i:used)last[i]=rest[i]=point(clone,i);
        float peak=0,step=0;
        for(int k=0;k<=30;++k) {
            control.weight=k/30.f;
            actor.update(p);
            require(actor.skinMatrices().size()==slots,"palette resized during playback");
            for(auto i:used) {
                auto current=point(actor,i);
                float diff=glm::distance(current,rest[i]);
                require(std::isfinite(diff),"invalid skinned position");
                if(actor.handDigit(i,side)==0)peak=std::max(peak,diff);
                if(actor.handDigit(i,!side)>=0)require(diff<.000001f,"opposition changed the other hand");
                step=std::max(step,glm::distance(current,last[i]));
                last[i]=current;
            }
        }
        require(peak>.028f&&peak<.15f&&step<.008f,"unexpected range of opposition");
        std::vector<float> stretch;
        for(auto t:triangles[side])for(int j=0;j<3;++j) {
            auto a=t[j],b=t[(j+1)%3];
            if(actor.handDigit(a,side)!=0&&actor.handDigit(b,side)!=0)continue;
            float d=glm::distance(rest[a],rest[b]);
            if(d>.00025f)stretch.push_back(glm::distance(last[a],last[b])/d);
        }
        require(stretch.size()>100,"no thumb pad was measured");
        std::ranges::sort(stretch);
        auto p99=stretch[stretch.size()*99/100];
        std::cout<<file.filename().string()<<" left="<<side<<" aliases="<<actor.oppositionSlots(side)
                 <<" flexion="<<flexion<<" displacement_m="<<peak<<" step_m="<<step<<" p99_edge="<<p99
                 <<" max_edge="<<stretch.back()<<" legacy_m="<<restError<<"\n";
        require(p99<1.85f&&stretch.back()<2.4f,"web or index knuckle stretched during opposition");
        p.bindPose=true;
        actor.update(p);baseline.update(p);
        for(auto i:used)require(glm::distance(point(actor,i),point(baseline,i))<.000002f,"bind pose changed");
    }
}
}
int main(int argc,char** argv) {
    try {
        require(argc==2,"opposition_tests ASSET_DIRECTORY");
        for(auto name:{"studio.glb","companion.glb"})audit(std::filesystem::path(argv[1])/name);
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
