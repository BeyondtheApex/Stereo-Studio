#include "Score.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>

namespace {
using namespace studio;
using glm::vec3;
using glm::vec4;
using glm::mat4;
using Json=nlohmann::json;
namespace fs=std::filesystem;
constexpr vec3 X{1,0,0},Y{0,1,0},Z{0,0,1};
constexpr float pi=std::numbers::pi_v<float>;

void require(bool ok,const char* what){if(!ok)throw std::runtime_error(what);}
float degreesBetween(vec3 a,vec3 b) {
    auto d=glm::degrees(std::atan2(glm::length(glm::cross(a,b)),glm::dot(a,b)));
    require(std::isfinite(d),"invalid gaze vector");
    return d;
}
struct Role {
    Character c;
    mat4 inverseBind;
    vec3 eyes;
    size_t look[2]{};
    Role(const fs::path& dir,const std::string& name) {
        c.load(dir/(name+".glb"));
        CharacterPose p;p.bindPose=true;c.update(p);
        require(!c.trackGaze({1,1,1}),"bind pose accepted dynamic tracking");
        inverseBind=glm::inverse(c.skinMatrices()[17]);
        auto json=Json::parse(std::ifstream(dir/(name+".face.json")));
        for(int i=0;i<3;++i)eyes[i]=.5f*(json.at("rightEye")[i].get<float>()+json.at("leftEye")[i].get<float>());
        auto& labels=c.morphNames();
        for(int i=0;i<2;++i) {
            auto it=std::find(labels.begin(),labels.end(),i?"eyeLookY":"eyeLookX");
            require(it!=labels.end(),"missing calibrated eye controls");
            look[i]=size_t(it-labels.begin());
        }
        require(glm::distance(c.eyeCenter(),eyes)<2.e-6f,"rest landmark mismatch");
        require(degreesBetween(c.headDirection(),Z)<.001f,"forward axis wrong in bind pose");
    }
    vec3 observedCenter() const {return vec3(c.skinMatrices()[17]*inverseBind*vec4(eyes,1));}
    vec3 markerForward() const {return glm::normalize(glm::mat3(c.skinMatrices()[17]*inverseBind)*Z);}
};

void orientation(Role& role) {
    auto& c=role.c;
    float headError=0,calibratedError=0,centerError=0,legacy=0;
    int checks=0;
    for(int mode:{0,1,2})for(int i=0;i<16;++i)for(float yaw:{-.65f,-.20f,0.f,.2f,.65f})
    for(float pitch:{-.20f,0.f,.22f}) {
        CharacterPose p;
        p.yaw=i*pi/8;p.feet={-1.45f,.04f,.8f};p.time=.82f;
        if(mode==1)p.torsoRotation={.27f,-.12f,.07f};
        if(mode==2){p.clip=1;p.time=.26f;}
        const auto heading=glm::angleAxis(p.yaw,Y);
        const auto ray=glm::angleAxis(yaw,Y)*glm::angleAxis(pitch,X)*Z;
        p.lookTarget=p.feet+heading*(role.eyes+.91f*ray);
        p.lookWeight=1;
        c.update(p);
        legacy=std::max(legacy,degreesBetween(role.markerForward(),p.lookTarget-role.observedCenter()));
        p.trackEyes=true;
        c.update(p);
        const auto expected=p.lookTarget-role.observedCenter();
        centerError=std::max(centerError,glm::distance(role.observedCenter(),c.eyeCenter()));
        headError=std::max(headError,degreesBetween(role.markerForward(),expected));
        calibratedError=std::max(calibratedError,degreesBetween(c.gazeDirection(),expected));
        require(degreesBetween(c.headDirection(),role.markerForward())<.001f,"head orientation disagrees with palette");
        ++checks;
    }
    require(calibratedError<.001f&&centerError<2.e-6f,"absolute gaze missed target");
    require(headError<22.f,"eye compensation exceeded actuator range");
    std::cout<<"samples="<<checks<<" legacy_max_deg="<<legacy<<" head_max_deg="<<headError
             <<" estimated_max_deg="<<calibratedError<<" center_max_m="<<centerError<<" ";
}

void independence(Role& role) {
    auto& c=role.c;
    Animation motion;
    auto q=glm::angleAxis(.31f,Y);
    auto ir=Json::parse(R"({"duration":1,"skeleton":{
        "expressions":[{"target":"eyeLookX","keys":[{"t":0,"value":-0.33}]},
                       {"target":"eyeBlinkRight","keys":[{"t":0,"value":0.63}]},
                       {"target":"mouthSmileLeft","keys":[{"t":0,"value":0.48}]}],
        "bones":[{"joint":"Head","mode":"additive","space":"actor",
                  "keys":[{"t":0,"value":[0,0.109778,0,0.993956]}]}]}})");
    studio::score_test::compileScore(motion,ir,c);
    CharacterPose p;
    p.time=.4f;p.yaw=.31f;
    p.rightWeight=.8f;p.rightTarget=q*vec3(-.38f,1.36f,.26f);
    p.rightFoot.plant=p.leftFoot.plant=true;
    p.rightFoot.position=q*vec3(-.115f,0,.05f);p.leftFoot.position=q*vec3(.115f,0,.05f);
    motion.update(c,p);
    const auto base=c.skinMatrices();const auto shapes=c.morphWeights();
    const auto target=c.eyeCenter()+q*vec3(-.3f,.04f,.92f);
    const auto x=c.leftHand(),y=c.rightHand(),foot=c.leftLeg().sole;
    const auto sleeves=c.sleeveBlend();
    require(c.trackGaze(target,.81f),"valid eye target rejected");
    const auto once=c.skinMatrices();const auto weights=c.morphWeights();
    for(int k=0;k<50;++k) {
        c.trackGaze({.7f,1.04f,.25f});
        c.trackGaze(target,.81f);
        require(c.skinMatrices()==once&&c.morphWeights()==weights,"tracking accumulated within one frame");
    }
    require(x==c.leftHand()&&y==c.rightHand()&&foot==c.leftLeg().sole&&sleeves==c.sleeveBlend(),"gaze changed unrelated IK");
    for(size_t i=0;i<weights.size();++i)if(i!=role.look[0]&&i!=role.look[1])
        require(weights[i]==shapes[i],"gaze changed a blink or other expression");
    for(size_t i=0;i<base.size();++i)if(i<17||i>19)
        require(base[i]==once[i],"gaze changed a non-head joint");
    c.trackGaze(target,0);
    require(c.skinMatrices()==base&&c.morphWeights()==shapes,"zero influence failed to restore base pose");
    c.trackGaze(c.eyeCenter());
    require(c.skinMatrices()==base,"coincident gaze target moved the head");
    bool failed=false;
    try{c.trackGaze({NAN,0,1});}catch(const std::exception&){failed=true;}
    require(failed&&c.skinMatrices()==base,"invalid target changed state");
    p.trackEyes=true;p.lookTarget=target;p.lookWeight=.81f;
    motion.update(c,p);
    require(c.skinMatrices()==once&&c.morphWeights()==weights,"batched and direct tracking disagree");
    const auto partner=c.eyeCenter()+q*vec3(.55f,-.21f,.99f);
    c.trackGaze(partner,.72f);
    const auto layered=c.skinMatrices();const auto layeredWeights=c.morphWeights();
    require(layered!=once&&layeredWeights!=weights,"secondary attention failed to move eyes");
    c.trackGaze(partner,0);
    require(c.skinMatrices()==once&&c.morphWeights()==weights,"zero attention lost authored look target");
    c.trackGaze(partner,.72f);
    require(c.skinMatrices()==layered&&c.morphWeights()==layeredWeights,"attention depends on previous cue");
    const auto direction=c.gazeDirection();
    c.trackGaze(partner,.72001f);
    require(degreesBetween(c.gazeDirection(),direction)<.01f,"secondary attention failed to interpolate");
    c.trackGaze(partner,.00001f);
    const auto nearZero=c.gazeDirection();
    motion.update(c,p);
    require(degreesBetween(c.gazeDirection(),nearZero)<.01f,"attention jumped on fade out");
    p.morphValues=shapes;
    motion.update(c,p);
    require(c.morphWeights()==shapes,"explicit complete shape set was overwritten");
    p={};p.time=.1f;c.update(p);
    auto center=c.eyeCenter();
    c.trackGaze(center+vec3(0,0,-1));
    auto back=c.gazeDirection();
    for(float sign:{-1.f,1.f}) {
        c.trackGaze(center+vec3(.001f*sign,0,-1));
        require(degreesBetween(c.gazeDirection(),back)<.001f,"rear meridian caused a sudden turn");
    }
}
void conversation(Role& a,Role& b) {
    float onePass=0,refined=0,peakTurn=0;
    std::array<vec3,2> previous{};
    std::vector<std::array<vec3,2>> frames;
    using Clock=std::chrono::steady_clock;
    auto update=[&](int frame,bool reverse) {
        float t=frame/60.f;
        float yaw=t*(2*pi/8);
        const auto axis=glm::angleAxis(yaw,Y);
        CharacterPose p;
        p.time=t;p.feet=axis*vec3(0,0,-.57f);p.yaw=yaw+.61f*std::sin(t*1.96f);
        p.torsoRotation={.12f*std::sin(.94f*t),.06f,0};
        auto q=p;q.feet=-p.feet;q.yaw=yaw+pi-.52f*std::cos(1.87f*t);
        q.height=1.795f;q.torsoRotation={0,.08f,.04f};
        a.c.update(p);b.c.update(q);
        auto step=[&](){
            const auto x=a.c.eyeCenter(),y=b.c.eyeCenter();
            if(reverse){b.c.trackGaze(x);a.c.trackGaze(y);}
            else{a.c.trackGaze(y);b.c.trackGaze(x);}
            require(degreesBetween(a.c.gazeDirection(),y-a.observedCenter())<.002f&&
                    degreesBetween(b.c.gazeDirection(),x-b.observedCenter())<.002f,"snapshot gaze lost world target");
            return std::max(degreesBetween(a.c.gazeDirection(),b.observedCenter()-a.observedCenter()),
                            degreesBetween(b.c.gazeDirection(),a.observedCenter()-b.observedCenter()));
        };
        onePass=std::max(onePass,step());
        step();
        refined=std::max(refined,step());
        return std::array<vec3,2>{a.c.gazeDirection(),b.c.gazeDirection()};
    };
    for(int k=0;k<=480;++k) {
        auto pair=update(k,false);
        if(k)for(int j=0;j<2;++j)peakTurn=std::max(peakTurn,degreesBetween(previous[j],pair[j]));
        frames.push_back(pair);
        previous=pair;
    }
    for(int k=0;k<=480;++k) {
        const int frame=(k*137+117)%481;
        require(frames[frame]==update(frame,true),"gaze depended on actor order or previous frame");
    }
    auto x=a.c.eyeCenter(),y=b.c.eyeCenter();
    const auto start=Clock::now();double token=0;
    for(int k=0;k<20000;++k) {
        a.c.trackGaze(y);b.c.trackGaze(x);
        token+=a.c.gazeDirection().z+b.c.gazeDirection().z;
    }
    auto ns=std::chrono::duration<double,std::nano>(Clock::now()-start).count()/40000;
    std::cout<<"conversation snapshot_deg="<<onePass<<" third_pass_deg="<<refined<<" peak_step_deg="<<peakTurn
             <<" correction_ns="<<ns<<" token="<<token<<"\n";
    require(refined<.1f&&peakTurn<3,"participant tracking lost contact or snapped");
}
} // namespace
int main(int argc,char** argv) {
    try {
        require(argc==2,"expected avatar directory");
        Role a(argv[1],"studio"),b(argv[1],"companion");
        for(auto* actor:{&a,&b}){orientation(*actor);independence(*actor);std::cout<<"\n";}
        conversation(a,b);
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
