#include "runtime/Contact.hpp"
#include "character/SurfaceAudit.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace studio;
using glm::vec3;

void expect(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}

// Exercise high and low reaches while the sphere crosses the forearm's
// preferred bend plane. Measure the skin using full triangle surfaces,
// independently of the contact solver's reduced vertex supports.
void traverse(Character& c,float radius,float height){
    Animation clips;
    Evaluation eval;
    auto& cfg=eval.scene.physics;
    cfg.propRadius=radius;
    cfg.enableTable=false;
    cfg.enablePad=false;
    cfg.fixedDt=1.f/120.f;
    ContactHand hand;
    hand.calibrate(c,cfg);
    SurfaceAudit skin,cuff;
    skin.bind(c,LimbSection::Hand,false);
    cuff.bind(c,LimbSection::Forearm,false);
    PhysicsState s{};
    s.grabbed=true;
    s.grabbedId=propBody;
    float minimum=1,maximum=-1,sleeve=1,elbowJump=0,palmJump=0,peak=0;
    vec3 lastPalm{},lastElbow{};
    constexpr int samples=103;
    for(int i=0;i<=samples;++i){
        const float u=float(i)*6.283185307f/samples;
        const vec3 center={-.226f+.093f*std::sin(u),1.15f+.096f*std::sin(2*u+.55f),.327f+.057f*std::cos(u)};
        const vec3 normal=glm::normalize(vec3(.10f*std::cos(2*u),1,.11f*std::sin(u-.25f)));
        s.prop.position=center;
        s.hand.position=center+normal*(radius+.042f);
        for(int step=0;step<(i==0?24:4);++step)hand.advance(s,cfg,nullptr);
        auto& p=eval.pose;
        p={};p.time=.5f;p.height=height;
        p.rightTarget=s.hand.position;p.rightWeight=1;
        p.rightElbowTarget={-.44f,.98f,-.025f};
        p.rightElbowWeight=.5f+.23f*std::sin(u);
        const auto request=p;
        hand.solve(c,clips,eval,s,nullptr,true);
        expect(p.rightElbowTarget==request.rightElbowTarget&&p.rightElbowWeight==request.rightElbowWeight&&
               p.rightElbowArc==request.rightElbowArc,"grip replaced the authored elbow control");
        expect(p.leftElbowOffset==0&&p.leftTarget==request.leftTarget,"grip changed the other arm");
        skin.refit(c);cuff.refit(c);
        const float gap=float(skin.sphere(center,radius).gap),arm=float(cuff.sphere(center,radius).gap);
        minimum=std::min(minimum,gap);
        maximum=std::max(maximum,gap);
        sleeve=std::min(sleeve,arm);
        peak=std::max(peak,std::abs(p.rightElbowOffset));
        if(i){
            elbowJump=std::max(elbowJump,glm::distance(c.rightElbow(),lastElbow));
            palmJump=std::max(palmJump,glm::distance(c.rightHand(),lastPalm));
        }
        lastElbow=c.rightElbow();lastPalm=c.rightHand();
    }
    std::cout<<"radius="<<radius<<" height="<<height<<" hand_mm="<<minimum*1000<<","<<maximum*1000
             <<" sleeve_mm="<<sleeve*1000<<" peak_offset="<<peak<<" elbow_step_mm="<<elbowJump*1000
             <<" palm_step_mm="<<palmJump*1000<<'\n';
    expect(minimum>-.00035f&&maximum<.00035f,"lost skin contact with held sphere");
    expect(sleeve>-.0004f,"forearm enters held sphere");
    expect(elbowJump<.030f&&palmJump<.019f,"discontinuous grip correction");
}

