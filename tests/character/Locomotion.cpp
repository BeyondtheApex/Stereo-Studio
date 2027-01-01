#include "Score.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace studio;
using glm::vec3;
using glm::quat;
using Json=nlohmann::json;
const vec3 X{1,0,0},Y{0,1,0},Z{0,0,1};
void require(bool ok,const char* message) { if(!ok)throw std::runtime_error(message); }
vec3 skin(const Character& c,size_t i) {
    const auto& v=c.vertices()[i];
    vec3 value{};
    for(int j=0;j<4;++j)if(v.weights[j]>0)value+=vec3(c.skinMatrices()[v.joints[j]]*v.position)*v.weights[j];
    return value;
}
void controls(Character& c) {
    CharacterPose p;
    p.rightFoot.plant=p.leftFoot.plant=true;
    p.rightFoot.position={-.10f,0, .32f};
    p.leftFoot.position ={ .10f,0,-.14f};
    p.rightFoot.rotation=glm::angleAxis(.14f,Y);
    p.leftFoot.rotation=glm::angleAxis(-.11f,Y);
    c.update(p);
    require(c.pelvisCorrection()<-.02f&&c.pelvisCorrection()>-.18f,"compensation failed to extend reach");
    require(c.leftLeg().targetError<.00002f&&c.rightLeg().targetError<.00002f,"foot target missed");
    require(std::abs(glm::dot(p.rightFoot.rotation,c.rightLeg().rotation))>.99999f,"foot frame incorrect");
    p.pelvisCompensation=0;
    c.update(p);
    require(c.rightLeg().targetError>.025f&&c.pelvisCorrection()==0,"disabled compensation had an effect");
    p.pelvisCompensation=1;
    p.pelvisOffset={0,-.15f,0};
    p.rightFoot.kneeTarget={-.55f,.45f,.46f};p.rightFoot.kneeWeight=1;
    c.update(p);
    auto leg=c.rightLeg();
    const auto normal=glm::normalize(glm::cross(p.rightFoot.kneeTarget-leg.hip,leg.ankle-leg.hip));
    require(std::abs(glm::dot(leg.knee-leg.hip,normal))<.00002f,"knee left the pole plane");
    require(leg.knee.x<-.18f,"knee bent opposite pole");
    p.rightFoot.position={0,0,20};
    c.update(p);
    leg=c.rightLeg();
    require(leg.targetError>19&&glm::distance(leg.ankle,leg.hip)<.80f,"unreachable target stretched limb");
    p={};c.update(p);
    auto start=c.leftLeg();
    p.leftFoot.position=start.sole+vec3(.015f,.16f,.01f);
    p.leftFoot.weight=.5f;
    c.update(p);
    auto mid=c.leftLeg();
    p.leftFoot.weight=1;c.update(p);
    require(glm::distance(start.sole,mid.sole)>.01f&&glm::distance(c.leftLeg().sole,mid.sole)>.01f,"foot blend hard stepped");
    p={};c.update(p);
    auto sole=c.rightLeg().sole;
    auto shoulder=c.rightShoulder();
    const auto knee=c.rightLeg().knee;
    p.supportGround=1;
    c.update(p);
    const auto stance=c.rightLeg().knee;
    require(glm::distance(stance,knee)>.002f,"automatic ground support ignored");
    p.pelvisOffset={.001f,0,0};
    c.update(p);
    require(glm::distance(c.rightLeg().knee,stance)<.002f&&glm::distance(c.rightLeg().sole,sole)<.00001f,
            "support transition moved stance");
    p.pelvisOffset={};
    p.leftFoot.authored=p.rightFoot.authored=true;
    c.update(p);
    require(glm::distance(c.rightLeg().knee,knee)<.00001f,"zero-weight authored legs were overwritten");
    p={};
    p.rightFootOffset={.02f,.08f,.07f};
    p.torsoRotation={.24f,0,0};
    c.update(p);
    require(glm::distance(c.rightLeg().sole,sole+p.rightFootOffset)<.00002f,"reactive offset ignored");
    require(c.rightShoulder().z>shoulder.z+.004f,"torso response ignored");
    p.leftFoot.weight=1;
    p.leftFoot.rotation=quat(0,0,0,0);
    try{c.update(p);}catch(const std::exception&){return;}
    throw std::runtime_error("zero foot quaternion accepted");
}
void malformed(Animation& animation,const Character& c) {
    for(auto bad:{
        R"({"root":[]})",
        R"({"left":[{"t":0,"position":[0,0,0],"plant":true},{"t":1,"position":[1,0,0]}]})",
        R"({"right":[{"t":0,"position":[0,0,0],"plant":true,"weight":0.5}]})",
        R"({"right":[{"t":0,"position":[0,0,0],"kneeWeight":1}]})",
        R"({"root":[{"t":0},{"t":0}]})",
        R"({"root":[{"t":-0.2}]})",
        R"({"root":[{"t":0,"pelvis":[0,1]}]})",
        R"({"left":[{"t":0,"position":[0,0,0],"rotation":[0,0,0,0]}]})"
    }) {
        Json scene=Json::parse(R"({"duration":2,"skeleton":{}})");
        scene["skeleton"]["locomotion"]=Json::parse(bad);
        try {studio::score_test::compileScore(animation,scene,c);}catch(const std::exception&){continue;}
        throw std::runtime_error("invalid lower-body track accepted");
    }
    require(animation.active(),"failed hot reload cleared last animation");
}
void test(const std::filesystem::path& folder,const char* file) {
    auto scene=Json::parse(std::ifstream(folder/"authoring"/"examples"/file));
    const auto asset=studio::score_test::scoreAsset(scene).value();
    Character c;c.load(folder/asset);
    require(c.leftLeg().available&&c.rightLeg().available,"incomplete leg chains");
    controls(c);
    Animation graph;
    studio::score_test::compileScore(graph,scene,c);
    malformed(graph,c);
    CharacterPose p;
    p.bindPose=true;
    graph.update(c,p);
    std::array<std::vector<size_t>,2> outsole;
    std::vector<size_t> support;
    for(size_t i=0;i<c.vertices().size();++i){
        auto v=skin(c,i);
        if(v.y<.026f)outsole[v.x>0].push_back(i);
        if(v.y>.69f&&v.y<1.08f&&std::abs(v.x)<.20f)support.push_back(i);
    }
    require(outsole[0].size()>300&&outsole[1].size()>300,"inadequate sole samples");
    p.bindPose=false;
    std::array<std::vector<vec3>,2> anchor;
    std::array<vec3,2> last{},knee{};
    int steps=0;
    float drift=0,lowest=1,maxReachError=0,peak=0,maxFootSpeed=0,maxKneeSpeed=0;
    float seatMin=2,seatPauseMin=2,seatPauseMax=0;
    float maxStanceError=0;
    auto duration=scene["duration"].get<float>();
    int frames=int(duration*120+.5f)+1;
    std::vector<std::array<vec3,5>> reference;
    int opposition=0,active=0;
    std::array<float,2> bendMin{4,4},bendMax{};
    float anticipation=0,overshoot=0,joinSwing=0;
    for(int i=0;i<frames;++i) {
        p.time=i/120.f;
        graph.update(c,p);
        const auto l=c.leftLeg(),r=c.rightLeg();
        require(l.planted||r.planted,"unsupported frame in walking score");
        reference.push_back({c.root(),c.pelvis(),r.sole,l.sole,c.rightHand()});
        for(int s=0;s<2;++s) {
            auto leg=s?l:r;
            if(!leg.planted)anchor[s].clear();
            else if(anchor[s].empty())++steps;
            peak=std::max(peak,leg.sole.y);
            maxReachError=std::max(maxReachError,leg.targetError);
            if(i) {
                maxFootSpeed=std::max(maxFootSpeed,120.f*glm::distance(last[s],leg.sole));
                maxKneeSpeed=std::max(maxKneeSpeed,120.f*glm::distance(knee[s],leg.knee));
            }
            last[s]=leg.sole;knee[s]=leg.knee;
            float low=2;
            size_t j=0;
            for(auto index:outsole[s]) {
                const vec3 v=skin(c,index);
                low=std::min(low,v.y);
                if(leg.planted) {
                    if(anchor[s].size()==j)anchor[s].push_back(v);
                    else drift=std::max(drift,glm::distance(anchor[s][j],v));
                }
                ++j;
            }
            lowest=std::min(lowest,low);
            if(leg.planted)maxStanceError=std::max(maxStanceError,std::abs(low));
        }
        if(p.time>.35f&&p.time<2.39f) {
            for(int side=0;side<2;++side) {
                auto shoulder=side?c.leftShoulder():c.rightShoulder();
                auto elbow=side?c.leftElbow():c.rightElbow();
                auto wrist=side?c.leftWrist():c.rightWrist();
                auto upper=glm::normalize(elbow-shoulder);
                auto lower=glm::normalize(wrist-elbow);
                float angle=std::atan2(glm::length(glm::cross(upper,lower)),glm::dot(upper,lower));
                bendMin[side]=std::min(bendMin[side],angle);
                bendMax[side]=std::max(bendMax[side],angle);
            }
        }
        if(std::abs(p.time-2.39f)<.0042f)joinSwing=std::abs(c.leftHand().z-c.rightHand().z);
        if(p.time>=2.39f&&p.time<=3.97f) {
            const vec3 forward=c.headDirection();
            float heading=std::atan2(forward.x,forward.z);
            anticipation=std::max(anticipation,heading-c.rootYaw());
            overshoot=std::max(overshoot,heading-1.5707963f);
        }
        if(p.time>.35f&&p.time<2.39f&&std::abs(l.sole.z-r.sole.z)>.16f) {
            ++active;
            opposition+=(l.sole.z-r.sole.z)*(c.leftHand().z-c.rightHand().z)<0;
        }
        if(p.time>=4.14f) {
            float supportHeight=2;
            for(auto index:support) {
                auto q=skin(c,index);
                if(std::abs(q.x+.32f)<.20f&&std::abs(q.z-1.2f)<.20f)supportHeight=std::min(supportHeight,q.y);
            }
            seatMin=std::min(seatMin,supportHeight);
            if(p.time>=5.59f&&p.time<=6.55f) {
                seatPauseMin=std::min(seatPauseMin,supportHeight);
                seatPauseMax=std::max(seatPauseMax,supportHeight);
            }
        }
    }
    std::cout<<asset<<" frames="<<frames<<" outsole_samples="<<outsole[0].size()+outsole[1].size()
             <<" drift_m="<<drift<<" min_y_m="<<lowest<<" contact_error_m="<<maxStanceError
             <<" reach_error_m="<<maxReachError<<" support_min_m="<<seatMin
             <<" seated_range_m=["<<seatPauseMin<<','<<seatPauseMax<<"] peak_clearance_m="<<peak
             <<" max_sole_speed="<<maxFootSpeed<<" max_knee_speed="<<maxKneeSpeed
             <<" contact_intervals="<<steps<<" opposed_arms="<<opposition<<'/'<<active
             <<" join_swing_m="<<joinSwing<<" anticipation_deg="<<glm::degrees(anticipation)
             <<" overshoot_deg="<<glm::degrees(overshoot)<<" elbow_range_deg="<<glm::degrees(bendMax[0]-bendMin[0])
             <<","<<glm::degrees(bendMax[1]-bendMin[1])<<'\n';
    require(glm::distance(c.root(),vec3(0,0,1.20f))<.00001f&&std::abs(c.rootYaw()-1.5707963f)<.00001f,"missing root motion or turn");
    require(maxReachError<.00002f&&drift<.00002f&&lowest>-.00002f&&maxStanceError<.00003f,"planted shoe skated or went below ground");
    require(steps==10&&peak>.045f&&peak<.15f,"missing lift, support or gather step");
    require(maxFootSpeed<4&&maxKneeSpeed<3,"limb trajectory snapped");
    require(opposition>.9f*active&&active>50,"arms did not counter-swing");
    require(joinSwing>.08f,"arms stopped between compatible steps");
    require(anticipation>.15f&&overshoot<.06f,"head failed to lead or overshot the turn");
    for(int side=0;side<2;++side)require(bendMax[side]-bendMin[side]>.22f,"elbow became rigid");
    require(seatMin>.439f&&seatPauseMin>.439f&&seatPauseMax<.442f,"seated garment misses support plane");
    require(glm::distance(reference.front()[1]-reference.front()[0],
                glm::angleAxis(-c.rootYaw(),Y)*(c.pelvis()-c.root()))<.00001f,"rise did not recover standing pelvis");
    // Offset, scale and rotate an actor instance. Seek a different order from
    // the 120 Hz measurement pass and compare every leg and hand to world FK.
    p.time=5.8f;
    p.leftFootOffset={0,.032f,.01f};
    graph.update(c,p);
    require(!c.leftLeg().planted&&c.rightLeg().planted&&
        glm::distance(c.leftLeg().sole,reference[696][3]+p.leftFootOffset)<.00002f,"reaction lost to foot lock");
    p.leftFootOffset={};
    p.feet={1.25f,.2f,-3};p.yaw=-.65f;p.height=1.89f;
    const auto basis=glm::angleAxis(p.yaw,Y);
    float seekError=0;
    for(int i=0;i<frames;++i) {
        int index=(i*107)%frames;
        p.time=index/120.f;
        graph.update(c,p);
        const auto locations=std::array{c.root(),c.pelvis(),c.rightLeg().sole,c.leftLeg().sole,c.rightHand()};
        for(size_t k=0;k<locations.size();++k) {
            auto expected=p.feet+basis*(reference[index][k]*(p.height/1.72f));
            seekError=std::max(seekError,glm::distance(expected,locations[k]));
        }
    }
    std::cout<<"randomized rotated scaled seek error_m="<<seekError<<'\n';
    require(seekError<.00005f,"world origin, scale, or arbitrary seek lost a contact anchor");
}
}
int main(int argc,char** argv) {
    try {
        require(argc==2,"locomotion_tests ENGINE");
        for(auto file:{"locomotion.ir.json","locomotion-companion.ir.json"})test(argv[1],file);
        return 0;
    } catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
