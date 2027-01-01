#include "Score.hpp"
#include "runtime/Contact.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace studio;
using glm::vec3;
void require(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
struct Skin {
    std::vector<uint32_t> vertices;
    std::vector<int> digit;
    explicit Skin(const Character& c) {
        for(auto tri:c.handTriangles(false))for(int j=0;j<3;++j)vertices.push_back(tri[j]);
        std::ranges::sort(vertices);vertices.erase(std::unique(vertices.begin(),vertices.end()),vertices.end());
        for(auto i:vertices)digit.push_back(c.handDigit(i,false));
    }
    std::array<float,6> gap(const Character& c,vec3 ball,float radius) const {
        std::array<float,6> d;d.fill(100);
        for(size_t k=0;k<vertices.size();++k) {
            auto i=vertices[k];
            auto point=vec3(c.skinMatrix(i)*c.vertices()[i].position);
            auto& min=d[digit[k]<0?5:digit[k]];
            min=std::min(min,glm::distance(point,ball)-radius);
        }
        return d;
    }
};
// Compare with a static box built from the actual PhysX table dimensions.
// The outer edge probes avoid the elbow support mode used over the table.
void tableContact(Character& c,ContactHand& hand) {
    Animation clips;
    Evaluation eval;
    auto& cfg=eval.scene.physics;
    cfg.enableProp=cfg.enablePad=false;
    cfg.tableCenter={.0f,.48f};cfg.tableHalfExtent={.22f,.225f};
    cfg.tableTop=1.08f;
    SceneBody slab;
    slab.id=1;
    slab.position={cfg.tableCenter.x,cfg.tableTop-tableHalfThickness,cfg.tableCenter.y};
    slab.halfExtents={cfg.tableHalfExtent.x,tableHalfThickness,cfg.tableHalfExtent.y};
    PhysicsState state{};
    for(auto probe:{vec3(-.17f,.095f,.335f),vec3(-.286f,-.062f,.325f),vec3(-.281f,-.096f,.33f)}) {
        state.hand.position=probe+vec3(0,cfg.tableTop,0);
        auto pose=[&](bool builtIn) {
            cfg.enableTable=builtIn;
            cfg.bodies.clear();
            if(!builtIn)cfg.bodies.push_back(slab);
            hand.reset();
            auto& p=eval.pose;
            p={};p.rightTarget=state.hand.position;p.rightWeight=1;
            p.rightElbowTarget={-.44f,.98f,-.025f};p.rightElbowWeight=.48f;
            hand.solve(c,clips,eval,state,nullptr,true);
            require(p.rightRotationWeight>.1f,"probe missed table");
            return std::array{p.rightTarget,c.rightHand(),c.rightPalmRotation()*vec3(0,0,1)};
        };
        const auto a=pose(true);
        const auto b=pose(false);
        for(size_t i=0;i<a.size();++i)
            require(glm::distance(a[i],b[i])<.00001f,"hand contact uses different tabletop geometry from physics");
    }
}
void replay(const std::filesystem::path& path,float radius) {
    Character c;
    c.load(path);
    Animation clips;
    ContactHand hand;
    Evaluation eval;
    const Skin skin(c);
    auto& cfg=eval.scene.physics;
    cfg.propRadius=radius;cfg.enableTable=false;cfg.fixedDt=1.f/120.f;
    hand.calibrate(c,cfg);
    tableContact(c,hand);
    PhysicsState s{};
    float minGap=1,maxGap=-1,peak=0,releaseStep=0,releaseGap=1;
    std::array<float,5> far{};
    vec3 last{};
    int sampleCount=0;
    for(int i=0;i<=215;++i) {
        float t=i*cfg.fixedDt;
        const float move=glm::smoothstep(.57f,1.41f,t);
        const float away=std::max(t-1.5f,0.f);
        const auto origin=glm::mix(vec3(-.29f,1.089f,.31f),vec3(-.155f,1.23f,.355f),move);
        s.prop.position=origin+vec3(away*1.4f,-away*away*4.85f,0);
        float approach=.13f*(1-glm::smoothstep(.05f,.36f,t));
        s.hand.position=origin+vec3(0,radius+.042f+approach+away*.24f,0);
        s.grabbed=i>=44&&i<180;s.grabbedId=s.grabbed?propBody:noBody;
        hand.advance(s,cfg,nullptr);
        auto& p=eval.pose;
        p={};p.time=t;p.rightWeight=1;p.rightTarget=s.hand.position;
        p.rightElbowTarget={-.44f,.98f,-.025f};p.rightElbowWeight=.48f;
        hand.solve(c,clips,eval,s,nullptr,true);
        if(i==39)require(p.rightThumb.weight>.4f&&p.rightFingers[2]>.07f,
                         "no pre-grasp on approach");
        if(s.grabbed) {
            auto d=skin.gap(c,s.prop.position,radius);
            const float nearest=*std::min_element(d.begin(),d.end());
            maxGap=std::max(maxGap,nearest);minGap=std::min(minGap,nearest);
            if(i>=57) {
                ++sampleCount;
                for(int j=0;j<5;++j)far[j]=std::max(far[j],d[j]);
            }
            peak=std::max(peak,glm::distance(c.rightHand(),last));
        }
        if(i>=180&&i<201) {
            releaseStep=std::max(releaseStep,glm::distance(c.rightHand(),last));
            auto d=skin.gap(c,s.prop.position,radius);
            releaseGap=std::min(releaseGap,*std::min_element(d.begin(),d.end()));
        }
        last=c.rightHand();
    }
    std::cout<<path.filename().string()<<" r="<<radius<<" samples="<<sampleCount
             <<" nearest_mm="<<minGap*1000<<","<<maxGap*1000<<" max_step_mm="<<peak*1000
             <<" release_mm="<<releaseStep*1000<<" release_gap_mm="<<releaseGap*1000<<" per_digit_max_mm=";
    for(auto gap:far)std::cout<<gap*1000<<",";
    std::cout<<"\n";
    require(sampleCount>=120,"incomplete hold interval");
    require(minGap>-.0002f&&maxGap<.0002f,"skin missed the prop or penetrated it");
    require(*std::max_element(far.begin(),far.end())<.0025f,"one or more fingers left the sphere");
    require(peak<.012f&&releaseStep<.014f,"discontinuous palm motion");
    require(releaseGap>-.00035f,"crossed escaping sphere during release");

    s.grabbed=true;s.grabbedId=propBody;s.prop.position={-.26f,1.1f,.31f};
    s.hand.position=s.prop.position+vec3(0,radius+.042f,0);
    hand.reset();
    for(int i=0;i<20;++i)hand.advance(s,cfg,nullptr);
    auto& p=eval.pose;
    auto prepare=[&]{p={};p.rightTarget=s.hand.position;p.rightWeight=1;};
    prepare();
    p.rightRotation=glm::angleAxis(1.42f,vec3(1,0,0));p.rightRotationWeight=.74f;
    auto before=p.rightRotation;
    hand.solve(c,clips,eval,s,nullptr,true);
    require(p.rightRotation==before&&p.rightRotationWeight==.74f&&p.rightThumb.weight==0,
            "contact overwrote an explicit wrist control");
    prepare();
    p.rightGrip=.26f;eval.rightCurl=true;
    hand.solve(c,clips,eval,s,nullptr,true);
    require(p.rightGrip==.26f&&p.rightThumb.weight==0&&p.rightFingers[3]<0,"authored grip was replaced");
    prepare();
    eval.rightCurl=false;
    studio::score_test::compileScore(clips,nlohmann::json::parse(R"({"duration":1,"skeleton":{"fingers":[
        {"target":"right.thumb","keys":[{"t":0,"value":0.18}]},
        {"target":"right.middle","keys":[{"t":0,"value":0.28}]}]}})"),c);
    p.rightFingers[1]=.11f;
    hand.solve(c,clips,eval,s,nullptr,true);
    require(p.rightThumb.weight==0&&p.rightFingers[1]==.11f&&p.rightFingers[2]<0&&p.rightFingers[3]>.12f,
            "contact overwrote authored digits or disabled untracked fingers");
}
}
int main(int argc,char** argv) {
    try {
        require(argc==2,"grasp_tests ASSET_DIRECTORY");
        for(auto name:{"studio.glb","companion.glb"})for(float r:{.065f,.052f})
            replay(std::filesystem::path(argv[1])/name,r);
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