void bilateral(Character& c){
    CharacterPose p;
    p.time=.68f;
    p.rightTarget={-.24f,1.14f,.34f};p.leftTarget={.24f,1.14f,.34f};
    p.rightWeight=p.leftWeight=1;
    p.rightElbowTarget={-.47f,.92f,0};p.leftElbowTarget={.47f,.92f,0};
    p.rightElbowWeight=p.leftElbowWeight=.62f;
    c.update(p);
    const auto right=c.rightElbow(),left=c.leftElbow();
    for(bool mirror:{false,true}){
        auto q=p;
        auto& offset=mirror?q.leftElbowOffset:q.rightElbowOffset;
        offset=mirror?.24f:-.24f;
        c.update(q);
        const auto shoulder=mirror?c.leftShoulder():c.rightShoulder();
        const auto center=mirror?p.leftTarget:p.rightTarget;
        const auto axis=glm::normalize(center-shoulder);
        const auto before=mirror?left:right;
        const auto moved=shoulder+glm::angleAxis(offset,axis)*(before-shoulder);
        expect(glm::distance(moved,mirror?c.leftElbow():c.rightElbow())<.00002f,"lost additive elbow correction");
        expect(glm::distance(mirror?right:left,mirror?c.rightElbow():c.leftElbow())<.00002f,"other arm inherited the correction");
        expect(glm::distance(c.rightHand(),p.rightTarget)<.00002f&&glm::distance(c.leftHand(),p.leftTarget)<.00002f,
               "elbow correction displaced a reachable palm");
        offset=std::numeric_limits<float>::quiet_NaN();
        bool invalid=false;
        try{c.update(q);}catch(const std::runtime_error&){invalid=true;}
        expect(invalid,"nonfinite elbow offset accepted");
    }
}


// A controller may hold the wrist across the approach direction. Outside
// faces on the side of a finger are not part of the automatic pad sweep.
void controlled(Character& c){
    ContactHand hand;
    Animation clips;
    Evaluation eval;
    auto& cfg=eval.scene.physics;
    cfg.propRadius=.065f;cfg.handRadius=.040f;cfg.fixedDt=1.f/120.f;
    cfg.enableTable=true;cfg.enablePad=false;
    cfg.tableCenter={.25f,.60f};cfg.tableHalfExtent={.65f,.38f};cfg.tableTop=.85f;
    hand.calibrate(c,cfg);
    SurfaceAudit skin;skin.bind(c,LimbSection::Hand,false);
    float minimum=1,maximum=-1,step=0;
    vec3 last{};
    for(float yaw:{0.f,.27f,-.27f}){
        hand.reset();
        const auto turn=glm::angleAxis(yaw,vec3(0,1,0));
        for(int i=0;i<63;++i){
            PhysicsState s{};
            s.prop.position={.25f,.915f,.60f};
            s.hand.position=s.prop.position+vec3(0,.105f,0);
            s.grabbed=i%9>0&&i%9<5;s.grabbedId=s.grabbed?propBody:noBody;
            hand.advance(s,cfg,nullptr);
            auto& p=eval.pose;
            p={};p.time=i*cfg.fixedDt;p.yaw=yaw;
            p.feet=s.prop.position+turn*vec3(.27f,-1.015f,-.35f);
            p.rightTarget=s.hand.position;p.rightWeight=1;
            p.lookTarget=s.prop.position;
            const float side=glm::radians(90.f+9.f*std::sin(i*.161f));
            const auto rotation=turn*glm::angleAxis(side,vec3(0,1,0));
            p.rightRotation=rotation;p.rightRotationWeight=1;
            hand.solve(c,clips,eval,s,nullptr,false);
            expect(p.rightRotation==rotation&&p.rightRotationWeight==1,"controller rotation was overwritten");
            skin.refit(c);
            const auto gap=float(skin.sphere(s.prop.position,cfg.propRadius).gap);
            minimum=std::min(minimum,gap);
            if(s.grabbed)maximum=std::max(maximum,gap);
            if(i)step=std::max(step,glm::distance(last,c.rightHand()));
            last=c.rightHand();
        }
    }
    std::cout<<"controlled_mm="<<minimum*1000<<","<<maximum*1000<<" step_mm="<<step*1000<<'\n';
    expect(minimum>=0,"side of controller hand crosses the sphere");
    expect(maximum<.00035f&&step<.018f,"lost side grip or jumped on release");
}

