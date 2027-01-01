#include "character/Character.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace studio;
using glm::vec3;
void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
constexpr vec3 X(1,0,0),Y(0,1,0),Z(0,0,1);

void test(const std::filesystem::path& file){
    Character c;c.load(file);
    CharacterPose p;
    p.time=.45f;
    c.update(p);
    const auto ls=c.leftShoulder(),rs=c.rightShoulder();
    const auto length=glm::distance(ls,c.leftElbow())+glm::distance(c.leftElbow(),c.leftWrist())+
                      glm::distance(c.leftWrist(),c.leftHand());
    p.leftWeight=p.rightWeight=1;
    p.leftTarget=ls+vec3(0,-.12f,length+.053f);
    p.rightTarget=rs+vec3(0,-.16f,.28f);
    c.update(p);
    const auto a=c.rightLeg().sole,b=c.leftLeg().sole,pelvis=c.pelvis();
    const auto idle=c.skinMatrices();
    float before=glm::distance(p.leftTarget,c.leftHand());
    const auto beyond=c.palmReach(true,p.leftTarget),near=c.palmReach(true,c.leftShoulder());
    check(beyond&&beyond->saturated()&&beyond->distance>beyond->maximum&&beyond->error==before,
          "far target not reported");
    check(near&&near->saturated()&&near->distance<near->minimum,"near target not reported");
    bool rejected=false;
    try{(void)c.palmReach(false,{0,std::numeric_limits<float>::infinity(),0});}
    catch(const std::runtime_error&){rejected=true;}
    check(rejected,"non-finite palm target accepted");
    p.reach.weight=1;c.update(p);
    const float after=glm::distance(p.leftTarget,c.leftHand());
    const auto restored=c.palmReach(true,p.leftTarget);
    check(restored&&!restored->saturated()&&restored->error==after,"stale limit after assisted motion");
    const auto delta=c.reachAdjustment();
    std::cout<<file.filename()<<" single_m="<<before<<" -> "<<after<<" torso="
             <<delta.torso.x<<","<<delta.torso.y<<","<<delta.torso.z
             <<" clavicle="<<glm::length(delta.shoulders[1])<<" ";
    check(before>.05f&&after<.00001f,"single reach failed");
    check(glm::distance(c.rightHand(),p.rightTarget)<.00001f,"unconstrained side lost a target");
    check(c.rightLeg().sole==a&&c.leftLeg().sole==b&&c.pelvis()==pelvis,"upper body moved support");
    p.reach.weight=0;c.update(p);
    check(c.skinMatrices()==idle,"zero assist did not restore authored frame");
    p.rightTarget=rs+vec3(0,-.12f,length+.053f);
    p.reach.weight=1;c.update(p);
    const float both=std::max(glm::distance(c.leftHand(),p.leftTarget),glm::distance(c.rightHand(),p.rightTarget));
    std::cout<<"both_m="<<both<<" ";
    check(both<.00002f,"symmetric reach failed");
    const auto hero=c.skinMatrices();
    c.cacheArms(true);c.update(p);
    check(!c.redirectArm(true,p),"partial cache accepted a torso dependency");
    const auto point=c.leftHand();
    const auto shoulder=c.leftShoulder();
    for(float yaw:{-3.05f,-1.54f,.01f,.61f,1.92f,2.98f}){
        auto scene=p;
        const auto q=glm::angleAxis(yaw,Y);
        scene.feet={-1.2f,.039f,2.1f};scene.yaw=yaw;
        scene.leftTarget=scene.feet+q*p.leftTarget;
        scene.rightTarget=scene.feet+q*p.rightTarget;
        c.update(scene);
        check(glm::distance(c.leftHand(),scene.feet+q*point)<.00002f,"hand depends on heading");
        check(glm::distance(c.leftShoulder(),scene.feet+q*shoulder)<.00005f,"torso depends on heading");
    }
    float peak=0,peakElbow=0,drift=0;
    vec3 prev{},prevElbow{};int step=-1;float extension=0;
    for(int i=0;i<=1200;++i){
        auto pose=p;
        const float t=i/1200.f;
        pose.leftTarget=ls+vec3(.18f*t,-.09f,.36f+.38f*t);
        pose.rightTarget=rs+vec3(-.055f,-.08f,.58f-.22f*t);
        c.update(pose);
        const auto& adj=c.reachAdjustment();
        check(glm::length(vec3(adj.torso.x,0,adj.torso.z))<=pose.reach.bend+.00001f&&
              std::abs(adj.torso.y)<=pose.reach.turn+.00001f,"exceeded torso bounds");
        for(auto v:adj.shoulders)check(glm::length(v)<=pose.reach.shoulder+.00001f,"exceeded shoulder bounds");
        if(i){
            peak=std::max(peak,glm::distance(prev,c.leftShoulder()));
            if(const auto d=glm::distance(prevElbow,c.leftElbow());d>peakElbow){
                peakElbow=d;step=i;extension=glm::distance(pose.leftTarget,c.leftShoulder())-length;
            }
        }
        prev=c.leftShoulder();prevElbow=c.leftElbow();
        drift=std::max(drift,glm::distance(c.rightHand(),pose.rightTarget));
    }
    std::cout<<"delta_m="<<peak<<" elbow_m="<<peakElbow<<" at="<<step<<" extension="<<extension<<" other_error="<<drift<<"\n";
    check(peak<.001f&&peakElbow<.0015f&&drift<.00002f,"shoulder or elbow discontinuity");
    c.update(p);
    check(c.skinMatrices()==hero,"reach depended on previous frame");
    // With no leverage budget the optional distance ramp can be compared
    // directly against its two analytic endpoints, including the hard pin.
    auto limit=p;
    limit.reach.bend=limit.reach.turn=limit.reach.shoulder=0;
    limit.reach.softness=.008f;
    limit.leftTarget=ls+length*Z;
    c.update(limit);
    const float soft=glm::distance(c.leftHand(),limit.leftTarget);
    limit.reach.softness=0;c.update(limit);
    check(soft>.0019f&&soft<.0022f&&glm::distance(c.leftHand(),limit.leftTarget)<.0001f,
          "extension buffering or hard pin lost its endpoint");
    limit.reach.softness=.008f;limit.leftTarget-=.01f*Z;c.update(limit);
    check(glm::distance(c.leftHand(),limit.leftTarget)<.00001f,"softness leaked into ordinary reach");
    auto bad=p;bad.reach.bend=NAN;
    bool reject=false;
    try{c.update(bad);}catch(const std::exception&){reject=true;}
    check(reject,"invalid bend limit");
    for(float strength:{0.f,1.f}){
        using Clock=std::chrono::steady_clock;
        p.reach.weight=strength;
        auto start=Clock::now();float sum=0;
        for(int i=0;i<4000;++i){p.time=i/120.f;c.update(p);sum+=c.leftShoulder().z;}
        std::cout<<"assist="<<strength<<" ns="<<std::chrono::duration<double,std::nano>(Clock::now()-start).count()/4000
                 <<" checksum="<<sum<<"\n";
    }
}
}
int main(int argc,char** argv){
    try{
        check(argc==2,"expected character directory");
        for(auto name:{"studio.glb","companion.glb"})test(std::filesystem::path(argv[1])/name);
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
    return 0;
}
