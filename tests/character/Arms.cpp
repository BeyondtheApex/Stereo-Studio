#include "character/Character.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <glm/gtc/matrix_transform.hpp>

namespace {
using namespace studio;
using glm::vec3;
using glm::quat;
void require(bool ok,const char* message) { if(!ok)throw std::runtime_error(message); }
// Reach and orientation can be animated independently. At a zero crossing
// the authored FK pose should be recovered, including the elbow, on a seek.
void transition(const std::filesystem::path& asset){
    Character c;c.load(asset);
    CharacterPose p;
    p.leftTarget={.245f,1.06f,.283f};
    p.rightTarget={-.248f,1.03f,.246f};
    p.leftRotation=p.rightRotation=glm::angleAxis(1.4f,vec3(1,0,0));
    auto sample=[&](float reach,float turn){
        p.leftWeight=p.rightWeight=reach;
        p.leftRotationWeight=p.rightRotationWeight=turn;
        c.update(p);
        return std::array{c.leftElbow(),c.leftWrist(),c.leftHand(),c.rightElbow(),c.rightWrist(),c.rightHand()};
    };
    float peak=0,edge=0;
    for(float fixed:{0.f,.35f,1.f})for(int mode:{0,1,2}){
        auto at=[&](float u){
            return sample(mode==1?fixed:u,mode==0?fixed:u);
        };
        auto previous=at(0);
        const auto near=at(.00001f);
        for(size_t i=0;i<near.size();i++)edge=std::max(edge,glm::distance(near[i],previous[i]));
        for(int step=1;step<=256;++step){
            const auto now=at(step/256.f);
            for(size_t i=0;i<now.size();i++)
                peak=std::max(peak,glm::distance(now[i],previous[i]));
            previous=now;
        }
    }
    std::cout<<asset.filename()<<" reach_edge_m="<<edge<<" blend_peak_m="<<peak<<'\n';
    require(edge<.00008f,"arm changed branch near zero influence");
    require(peak<.006f,"arm jumped during a weighted wrist transition");
}
// A supinated reach can start well beyond the principal roll of the
// default overhand pose. Keep the same limits while carrying and turning.
void underhand(const std::filesystem::path& asset){
    Character c;c.load(asset);
    CharacterPose p;
    const vec3 X{1,0,0},Y{0,1,0},Z{0,0,1};
    const auto up=glm::angleAxis(glm::radians(90.f),X)*glm::angleAxis(glm::radians(180.f),Y);
    p.leftWeight=p.rightWeight=p.leftRotationWeight=p.rightRotationWeight=1;
    p.leftElbowWeight=p.rightElbowWeight=.58f;
    auto aim=[&](float u){
        p.yaw=u*5-2.5f;
        const auto frame=glm::angleAxis(p.yaw,Y);
        const float lift=.11f*std::sin(glm::radians(180.f*u));
        p.leftTarget=frame*vec3(.174f,1.035f+lift,.354f);
        p.rightTarget=frame*vec3(-.174f,1.035f+lift,.354f);
        p.leftElbowTarget=frame*vec3(.32f,1.05f+.6f*lift,.031f);
        p.rightElbowTarget=frame*vec3(-.32f,1.05f+.6f*lift,.031f);
        p.leftRotation=frame*up;
        p.rightRotation=-p.leftRotation;
    };
    aim(.5f);
    c.update(p);
    const auto hand=c.rightHand(),normal=c.rightPalmRotation()*Z;
    p.leftSupination=1;
    c.update(p);
    require(glm::distance(hand,c.rightHand())<.000005f&&glm::distance(normal,c.rightPalmRotation()*Z)<.000005f,
            "supination affected the opposing hand");
    p.rightSupination=1;
    float worst=1,position=0,step=0;
    std::array<vec3,257> normals;
    for(int j=0;j<257;++j){
        const int i=(j*197)%257;
        aim(float(i)/256);
        c.update(p);
        const auto l=c.leftPalmRotation()*Z,r=c.rightPalmRotation()*Z;
        normals[i]=l;
        worst=std::min({worst,l.y,r.y});
        position=std::max({position,glm::distance(p.leftTarget,c.leftHand()),glm::distance(p.rightTarget,c.rightHand())});
    }
    for(size_t i=1;i<normals.size();++i)step=std::max(step,glm::distance(normals[i-1],normals[i]));
    std::cout<<asset.filename()<<" palm_up="<<worst<<" normal_step="<<step<<" target_error_m="<<position<<'\n';
    require(worst>.96f&&step<.035f,"unsupported underhand orientation");
    require(position<.00002f,"supination displaced a reachable palm");
    p.rightSupination=std::numeric_limits<float>::infinity();
    bool invalid=false;
    try{c.update(p);}catch(const std::runtime_error&){invalid=true;}
    require(invalid,"non-finite supination accepted");
}
void opposingWrist(const std::filesystem::path& asset) {
    Character c;c.load(asset);
    CharacterPose p;
    p.leftTarget={.245f,1.118f,.28f};p.rightTarget={-.245f,1.118f,.28f};
    p.rightWeight=p.leftWeight=1;
    c.update(p);
    const quat l=c.leftPalmRotation(),r=c.rightPalmRotation();
    const vec3 Y(0,1,0),Z(0,0,1);
    float peak=0,position=0,neutral=0,reachable=0;
    for(float w:{.23f,.5f,.93f,1.f})for(const auto axis:{Y,Z}){
        p.leftRotationWeight=p.rightRotationWeight=w;
        std::array<std::array<quat,2>,721> samples;
        for(int j=0;j<=720;++j){
            // Nonsequential queries and alternating quaternion signs must
            // follow the same continuous path on both sides of the seam.
            int i=(j*71)%721;
            const auto q=glm::angleAxis(glm::radians(.5f*i),axis);
            p.leftRotation=l*(i%2?q:-q);
            p.rightRotation=r*(i%2?-q:q);
            c.update(p);
            samples[i]={c.leftPalmRotation(),c.rightPalmRotation()};
            position=std::max({position,glm::distance(p.leftTarget,c.leftHand()),glm::distance(p.rightTarget,c.rightHand())});
            if(i==360)neutral=std::max({neutral,glm::distance(samples[i][0]*Z,l*Z),glm::distance(samples[i][1]*Z,r*Z)});
            if(axis==Y&&i<160){
                const auto expected=glm::angleAxis(glm::radians(.5f*i*w),Y);
                reachable=std::max({reachable,glm::distance(samples[i][0]*Z,l*expected*Z),
                                    glm::distance(samples[i][1]*Z,r*expected*Z)});
            }
        }
        for(size_t j=1;j<samples.size();++j)for(int side=0;side<2;++side)for(const auto v:{Y,Z})
            peak=std::max(peak,glm::distance(samples[j][side]*v,samples[j-1][side]*v));
    }
    std::cout<<asset.filename()<<" wrist_step="<<peak<<" palm_error="<<position
             <<" opposing_error="<<neutral<<" reachable_error="<<reachable<<'\n';
    require(peak<.15f&&neutral<.0001f,"wrist jumped across an ambiguous roll or swing");
    require(position<.00002f&&reachable<.0001f,"opposing guard changed a reachable request");
}
void test(const std::filesystem::path& asset) {
    Character c;c.load(asset);
    CharacterPose p;
    p.rightTarget={-.27f,1.094f,.32f};
    p.leftTarget={.27f,1.102f,.32f};
    p.leftWeight=p.rightWeight=1;
    c.update(p);
    for(bool left:{false,true}) {
        require(c.sectionTriangles(LimbSection::Hand,left)==c.handTriangles(left),"hand section mismatch");
        for(auto section:{LimbSection::UpperLeg,LimbSection::LowerLeg,LimbSection::WholeLeg,LimbSection::Foot,
                          LimbSection::UpperArm,LimbSection::Forearm}) {
            auto mesh=c.sectionTriangles(section,left);
            require(mesh.size()>100,"missing limb section");
            for(size_t j=0;j<mesh.size();j+=113) {
                auto i=mesh[j].x;
                require(glm::distance(c.surfacePoint(i),vec3(c.skinMatrix(i)*c.vertices()[i].position))<.000001f,
                        "rest limb vertex disagrees with skinning");
            }
        }
    }
    const auto restElbow=c.rightElbow(),otherElbow=c.leftElbow();
    p.rightElbowTarget={-.61f,1.44f,.07f};
    p.rightElbowWeight=1;c.update(p);
    const auto lifted=c.rightElbow();
    require(lifted.y>restElbow.y+.045f,"pole failed to raise elbow");
    require(glm::distance(otherElbow,c.leftElbow())<.00001f,"elbow leaked to opposite side");
    p.rightRotationWeight=p.leftRotationWeight=1;
    p.leftElbowWeight=1;
    p.leftElbowTarget={.61f,1.44f,.07f};
    float maxError=0,maxSide=0,worst=0,poleError=0;
    const vec3 Y{0,1,0},X{1,0,0},Z{0,0,1};
    for(int i=0;i<900;++i) {
        const float t=i*.011f;
        p.time=t;
        p.yaw=.82f*std::cos(.42f*t);
        const auto base=glm::angleAxis(p.yaw,Y);
        p.rightTarget=base*vec3(-.19f+.08f*std::sin(1.9f*t),1.174f+.08f*std::cos(.65f*t),.294f);
        p.leftTarget=base*vec3(.21f+.064f*std::cos(1.9f*t),1.16f+.06f*std::sin(t),.30f);
        p.rightElbowTarget=base*vec3(-.61f,1.37f,.07f);
        p.leftElbowTarget=base*vec3(.61f,1.37f,.07f);
        p.rightRotation=base*glm::angleAxis(t*1.7f,X)*glm::angleAxis(t*.82f,Z);
        p.leftRotation=base*glm::angleAxis(t*1.9f,Y)*glm::angleAxis(t*.92f,X);
        c.update(p);
        for(bool right:{true,false}) {
            const auto finger=right?c.rightPalmRotation():c.leftPalmRotation();
            const auto wrist=right?c.rightWrist():c.leftWrist();
            const auto elbow=right?c.rightElbow():c.leftElbow();
            const auto shoulder=right?c.rightShoulder():c.leftShoulder();
            const auto pole=right?p.rightElbowTarget:p.leftElbowTarget;
            const auto palm=right?c.rightHand():c.leftHand(),target=right?p.rightTarget:p.leftTarget;
            const auto local=glm::conjugate(finger)*glm::normalize(wrist-elbow);
            require(std::isfinite(local.y),"nonfinite hand frame");
            worst=std::max(worst,std::acos(std::clamp(local.y,-1.f,1.f)));
            maxSide=std::max(maxSide,std::abs(local.x));
            maxError=std::max(maxError,glm::distance(palm,target));
            const auto perpendicular=glm::normalize(glm::cross(wrist-shoulder,pole-shoulder));
            poleError=std::max(poleError,std::abs(glm::dot(elbow-shoulder,perpendicular)));
        }
    }
    std::cout<<asset.filename()<<" arm samples=1800 max palm error m="<<maxError<<", pole plane m="<<poleError
             <<", wrist bend rad="<<worst<<", side sin="<<maxSide<<'\n';
    require(worst<.945f&&maxSide<.481f,"wrist exceeded limits");
    require(maxError<.00002f,"orientation moved a reachable palm");
    require(poleError<.00002f,"wrist correction lost world-space elbow pole");
}

// An authored pole sweeps both ways across the antipode of the relaxed
// bend direction while the shoulder and requested palm are stationary.
void crossing(const std::filesystem::path& asset) {
    Character c;c.load(asset);
    float peak=0,peakWeight=0,maxError=0,endpoint=0,roundtrip=0,arcError=0;
    const vec3 Y{0,1,0};
    for(bool left:{false,true})for(float yaw:{-.93f,1.16f}) {
        CharacterPose p;
        p.time=.73f;p.yaw=yaw;
        auto& target=left?p.leftTarget:p.rightTarget;
        auto& weight=left?p.leftElbowWeight:p.rightElbowWeight;
        auto& pole=left?p.leftElbowTarget:p.rightElbowTarget;
        target=glm::angleAxis(yaw,Y)*vec3(left?.23f:-.23f,1.18f,.31f);
        (left?p.leftWeight:p.rightWeight)=1;
        c.update(p);
        auto shoulder=left?c.leftShoulder():c.rightShoulder();
        auto elbow=[&](){return left?c.leftElbow():c.rightElbow();};
        const auto axis=glm::normalize(target-shoulder);
        auto bend=[&](){
            const auto d=elbow()-shoulder;
            return glm::normalize(d-axis*glm::dot(d,axis));
        };
        const auto neutral=bend();
        for(float w:{0.f,.125f,.25f,.45f,.5f,.55f,.67f,.82f,.95f,.995f,1.f}) {
            weight=w;
            std::vector<vec3> positions;
            for(int pass=0;pass<2;++pass)for(int step=0;step<=960;++step) {
                // 120 to 240 degrees in 1/8 degree increments. Samples include
                // the exact opposite, multiple weights and mirrored poses.
                int index=pass?960-step:step;
                float angle=glm::radians(120.f+index*.125f);
                auto direction=glm::angleAxis(angle,axis)*neutral;
                pole=shoulder+axis*.16f+direction*.19f;
                c.update(p);
                auto current=elbow();
                require(std::isfinite(current.x)&&std::isfinite(current.y)&&std::isfinite(current.z),
                        "invalid elbow during pole reversal");
                maxError=std::max(maxError,glm::distance(target,left?c.leftHand():c.rightHand()));
                if(w==1)endpoint=std::max(endpoint,glm::distance(bend(),direction));
                if(pass)roundtrip=std::max(roundtrip,glm::distance(current,positions[index]));
                else {
                    if(index) {
                        float d=glm::distance(current,positions.back());
                        peak=std::max(peak,d);
                    }
                    positions.push_back(current);
                }
            }
        }
        for(float degrees:{120.f,135.f,165.f,177.f,179.8f,180.f,180.2f,187.f,210.f,235.f}) {
            auto direction=glm::angleAxis(glm::radians(degrees),axis)*neutral;
            pole=shoulder+axis*.16f+direction*.19f;
            vec3 last;
            for(int index=0;index<=500;++index) {
                weight=index*.002f;
                c.update(p);
                if(index)peakWeight=std::max(peakWeight,glm::distance(last,elbow()));
                last=elbow();
            }
            endpoint=std::max(endpoint,glm::distance(bend(),direction));
        }
        auto& reference=left?p.leftElbowArc:p.rightElbowArc;
        for(float w:{.002f,.25f,.5f,.75f,.998f,1.f}) {
            weight=w;
            for(int j=0;j<=1440;++j) {
                // A deliberately shuffled four-turn motion also crosses the
                // point where a pair of equally weighted arcs is ambiguous.
                const float angle=glm::radians(float((j*113)%1441-720));
                reference=angle+.1f;
                pole=shoulder+axis*.16f+(glm::angleAxis(angle,axis)*neutral)*.19f;
                c.update(p);
                auto expected=glm::angleAxis(angle*w,axis)*neutral;
                arcError=std::max(arcError,glm::distance(bend(),expected));
                maxError=std::max(maxError,glm::distance(target,left?c.leftHand():c.rightHand()));
            }
        }
        reference=std::numeric_limits<float>::quiet_NaN();
        bool invalid=false;
        try{c.update(p);}catch(const std::runtime_error&){invalid=true;}
        require(invalid,"non-finite elbow arc accepted");
    }
    std::cout<<asset.filename()<<" pole_sweep_m="<<peak<<" weight_step_m="<<peakWeight
             <<" palm_error_m="<<maxError<<" full_pole_error="<<endpoint<<" arc_error="<<arcError<<" reverse_m="<<roundtrip<<"\n";
    require(maxError<.00002f&&endpoint<.00005f,"pole correction changed an exact endpoint");
    require(roundtrip<.000002f,"elbow pole depends on previous frame");
    require(arcError<.00002f,"authored branch lost a turn or changed with sampling order");
    require(peak<.0025f&&peakWeight<.005f,"arm jumped as the pole crossed the opposing direction");
}
}
int main(int argc,char** argv) {
    try {
        require(argc==2,"arm_tests ASSETS");
        for(auto name:{"studio.glb","companion.glb"}) {
            test(std::filesystem::path(argv[1])/name);
            crossing(std::filesystem::path(argv[1])/name);
            transition(std::filesystem::path(argv[1])/name);
            underhand(std::filesystem::path(argv[1])/name);
            opposingWrist(std::filesystem::path(argv[1])/name);
        }
        return 0;
    } catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