// A departing body can move either away from the hand or back along the
// arm. Include the first fixed step at both ownership transitions.
void release(Character& c,float radius){
    ContactHand hand;
    Animation clips;
    Evaluation eval;
    auto& cfg=eval.scene.physics;
    cfg.propRadius=radius;cfg.fixedDt=1.f/120.f;
    cfg.enableTable=cfg.enablePad=false;
    hand.calibrate(c,cfg);
    SurfaceAudit palm,sleeve;
    palm.bind(c,LimbSection::Hand,false);
    sleeve.bind(c,LimbSection::Forearm,false);
    float gap=1,arm=1,elbowStep=0,palmStep=0,drop=0;
    for(int index:{16,50,54,58}){
        const float u=index*6.283185307f/103;
        const vec3 center={-.226f+.093f*std::sin(u),1.15f+.096f*std::sin(2*u+.55f),.327f+.057f*std::cos(u)};
        const vec3 normal=glm::normalize(vec3(.10f*std::cos(2*u),1,.11f*std::sin(u-.25f)));
        for(auto velocity:{vec3(0),vec3(1.35f,0,0),vec3(-1.35f,0,0),vec3(0,0,.95f),vec3(0,0,-.95f)}){
            hand.reset();
            PhysicsState state{};
            vec3 lastPalm{},lastElbow{};
            for(int i=-24;i<=38;++i){
                const float dt=std::max(0.f,float(i))*cfg.fixedDt;
                const float approach=.05f*(1-glm::smoothstep(-24.f,-12.f,float(i)));
                state.prop.position=center+dt*velocity-vec3(0,4.85f*dt*dt,0);
                state.hand.position=center+normal*(radius+.042f+dt*.24f+approach);
                state.grabbed=i>=-12&&i<0;
                state.grabbedId=state.grabbed?propBody:noBody;
                hand.advance(state,cfg,nullptr);
                auto& p=eval.pose;
                p={};p.time=.5f;p.rightWeight=1;p.rightTarget=state.hand.position;
                p.rightElbowTarget={-.44f,.98f,-.025f};p.rightElbowWeight=.5f+.23f*std::sin(u);
                hand.solve(c,clips,eval,state,nullptr,true);
                palm.refit(c);sleeve.refit(c);
                gap=std::min(gap,float(palm.sphere(state.prop.position,radius).gap));
                arm=std::min(arm,float(sleeve.sphere(state.prop.position,radius).gap));
                if(i>-24){
                    const float step=glm::distance(lastElbow,c.rightElbow());
                    elbowStep=std::max(elbowStep,step);
                    if(velocity==vec3(0))drop=std::max(drop,step);
                    palmStep=std::max(palmStep,glm::distance(lastPalm,c.rightHand()));
                }
                lastElbow=c.rightElbow();lastPalm=c.rightHand();
            }
        }
    }
    std::cout<<"release_radius="<<radius<<" min_hand_mm="<<gap*1000<<" min_cuff_mm="<<arm*1000
             <<" elbow_step_mm="<<elbowStep*1000<<" freefall_step_mm="<<drop*1000<<" palm_step_mm="<<palmStep*1000<<'\n';
    expect(arm>=0&&gap>-.00035f,"contact lost clearance on approach or release");
    expect(elbowStep<.032f&&drop<.012f&&palmStep<.015f,"discontinuous movement on approach or release");
}
}
int main(int argc,char** argv)try{
    expect(argc==2,"asset directory required");
    for(auto name:{"studio.glb","companion.glb"}){
        Character c;c.load(std::filesystem::path(argv[1])/name);
        std::cout<<name<<'\n';
        bilateral(c);
        controlled(c);
        for(float radius:{.1f,.065f}){
            for(float height:{1.72f,1.66f,1.78f})traverse(c,radius,height);
            release(c,radius);
        }
    }
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';return 1;
}
