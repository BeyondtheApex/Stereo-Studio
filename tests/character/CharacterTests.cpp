#include "character/Character.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace {
using namespace studio;
using glm::vec3;
using glm::vec4;
using glm::mat4;
namespace fs=std::filesystem;
void check(bool b,const char* message) {
    if(!b) throw std::runtime_error(message);
}
template<typename F> void reject(F&& fn,const char* message) {
    try {fn();}
    catch(const std::runtime_error&){return;}
    throw std::runtime_error(message);
}
vec3 point(const CharacterVertex& v,const std::vector<mat4>& palette) {
    vec3 p{};
    for(int i=0;i<4;i++) {
        check(v.joints[i]<palette.size(),"joint index out of bounds");
        p+=v.weights[i]*vec3(palette.at(v.joints[i])*v.position);
    }
    return p;
}
float delta(const std::vector<mat4>& a,const std::vector<mat4>& b) {
    check(a.size()==b.size(),"palette size changed across updates");
    float max=0;
    for(size_t j=0;j<a.size();++j) for(int c=0;c<4;c++)
        max=std::max(max,glm::length(a[j][c]-b[j][c]));
    return max;
}
void testCurves(const fs::path& fixtures) {
    Character c;
    reject([&](){c.update({});},"update before load accepted");
    c.load(fixtures/"curves.gltf");
    check(!c.leftArmAvailable()&&!c.rightArmAvailable(),"unexpected humanoid mapping");
    CharacterPose p{};p.height=1;p.bindPose=true;
    c.update(p);
    const auto base=point(c.vertices()[0],c.skinMatrices());
    p.bindPose=false;
    auto offset=[&](int clip,float time) {
        p.clip=clip;p.time=time;c.update(p);
        return point(c.vertices()[0],c.skinMatrices()).x-base.x;
    };
    check(std::abs(offset(0,.5f)-.75f)<1.e-6f,"Hermite tangents");
    check(std::abs(offset(1,.99f))<1.e-6f,"step changed early");
    p.loop=false;check(std::abs(offset(1,2)-2)<1.e-6f,"end clamp");
    p.loop=true;check(std::abs(offset(2,-.25f)-.75f)<1.e-6f,"negative time wrap");
    p.blendClip=0;p.clipBlend=.5f;
    check(std::abs(offset(2,.5f)-.625f)<1.e-6f,"clip blend");
    auto previous=c.skinMatrices();
    for(const auto* path:{"zero-weight.gltf","bad-joint.gltf","absent.gltf","CMakeLists.txt"}) {
        reject([&](){c.load(fixtures/path);},"bad input accepted");
        check(c.loaded()&&delta(previous,c.skinMatrices())==0,"failed import corrupted prior state");
    }
    p.rightRotationWeight=1.f;p.rightRotation={0,0,0,0};
    reject([&](){c.update(p);},"invalid orientation accepted");
    p={};p.clip=393;
    reject([&](){c.update(p);},"invalid clip accepted");
    p={};p.time=std::numeric_limits<float>::quiet_NaN();
    reject([&](){c.update(p);},"non-finite timing accepted");
    check(delta(previous,c.skinMatrices())==0,"invalid pose changed model");
    std::cout<<"curves=hermite,step,linear blend=ok rejected_inputs=7 rollback=ok\n";
}
void model(const fs::path& path,bool female) {
    Character c;
    c.load(path);
    check(c.rightArmAvailable()&&c.leftArmAvailable(),"required arms missing");
    check(c.clips().size()==2&&c.clips()[1].name=="walk","walk animation missing");
    check(c.vertices().size()==(female?211556u:166954u),"fixture vertex count");
    check(c.indices().size()==(female?899997u:900000u),"fixture triangle count");
    check(c.primitives().size()==1&&c.primitives()[0].indexCount==c.indices().size(),"primitive span");
    check(c.materials().size()==1&&c.textures().size()==3,"PBR material count");
    auto& material=c.materials().front();
    check(material.baseColorTexture==1&&material.normalTexture==0&&material.metallicRoughnessTexture==2,"PBR texture mapping");
    for(auto& im:c.textures()) check(im.bytes.size()>1024&&im.bytes[0]==0xff,"JPEG bytes");
    CharacterPose p; p.bindPose=true;
    c.update(p);
    check(c.oppositionSlots(false)>0&&c.oppositionSlots(true)>0,"missing opposition controls");
    check(c.skinMatrices().size()==(female?44u:42u)+c.oppositionSlots(false)+c.oppositionSlots(true),
          "primary, hand, opposition and waist palettes");
    float minY=100,maxY=-100,maxW=0;
    size_t leftMask=0,rightMask=0;
    for(auto& v:c.vertices()) {
        auto pt=point(v,c.skinMatrices());
        minY=std::min(pt.y,minY);maxY=std::max(pt.y,maxY);
        maxW=std::max(maxW,std::abs(1.f-glm::dot(v.weights,vec4(1))));
        check(std::abs(glm::length(vec3(v.tangent))-1)<.0001f&&std::abs(glm::length(vec3(v.normal))-1)<.0001f,"invalid tangent frame");
        check(std::abs(glm::dot(vec3(v.tangent),vec3(v.normal)))<.0001f,"tangent is not orthogonal to normal");
        check(std::abs(v.normal.w)<=1.f,"invalid signed wrist coverage");
        leftMask+=v.normal.w<-.95f;
        rightMask+=v.normal.w>.95f;
    }
    check(leftMask>1000&&rightMask>1000&&leftMask+rightMask<c.vertices().size()/4,"missing or leaking wrist coverage");
    check(*std::max_element(c.indices().begin(),c.indices().end())<c.vertices().size(),"index extent");
    check(std::abs(minY)<.0001f&&std::abs(maxY-1.72f)<.0001f&&maxW<.00001f,"invalid bind height or weights");
    p={};p.clip=1;p.time=.25f;c.update(p);
    // Independent float64 check: decode source TRS using SciPy Slerp, then
    // apply source inverse binds to the ankle and wrist origins at 250 ms.
    const vec3 ankle=female?vec3(.1317059f,.1379843f,-.0413006f):vec3(.1574757f,.1486422f,-.0073367f);
    const vec3 ankleExpected=female?vec3(.1049024f,.1955334f,.3688379f):vec3(.1097982f,.1965966f,.3718248f);
    const vec3 wrist=female?vec3(-.3844399f,.8605944f,-.0007336f):vec3(-.4761698f,.9475971f,-.0387853f);
    const vec3 wristExpected=female?vec3(-.2519019f,.8804748f,.2846656f):vec3(-.2740770f,.8888299f,.3457037f);
    const float sampleError=std::max(glm::distance(vec3(c.skinMatrices()[3]*vec4(ankle,1)),ankleExpected),
        glm::distance(vec3(c.skinMatrices()[23]*vec4(wrist,1)),wristExpected));
    check(sampleError<.00004f,"independent animation reference");
    auto walk=c.skinMatrices();
    p.time=1.25f; c.update(p);
    check(delta(walk,c.skinMatrices())<.00001f,"loop did not repeat");
    p={};p.rightWeight=p.leftWeight=1;
    p.rightTarget={-.27f,1.055f,.32f};p.leftTarget={.27f,1.055f,.32f};
    c.update(p);
    check(glm::distance(c.leftHand(),p.leftTarget)<1.e-5f&&glm::distance(c.rightHand(),p.rightTarget)<1.e-5f,"table IK");
    auto open=c.skinMatrices();
    auto right=c.rightPalmRotation();
    auto left=c.leftPalmRotation();
    p.rightGrip=1;c.update(p);
    float fingertip=0;
    for(const auto& v:c.vertices()) fingertip=std::max(fingertip,glm::distance(point(v,open),point(v,c.skinMatrices())));
    check(fingertip>.035f&&fingertip<.20f,"hand closure displacement abnormal");
    p.rightRotation=glm::angleAxis(.18f,vec3(0,1,0))*right;
    p.rightRotationWeight=1;
    c.update(p);
    check(std::abs(glm::dot(p.rightRotation,c.rightPalmRotation()))>.99999f,"independent hand orientation");
    check(std::abs(glm::dot(left,c.leftPalmRotation()))>.99999f,"rotation leaked across hands");
    check(glm::distance(c.rightHand(),p.rightTarget)<.00005f,"hand position changed after orientation override");
    p={};p.leftWeight=p.rightWeight=1;
    float maxError=0;
    for(int i=0;i<600;++i) {
        p.time=float(i)/120;p.yaw=.38f*std::sin(p.time*.6f);
        p.feet=vec3(.15f,.07f,.02f);
        auto rot=glm::angleAxis(p.yaw,vec3(0,1,0));
        p.rightTarget=p.feet+rot*vec3(-.27f+.067f*std::sin(2.8f*p.time),1.17f+.115f*std::cos(2*p.time),.28f);
        p.leftTarget=p.feet+rot*vec3(.25f,1.18f,.26f+.05f*std::sin(2.1f*p.time));
        c.update(p);
        maxError=std::max({maxError,glm::distance(c.rightHand(),p.rightTarget),glm::distance(c.leftHand(),p.leftTarget)});
    }
    check(maxError<.00003f,"IK drift in rotating body space");
    auto replay=c.skinMatrices();
    auto q=p;q.rightTarget=vec3(3,3,3);
    c.update(q);
    check(glm::distance(c.rightHand(),c.rightShoulder())<.7f,"unreachable target stretched the arm");
    c.update(p);
    check(delta(replay,c.skinMatrices())==0,"non-deterministic pose after seek");
    using Clock=std::chrono::steady_clock;
    std::vector<double> ns;
    ns.reserve(300);
    double token=0;
    p.clip=1;p.blendClip=0;p.clipBlend=.35f;p.rightGrip=.65f;
    for(int trial=0;trial<310;++trial) {
        auto start=Clock::now();
        for(int i=0;i<50;++i) {
            p.time=float(i+trial*50)/120.f;c.update(p);
            token+=double(c.skinMatrices()[23][0][0]);
        }
        double elapsed=std::chrono::duration<double,std::nano>(Clock::now()-start).count();
        if(trial>=10) ns.push_back(elapsed/50.0);
    }
    std::sort(ns.begin(),ns.end());
    std::cout<<path.filename().string()<<" vertices="<<c.vertices().size()<<" triangles="<<c.indices().size()/3<<" slots="<<c.skinMatrices().size()
             <<" bind_y=["<<minY<<","<<maxY<<"] max_weight_error="<<maxW<<" walk_error_m="<<sampleError<<" max_ik_error_m="<<maxError
             <<" closure_m="<<fingertip<<" update_ns_batchmean_p50="<<ns[149]<<" p95="<<ns[284]<<" p99="<<ns[296]<<" token="<<token<<"\n";
}
}
int main(int argc,char** argv) {
    if(argc!=3) return 2;
    try {
        testCurves(argv[2]);
        model(fs::path(argv[1])/"studio.glb",true);
        model(fs::path(argv[1])/"companion.glb",false);
    } catch(const std::exception& ex){std::cerr<<ex.what()<<"\n";return 1;}
}
