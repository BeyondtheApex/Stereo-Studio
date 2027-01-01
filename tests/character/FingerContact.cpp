#include "runtime/Contact.hpp"
#include "character/SurfaceAudit.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <map>
#include <stdexcept>

namespace {
using namespace studio;
using glm::vec3;
using Face=glm::uvec3;
using Key=std::array<int,3>;
void expect(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}

// Find physical peaks in the open scan before consulting the fitted digit
// labels. A simple left-to-right slice can include a long neighbour's side
// edge and claim contact even when the little finger is a centimetre away.
std::array<vec3,5> tips(const Character& actor,std::span<const Face> faces,std::vector<vec3>& rest){
    const auto palm=actor.rightHand();
    const auto inv=glm::conjugate(actor.rightPalmRotation());
    auto key=[&](uint32_t i){
        const auto p=glm::ivec3(glm::round(rest[i]*100000.f));
        return Key{p.x,p.y,p.z};
    };
    std::map<Key,float> highest;
    for(auto f:faces){
        for(int j=0;j<3;++j)rest[f[j]]=inv*(actor.surfacePoint(f[j])-palm);
        const float y=std::max({rest[f.x].y,rest[f.y].y,rest[f.z].y});
        for(int j=0;j<3;++j){
            auto& h=highest[key(f[j])];
            h=std::max(h,y);
        }
    }
    std::map<Key,uint32_t> peaks;
    for(auto f:faces)for(int j=0;j<3;++j){
        const auto i=f[j];
        if(rest[i].y>.062f&&rest[i].y>=highest.at(key(i))-.0000001f)peaks.try_emplace(key(i),i);
    }
    expect(peaks.size()==5,"open palm must have five separate tips");
    std::array<vec3,5> out{};
    int d=0;
    for(auto it=peaks.rbegin();it!=peaks.rend();++it,++d){
        expect(actor.handDigit(it->second,false)==d,"physical tip assigned to another digit");
        out[d]=rest[it->second];
    }
    return out;
}

struct Part {
    std::vector<Face> all,end,cap;
    SurfaceAudit mesh,distal,tip;
    void bind(size_t count){
        expect(!cap.empty()&&end.size()>cap.size()&&all.size()>end.size(),"incomplete fingertip topology");
        mesh.bind(all,count);distal.bind(end,count);tip.bind(cap,count);
    }
    void refit(std::span<const vec3> points){
        mesh.refit(points);distal.refit(points);tip.refit(points);
    }
};

// An accelerating sphere can cross the thumb while the physical hand is
// already rising. Check every simulation step so a 30 Hz replay cannot hide
// an up/down reversal between adjacent displayed frames.
void acceleratedExit(Character& actor,ContactHand& contact,Evaluation& eval,const Animation& clips){
    const auto& cfg=eval.scene.physics;
    const float r=cfg.propRadius;
    SurfaceAudit surface;
    surface.bind(actor,LimbSection::Hand,false);
    float dip=0,step=0,minimum=1,fourSteps=0;
    for(float acceleration:{16.f,26.f,34.f}){
        const float yaw=.065f*(acceleration-25.f);
        const auto facing=glm::angleAxis(yaw,vec3(0,1,0));
        const auto origin=facing*vec3(-.15f,1.225f,.366f);
        PhysicsState state{};
        contact.reset();
        float highest=-1;
        std::array<vec3,4> old{};
        vec3 last{};
        for(int i=-16;i<25;++i){
            const float t=std::max(0.f,i*cfg.fixedDt);
            const auto travel=vec3(.12f*t+.5f*acceleration*t*t,.11f*t,.15f*t);
            state.prop.position=origin+facing*travel;
            state.hand.position=origin+facing*vec3(-.05f*t,r+.044f+1.3f*t*t,0);
            state.grabbed=i<0;state.grabbedId=state.grabbed?propBody:noBody;
            contact.advance(state,cfg,nullptr);
            if(i<-4)continue;
            auto& p=eval.pose;
            p={};p.time=.5f;p.yaw=yaw;
            p.rightTarget=state.hand.position;p.rightWeight=1;
            p.rightElbowTarget=facing*vec3(-.44f,.98f,-.025f);p.rightElbowWeight=.48f;
            contact.solve(actor,clips,eval,state,nullptr,true);
            const auto palm=actor.rightHand();
            const auto index=(i+4)%4;
            if(i>=0){
                step=std::max(step,glm::distance(palm,last));
                fourSteps=std::max(fourSteps,glm::distance(palm,old[index]));
                dip=std::max(dip,highest-palm.y);
                surface.refit(actor);
                minimum=std::min(minimum,float(surface.sphere(state.prop.position,r).gap));
            }
            highest=std::max(highest,palm.y);
            old[index]=last=palm;
        }
    }
    std::cout<<"accelerated r="<<r<<" drop_mm="<<dip*1000<<" step_mm="<<step*1000
             <<" four_steps_mm="<<fourSteps*1000<<" min_mm="<<minimum*1000<<'\n';
    expect(minimum>0,"accelerating prop penetrated the hand");
    expect(dip<.006f&&step<.010f&&fourSteps<.027f,"rebound during a rising release");
}

void run(const Character& asset,float radius) {
    auto actor=asset.instance();
    const size_t count=actor.vertices().size();
    const auto faces=actor.handTriangles(false);
    std::vector<vec3> rest(count),points(count),previous(count);
    const auto apex=tips(actor,faces,rest);
    std::array<Part,5> hand;
    for(auto f:faces){
        const int d=actor.handDigit(f.x,false);
        // Ignore faces crossing a shared web when testing interpenetration.
        if(d<0||d!=actor.handDigit(f.y,false)||d!=actor.handDigit(f.z,false))continue;
        auto& part=hand[d];
        part.all.push_back(f);
        float far=0;
        for(int j=0;j<3;++j)far=std::max(far,glm::distance(rest[f[j]],apex[d]));
        if(far<=.018f)part.end.push_back(f);
        if(far<=.009f)part.cap.push_back(f);
    }
    for(auto& part:hand)part.bind(count);
    SurfaceAudit surface;
    surface.bind(faces,count);

    Evaluation eval;
    auto& cfg=eval.scene.physics;
    cfg.enableTable=cfg.enablePad=false;
    cfg.fixedDt=1.f/120.f;
    cfg.propRadius=radius;
    Animation clips;
    ContactHand solver;
    PressureProbe probe;
    solver.calibrate(actor,cfg);
    ContactHand::preparePressure(probe,actor,cfg);
    acceleratedExit(actor,solver,eval,clips);
    solver.reset();
    PhysicsState state{};
    std::array<float,5> tipGap{},endGap{};
    float minimum=1,maximumStep=0,maximumPalm=0;
    size_t intersections=0;
    vec3 last{};
    int held=0;
    for(int tick=0;tick<=122;++tick){
        const float t=tick*cfg.fixedDt;
        const float progress=glm::smoothstep(.17f,.80f,t);
        const auto center=glm::mix(vec3(-.28f,1.083f,.31f),vec3(-.106f,1.252f,.397f),progress);
        const float free=std::max(0.f,t-.8f);
        state.prop.position=center+vec3(free*1.26f,-4.9f*free*free,0);
        state.hand.position=center+vec3(-.09f*free,radius+.042f+.24f*free,0);
        state.grabbed=tick<96;state.grabbedId=state.grabbed?propBody:noBody;
        solver.advance(state,cfg,nullptr);
        if(tick<12||(tick<93&&tick%6))continue;
        auto& pose=eval.pose;
        pose={};pose.time=t;pose.rightWeight=1;pose.rightTarget=state.hand.position;
        pose.rightElbowTarget={-.44f,.98f,-.025f};pose.rightElbowWeight=.48f;
        solver.solve(actor,clips,eval,state,nullptr,true);
        auto pressure=solver.pressure(actor,probe,state,cfg);
        expect(pressure.packet.active()==state.grabbed,"pressure persisted after release or never engaged");
        for(auto i:probe.vertices())points[i]=probe.point(actor,i,pressure.packet);
        surface.refit(points);
        auto contact=surface.sphere(state.prop.position,radius);
        minimum=std::min(minimum,float(contact.gap));
        for(auto& part:hand)part.refit(points);
        for(size_t i=0;i<hand.size();++i){
            const auto& part=hand[i];
            for(size_t j=0;j<i;++j)intersections+=part.mesh.query(hand[j].mesh).crossings;
            if(state.grabbed){
                const auto gap=[&](const SurfaceAudit& s){return float(s.sphere(center,radius).gap);};
                tipGap[i]=std::max(tipGap[i],gap(part.tip));
                endGap[i]=std::max(endGap[i],gap(part.distal));
            }else{
                for(auto f:part.end)for(int j=0;j<3;++j)
                    maximumStep=std::max(maximumStep,glm::distance(points[f[j]],previous[f[j]]));
                maximumPalm=std::max(maximumPalm,glm::distance(actor.rightHand(),last));
            }
        }
        if(state.grabbed)++held;
        last=actor.rightHand();points.swap(previous);
    }
    std::cout<<"r="<<radius<<" held="<<held<<" crossing_pairs="<<intersections
             <<" gap_mm="<<minimum*1000<<" palm_mm="<<maximumPalm*1000
             <<" tip_step_mm="<<maximumStep*1000<<" cap_mm=";
    for(auto v:tipGap)std::cout<<v*1000<<",";
    std::cout<<" end_mm=";
    for(auto v:endGap)std::cout<<v*1000<<",";
    std::cout<<'\n';
    expect(held==17&&intersections==0,"two independent digits cut through one another");
    expect(minimum>0,"hand penetrated the sphere");
    // The soft face of the thumb should carry load near its tip. The fourth
    // and fifth fingers may bear less load than the opposing three.
    expect(tipGap[0]<.0015f&&endGap[0]<.0005f,"thumb failed to oppose on its pad");
    expect(endGap[1]<.0007f&&endGap[2]<.0007f,"index or middle pad missed the prop");
    expect(endGap[3]<.006f&&endGap[4]<.0015f&&tipGap[4]<.0035f,"outer finger floated off the prop");
    expect(maximumStep<.030f&&maximumPalm<.011f,"release caused a fingertip or wrist jump");
}
}
int main(int argc,char** argv)try{
    expect(argc==2,"finger_contact_tests ASSET_DIRECTORY");
    for(auto name:{"studio.glb","companion.glb"}){
        Character actor;
        actor.load(std::filesystem::path(argv[1])/name);
        std::cout<<name<<'\n';
        for(float radius:{.065f,.052f})run(actor,radius);
    }
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
