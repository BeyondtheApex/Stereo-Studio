#include "Score.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
namespace {
using namespace studio;
using Json=nlohmann::json;
using glm::vec3;
using Clock=std::chrono::steady_clock;
void expect(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}

CharacterPose pose(int index,float duration){
    const int frame=(index*103)%257;
    const float u=float(frame)/256.f;
    CharacterPose p;
    p.time=duration*u;
    p.yaw=u*5-2.f;p.feet={.25f*u,-.04f,.10f*u};
    p.height=1.6f+.26f*u;
    p.rightWeight=.7f;p.leftWeight=.45f;
    p.rightTarget={-.17f,1.27f,.29f};p.leftTarget={.32f,1.12f,.31f};
    p.rightElbowWeight=.72f;p.rightElbowTarget={-.42f,.91f,0};
    p.leftElbowWeight=.45f;p.leftElbowTarget={.48f,.95f,-.04f};
    p.rightElbowArc=3.5f+.30f*u;p.leftElbowOffset=.09f-.3f*u;
    p.rightGrip=.57f;p.leftGrip=.28f;p.rightFingers[2]=.4f;
    p.leftThumb={glm::angleAxis(.78f,vec3(1,0,0)),.67f};
    p.lookTarget={.27f,1.31f,.36f};p.trackEyes=true;p.lookWeight=.78f;
    p.torsoRotation={.24f*u,.08f,.03f};
    return p;
}

bool destination(CharacterPose& p,int index){
    const float u=.17f*index+.23f*p.time;
    const bool left=index%2!=0;
    const glm::quat frame=glm::angleAxis(p.yaw,vec3(0,1,0));
    const float side=left?1.f:-1.f;
    (left?p.leftTarget:p.rightTarget)=p.feet+frame*vec3(side*.32f+.17f*std::sin(u),1.18f+.19f*std::cos(u),.35f+.21f*std::sin(2*u));
    (left?p.leftWeight:p.rightWeight)=float((index/2)%4)/3.f;
    (left?p.leftRotationWeight:p.rightRotationWeight)=float((index+1)%5)/4.f;
    (left?p.leftSupination:p.rightSupination)=float(index%13)/12.f;
    (left?p.leftRotation:p.rightRotation)=frame*glm::angleAxis(1.25f*u,glm::normalize(vec3(1,.2f,.37f)));
    return left;
}

float compare(const Character& a,const Character& b){
    const auto& x=a.skinMatrices();
    const auto& y=b.skinMatrices();
    expect(x.size()==y.size(),"palette size changed");
    expect(a.morphWeights()==b.morphWeights(),"endpoint changed shape weights");
    float error=glm::distance(a.sleeveBlend(),b.sleeveBlend());
    for(size_t i=0;i<x.size();++i)for(int j=0;j<4;++j){
        const auto d=glm::distance(x[i][j],y[i][j]);
        expect(std::isfinite(d),"invalid matrix after endpoint update");
        error=std::max(error,d);
    }
    for(const auto& d:{a.leftPalmRotation()-b.leftPalmRotation(),a.rightPalmRotation()-b.rightPalmRotation()})
        error=std::max(error,glm::length(d));
    for(const auto& v:{a.leftHand()-b.leftHand(),a.rightHand()-b.rightHand(),a.gazeDirection()-b.gazeDirection(),
        a.leftLeg().sole-b.leftLeg().sole,a.rightLeg().sole-b.rightLeg().sole,a.eyeCenter()-b.eyeCenter()})
        error=std::max(error,glm::length(v));
    return error;
}

void parity(const Character& asset,const Json& scene,const char* name){
    Character full=asset.instance(),fast=asset.instance();
    Animation player,layer;
    studio::score_test::compileScore(player,scene,full);
    studio::score_test::compileScore(layer,scene,fast);
    const float duration=scene.value("duration",4.f);
    float worst=0;
    fast.cacheArms(true);
    expect(!fast.redirectArm(false,{}),"accepted a redirect before the first full sample");
    for(int i=0;i<257;++i){
        auto p=pose(i,duration);
        layer.update(fast,p);
        const bool gaze=i%3==0;
        const vec3 look={-.34f,1.4f,.31f};
        if(gaze)fast.trackGaze(look,.72f);
        for(int j=0;j<9;++j){
            const bool left=destination(p,j);
            player.update(full,p);
            if(gaze)full.trackGaze(look,.72f);
            expect(fast.redirectArm(left,p),"missing arm snapshot");
            worst=std::max(worst,compare(full,fast));
            // Repeated evaluation with partial IK and curled fingers should
            // match a fresh full sample, including synthetic thumb matrices.
            expect(fast.redirectArm(left,p),"snapshot exhausted by repeated update");
            worst=std::max(worst,compare(full,fast));
        }
    }
    std::cout<<name<<" redirect_samples="<<257*9*2<<" max_error="<<worst<<'\n';
    expect(worst<=1.e-6f,"arm refresh diverged from full sampling");
    auto bad=pose(0,duration);
    bad.leftTarget.x=std::numeric_limits<float>::quiet_NaN();
    const auto old=fast.skinMatrices();
    bool rejected=false;
    try{fast.redirectArm(true,bad);}catch(const std::runtime_error&){rejected=true;}
    expect(rejected&&fast.skinMatrices()==old,"invalid endpoint corrupted the last pose");
    CharacterPose bind;bind.bindPose=true;
    layer.update(fast,bind);
    expect(!fast.redirectArm(true,{}),"bind pose retained a stale arm cache");
    layer.update(fast,{});
    fast.cacheArms(false);
    expect(!fast.redirectArm(true,{}),"disabled arm cache is still accessible");
    expect(!full.redirectArm(false,{}),"cache crossed an instance boundary");
}

void measure(const Character& asset,const Json& scene,const char* name){
    Character actor=asset.instance();
    Animation layer;
    studio::score_test::compileScore(layer,scene,actor);
    constexpr int count=768;
    constexpr int repeats=5;
    std::array<std::array<double,repeats>,5> average{};
    float duration=scene.value("duration",4.f);
    float checksum=0.f;
    for(int i=0;i<repeats;++i)for(int j=0;j<5;++j){
        int test=(j+2*i)%5;
        actor.cacheArms(test==1||test==3||test==4);
        auto p=pose(0,duration);
        layer.update(actor,p);
        const auto start=Clock::now();
        for(int f=0;f<count;++f){
            if(test!=4){
                p=pose(f,duration);
                layer.update(actor,p);
            }
            if(test>=2){
                bool left=destination(p,f);
                if(test==2)layer.update(actor,p);
                else if(!actor.redirectArm(left,p))throw std::runtime_error("timed redirect unavailable");
            }
            checksum+=actor.rightHand().x;
        }
        average[test][i]=std::chrono::duration<double,std::micro>(Clock::now()-start).count()/count;
    }
    std::cout<<name<<" median_us";
    int i=0;
    for(auto label:{"full","capture","full_twice","capture_plus_arm","arm_only"}){
        auto& values=average[i++];
        std::sort(values.begin(),values.end());
        std::cout<<" "<<label<<"="<<values[repeats/2];
    }
    std::cout<<" checksum="<<checksum<<'\n';
}
}
int main(int argc,char** argv)try{
    expect(argc==2,"project directory required");
    const std::filesystem::path root=argv[1];
    for(bool alternate:{false,true}){
        const auto file=alternate?"companion.glb":"studio.glb";
        Character c;c.load(root/"assets"/"characters"/file);
        std::cout<<file<<'\n';
        auto performance=Json::parse(std::ifstream(root/"authoring"/"performance.ir.json"));
        auto steps=Json::parse(std::ifstream(root/"authoring"/"examples"/(alternate?"locomotion-companion.ir.json":"locomotion.ir.json")));
        steps["skeleton"]["fingers"]=Json::parse(R"([{"target":"right.index","keys":[{"t":0,"value":0.21},{"t":1.7,"value":0.47}]}])");
        parity(c,Json::object(),"idle");
        parity(c,performance,"layers");
        parity(c,steps,"steps");
        measure(c,Json::object(),"idle");
        measure(c,steps,"steps");
    }
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';return 1;
}
