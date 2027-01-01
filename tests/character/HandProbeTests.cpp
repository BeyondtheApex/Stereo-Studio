#include "character/HandProbe.hpp"
#include "character/SurfaceAudit.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace studio;
using glm::vec3;
using glm::quat;
using Clock=std::chrono::steady_clock;
void check(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
template<class F> void invalid(F f){
    try{f();}catch(const std::invalid_argument&){return;}
    throw std::runtime_error("accepted invalid probe inputs");
}
struct Body {
    vec3 position,half;
    quat rotation;
    float radius{};
    HandHit sample(const HandProbe& probe,const Character& actor)const{
        return radius>0?probe.sphere(actor,position,radius):probe.box(actor,position,half,rotation);
    }
    SurfaceContact sample(const SurfaceAudit& audit)const{
        return radius>0?audit.sphere(position,radius):audit.box(position,half,rotation);
    }
    void witness(const HandHit& h)const{
        check(std::isfinite(h.gap)&&std::abs(glm::length(h.normal)-1)<.000002f,"invalid normal");
        check(glm::length(h.hand-h.body-h.gap*h.normal)<.000003f,"witness normal and separation disagree");
        check(h.digit>=-1&&h.digit<5,"invalid finger");
        if(radius>0)check(glm::length(h.body-position-radius*h.normal)<.000003f,"sphere witness off surface");
        else{
            const auto d=glm::abs(glm::conjugate(rotation)*(h.body-position))-half;
            check(std::abs(std::max({d.x,d.y,d.z}))<.000003f,"box witness off surface");
        }
    }
    bool edge(const HandHit& h)const{
        auto d=glm::abs(glm::abs(glm::conjugate(rotation)*(h.body-position))-half);
        return (d.x<.00001f)+(d.y<.00001f)+(d.z<.00001f)>=2;
    }
};

CharacterPose reach(bool left,float t){
    CharacterPose p{};
    const float side=left?1.f:-1.f;
    const float turn=1.4f*std::sin(t);
    p.yaw=turn;p.time=t;
    p.feet={.13f*std::sin(t),0,.09f*std::cos(t)};
    const auto q=glm::angleAxis(turn,vec3(0,1,0));
    (left?p.leftTarget:p.rightTarget)=p.feet+q*vec3(side*(.27f+.035f*std::sin(2*t)),
        1.16f+.072f*std::cos(t),.304f+.039f*std::sin(t));
    (left?p.leftWeight:p.rightWeight)=1;
    (left?p.leftRotation:p.rightRotation)=q*glm::angleAxis(1.19f+.17f*std::sin(t),vec3(1,0,0));
    (left?p.leftRotationWeight:p.rightRotationWeight)=1;
    auto& fingers=left?p.leftFingers:p.rightFingers;
    for(int d=0;d<5;++d)fingers[d]=.12f+.09f*std::sin((1+d)*t);
    return p;
}

struct Report {
    double delta{},low=1,high=-1;
    int edges{},passed{},penetrations{};
    std::vector<double> time;
    void compare(SurfaceAudit& audit,const Character& actor,const Body& body,const HandHit& h){
        body.witness(h);
        audit.refit(actor);
        auto exact=body.sample(audit);
        const auto err=std::abs(exact.gap-h.gap);
        check(std::isfinite(err)&&err<.000001,"different result from full mesh");
        delta=std::max(delta,err);
        if(!body.radius&&body.edge(h))++edges;
        low=std::min(low,exact.gap);high=std::max(high,exact.gap);
        if(exact.gap<0)++penetrations;
        if(exact.gap>=0&&exact.gap<=.0008)++passed;
        check(audit.sphere(h.hand,0).gap<.000003,"witness off hand surface");
    }
    void log(const char* label){
        std::cout<<label<<" min_mm="<<low*1000<<" max_mm="<<high*1000<<" exact_error_mm="<<delta*1000
            <<" box_edges="<<edges<<" penetrations="<<penetrations<<" on_surface="<<passed;
        if(!time.empty()){
            std::ranges::sort(time);
            std::cout<<" query_us="<<time[time.size()/2]<<","<<time[time.size()*95/100]<<","<<time.back();
        }
        std::cout<<'\n';
    }
};

void checkPose(Character& actor,HandProbe& probe,bool left,int count) {
    SurfaceAudit audit;audit.bind(actor,LimbSection::Hand,left);
    check(audit.triangleCount()==probe.triangleCount()&&probe.storageBytes()>0,"incomplete hand topology");
    Report report[2];
    auto shared=probe;
    auto other=actor.instance();
    for(int i=0;i<count;++i){
        const float t=i*6.2831853f/count;
        auto p=reach(left,t);
        p.feet={1.73f*std::sin(3*t),-.23f*std::cos(t),1.83f*std::cos(t)};
        p.height=1.72f+.21f*std::cos(2*t);
        p.yaw=1.7f*std::sin(2*t);
        auto& fingers=left?p.leftFingers:p.rightFingers;
        for(int d=0;d<5;++d)fingers[d]=.47f+.46f*std::sin((2+d)*t);
        (left?p.leftThumb:p.rightThumb)={glm::angleAxis(.9f*std::sin(3*t),vec3(1,0,0)),.71f,.78f};
        actor.update(p);
        const auto palm=left?actor.leftHand():actor.rightHand();
        const auto q=left?actor.leftPalmRotation():actor.rightPalmRotation();
        for(int j=0;j<2;++j){
            const vec3 offset{.041f*std::sin(3*t),.021f+.049f*std::cos(2*t),.026f+.031f*std::cos(5*t)};
            Body body{palm+q*offset,i%3==0?vec3(.007f,.011f,.003f):vec3(.064f,.047f,.018f),
                      q*glm::angleAxis(t,glm::normalize(vec3(.31f,1,.71f))),j?.024f:0.f};
            auto start=Clock::now();
            auto h=body.sample(probe,actor);
            report[j].time.push_back(std::chrono::duration<double,std::micro>(Clock::now()-start).count());
            report[j].compare(audit,actor,body,h);
            (void)body.sample(shared,other);
            if(!body.radius)body.rotation=-body.rotation;
            auto r=body.sample(shared,actor);
            check(r.gap==h.gap&&r.hand==h.hand&&r.body==h.body&&r.normal==h.normal&&r.digit==h.digit,
                  "probe retained pose-dependent state");
        }
    }
    report[0].log("box");report[1].log("sphere");
    check(report[0].edges>0&&report[0].penetrations>0&&report[0].high>0,"missing box edge or sign case");
    check(report[1].penetrations>0&&report[1].high>0,"missing sphere sign case");
}

// A moving support near a reachable palm. An edge and a sphere exercise
// witnesses that are not on the plane under the centre of the palm.
void correct(Character& actor,const HandProbe& probe,bool left,int count){
    SurfaceAudit audit;audit.bind(actor,LimbSection::Hand,left);
    actor.cacheArms(true);
    for(int j=0;j<3;++j){
        Report before,after;
        int rounds[7]{};
        float largestShift=0;
        for(int i=0;i<count;++i){
            const float t=i*6.2831853f/count;
            auto p=reach(left,t);
            actor.update(p);
            const auto palm=left?actor.leftHand():actor.rightHand();
            const auto q=left?actor.leftPalmRotation():actor.rightPalmRotation();
            const auto axes=q*glm::angleAxis(.12f+.19f*std::sin(3*t),glm::normalize(vec3(.85f,1,.8f)));
            const vec3 size=j==1?vec3(.025f,.018f,.009f):vec3(.061f,.052f,.014f);
            const vec3 offset{.014f*std::sin(3*t)+(j==1?.042f:0.f),.021f+.021f*std::cos(2*t),
                              size.z+.024f+.008f*std::cos(4*t)+(j==2?.035f:0)};
            Body body{palm+axes*offset,size,axes,j==2?.049f:0.f};
            auto fromCenter=glm::conjugate(axes)*(palm-body.position);
            auto outside=fromCenter-glm::clamp(fromCenter,-size,size);
            auto approach=glm::length(outside)>.0001f?axes*glm::normalize(outside):-q*vec3(0,0,1);
            auto& target=left?p.leftTarget:p.rightTarget;
            const auto original=target;
            auto h=body.sample(probe,actor);
            before.compare(audit,actor,body,h);
            int n=0;
            auto start=Clock::now();
            for(;n<6&&std::abs(h.gap-.00035f)>.00018f;++n){
                auto normal=h.normal;
                const float align=glm::dot(h.normal,approach);
                float distance=.00035f-h.gap;
                if(j!=2&&h.gap<-.00025f){
                    normal=approach;
                    distance=std::max(.0035f,distance/std::clamp(align,.42f,1.f));
                }
                target+=std::clamp(distance,-.019f,.019f)*normal;
                if(!actor.redirectArm(left,p))actor.update(p);
                h=body.sample(probe,actor);
            }
            after.time.push_back(std::chrono::duration<double,std::micro>(Clock::now()-start).count());
            largestShift=std::max(largestShift,glm::distance(target,original));
            ++rounds[n];
            if(h.gap<0||h.gap>.0008)
                std::cout<<"residual i="<<i<<" error_mm="<<h.gap*1000<<" shift="<<glm::distance(target,original)*1000<<'\n';
            after.compare(audit,actor,body,h);
        }
        std::cout<<"shape="<<j<<" rounds=";
        for(auto n:rounds)std::cout<<n<<",";
        std::cout<<" travel_mm="<<largestShift*1000<<'\n';
        before.log("before");after.log("after");
        check(after.passed==count,"reachable target did not reach 0 to 0.8 mm clearance");
    }
}

// A saturated limb cannot satisfy the target. The query must keep
// reporting real clearance rather than treating a desired anchor as skin.
void outOfReach(Character& actor,const HandProbe& probe,bool left){
    auto p=reach(left,.41f);
    auto& target=left?p.leftTarget:p.rightTarget;
    const auto origin=target;
    const auto direction=glm::normalize(vec3(left?.3f:-.3f,.46f,1));
    target=origin+2.f*direction;
    actor.update(p);
    Body body{target+.1f*direction,vec3(.03f),quat(1,0,0,0)};
    SurfaceAudit audit;
    audit.bind(actor,LimbSection::Hand,left);
    for(int i=0;i<6;++i){
        auto h=body.sample(probe,actor);
        body.witness(h);
        audit.refit(actor);
        check(h.gap>.5f&&std::abs(body.sample(audit).gap-h.gap)<.000002,
              "unreachable target reported as a contact");
        target-=.019f*h.normal;
        if(!actor.redirectArm(left,p))actor.update(p);
    }
}
}
int main(int argc,char** argv)try{
    check(argc>=2,"missing asset directory");
    constexpr int count=144;
    Character first,second;
    first.load(std::filesystem::path(argv[1])/"studio.glb");
    second.load(std::filesystem::path(argv[1])/"companion.glb");
    HandProbe probe;
    check(!probe.triangleCount()&&std::isinf(probe.sphere(first,{},.02f).gap),"unbound probe returned hit");
    for(auto* item:{&first,&second})for(bool left:{false,true}){
        auto& actor=*item;
        auto started=Clock::now();
        probe.bind(actor,left);
        const auto cost=std::chrono::duration<double,std::micro>(Clock::now()-started);
        std::cout<<(item==&first?"studio":"companion")<<" left="<<left<<" bytes="<<probe.storageBytes()
                 <<" triangles="<<probe.triangleCount()<<" bind_us="<<cost.count()<<'\n';
        invalid([&]{probe.box(item==&first?second:first,{},vec3(.05f));});
        invalid([&]{probe.sphere(actor,{},0);});
        invalid([&]{probe.sphere(actor,vec3(std::numeric_limits<float>::quiet_NaN()),.01f);});
        invalid([&]{probe.box(actor,{},vec3(0));});
        invalid([&]{probe.box(actor,{},vec3(.1f),{.1f,.1f,.1f,.1f});});
        checkPose(actor,probe,left,count);
        correct(actor,probe,left,count);
        outOfReach(actor,probe,left);
    }
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
