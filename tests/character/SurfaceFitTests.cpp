#include "character/SurfaceFit.hpp"
#include "character/SurfaceAudit.hpp"
#include <iostream>
#include <numbers>
#include <stdexcept>

namespace {
using namespace studio;
using glm::vec3;
using glm::quat;

void check(bool ok,const char* text){if(!ok)throw std::runtime_error(text);}

CharacterPose poseAt(float t,bool left){
    CharacterPose p;
    p.time=t;p.yaw=1.4f*std::sin(t);
    p.feet={.13f*std::sin(t),0,.09f*std::cos(t)};
    const auto frame=glm::angleAxis(p.yaw,vec3(0,1,0));
    (left?p.leftTarget:p.rightTarget)=p.feet+frame*vec3(
        (left?1.f:-1.f)*(.27f+.035f*std::sin(2*t)),1.16f+.072f*std::cos(t),.304f+.039f*std::sin(t));
    (left?p.leftWeight:p.rightWeight)=1;
    (left?p.leftRotation:p.rightRotation)=frame*glm::angleAxis(1.19f+.17f*std::sin(t),vec3(1,0,0));
    (left?p.leftRotationWeight:p.rightRotationWeight)=1;
    auto& curl=left?p.leftFingers:p.rightFingers;
    for(int i=0;i<5;++i)curl[i]=.12f+.09f*std::sin((1+i)*t);
    return p;
}

void plate(Character& actor,const HandProbe& probe,SurfaceAudit& audit,bool left,int shape,int count,bool reorder=true){
    double low=1,high=-1;
    float jump=0,travel=0;
    int maximum=0,missed=0;
    vec3 previous{};
    for(int i=0;i<count;++i){
        const float t=2*std::numbers::pi_v<float>*i/count;
        auto p=poseAt(t,left);
        actor.update(p);
        const auto palm=left?actor.leftHand():actor.rightHand();
        const auto hand=left?actor.leftPalmRotation():actor.rightPalmRotation();
        const auto axes=hand*glm::angleAxis(.12f+.19f*std::sin(3*t),glm::normalize(vec3(.85f,1,.8f)));
        const vec3 half=shape==0?vec3(.061f,.052f,.014f):shape==1?vec3(.025f,.018f,.009f):vec3(.013f,.015f,.003f);
        const vec3 offset{.014f*std::sin(3*t)+(shape==1?.042f:shape==0?0.f:.033f),
                          .021f+.021f*std::cos(2*t),half.z+.024f+.008f*std::cos(4*t)};
        ContactObject object{palm+axes*offset,half,axes};
        // Reorder equivalent box axes between consecutive samples. A world
        // trajectory cannot depend on which local axis stores its thickness.
        for(int permute=0;reorder&&permute<i%3;++permute){
            object.rotation=object.rotation*quat(.5f,.5f,.5f,.5f);
            object.half={object.half.y,object.half.z,object.half.x};
        }
        auto& target=left?p.leftTarget:p.rightTarget;
        auto sample=[&]{return probe.box(actor,object.position,object.half,object.rotation);};
        auto hit=sample();
        SurfaceFit fit;
        fit.begin(object,palm,hand,target,hit.gap,.00035f,.065f,1.f);
        int n=0;
        for(;n<SurfaceFit::maxSteps&&fit.update(hit,n);++n){
            target=fit.target();
            if(!actor.redirectArm(left,p))actor.update(p);
            hit=sample();
        }
        audit.refit(actor);
        const auto gap=audit.box(object.position,object.half,object.rotation).gap;
        check(std::isfinite(gap)&&std::abs(gap-hit.gap)<.000002,"independent skin check disagrees");
        low=std::min(low,gap);
        high=std::max(high,gap);
        if(std::abs(gap-.00035)>.00018){
            std::cerr<<"sample="<<i<<" gap_mm="<<1000*gap<<" passes="<<n<<'\n';
            ++missed;
        }
        maximum=std::max(maximum,n);
        travel=std::max(travel,glm::length(fit.shift));
        if(i)jump=std::max(jump,glm::distance(previous,fit.shift));
        previous=fit.shift;
    }
    std::cout<<"side="<<left<<" shape="<<shape<<" reorder="<<reorder<<" samples="<<count<<" misses="<<missed
             <<" range_mm="<<1000.*low<<".."<<1000.*high<<" max_passes="<<maximum
             <<" travel_mm="<<1000*travel<<" step_mm="<<1000*jump<<'\n';
    check(missed==0,"plate contact lost or penetrating");
    check(travel<=.065001f&&jump<.0028f*960/count,"plate correction jumped or exceeded its bound");
}

void bounded(){
    SurfaceFit fit;
    const ContactObject ball{{},vec3{},quat(1,0,0,0),.022f};
    const auto hand=quat(1,0,0,0);
    HandHit hit{.1f,{},{},{0,0,-1}};
    fit.begin(ball,{0,0,-.12f},hand,{},hit.gap,.001f,.01f,.5f);
    check(fit.update(hit,0)&&std::abs(glm::length(fit.shift)-.005f)<1.e-6f,"travel control");
    check(!fit.update(hit,1),"stationary bound must end a solve");
    fit.begin(ball,{0,0,-.12f},hand,{},hit.gap,.001f,.01f,0);
    check(!fit.update(hit,0)&&fit.shift==vec3(0),"zero weight");
    check(!fit.update({},0),"missing geometry");
    const ContactObject board{{},{.245f,.018f,.052f},hand,0};
    // An edge contact on the side of the board must not slide the wrist
    // laterally as the depth varies by microns on either side of 0.25 mm.
    for(float gap:{-.000012f,-.000229f,-.000249f,-.000251f,-.000314f}){
        fit.begin(board,{0,.046f,0},hand,{},gap,.00068f,.012f,1);
        check(fit.update(HandHit{gap,{},{},{0,0,-1}},0),"stalled at orthogonal face");
        check(fit.shift.y>0&&fit.shift.x==0&&fit.shift.z==0,"slid sideways along a shallow edge");
        if(gap>-.00002f)check(fit.shift.y<.002f,"overshot a shallow edge");
    }
}
}
int main(int argc,char** argv)try{
    check(argc>=2,"missing asset directory");
    int n=argc>2?std::stoi(argv[2]):144;
    check(n>=48&&n<=960,"use 48 to 960 samples per trajectory");
    bounded();
    for(auto file:{"studio.glb","companion.glb"}){
        Character actor;
        actor.load(std::filesystem::path(argv[1])/file);
        actor.cacheArms(true);
        for(bool left:{false,true}){
            HandProbe probe;
            SurfaceAudit audit;
            probe.bind(actor,left);
            audit.bind(actor,LimbSection::Hand,left);
            for(int shape=0;shape<3;++shape)plate(actor,probe,audit,left,shape,n);
            plate(actor,probe,audit,left,2,n,false);
        }
    }
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
