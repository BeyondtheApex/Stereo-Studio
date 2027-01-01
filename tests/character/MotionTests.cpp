#include "Score.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numbers>
#include <numeric>

using namespace studio;
using Json=nlohmann::json;
using glm::vec3;
using glm::mat4;
using Clock=std::chrono::steady_clock;
namespace fs=std::filesystem;
namespace {
constexpr vec3 Y{0,1,0},Z{0,0,1};
void require(bool condition,const char* message) {
    if(!condition)throw std::runtime_error(message);
}
float maxDeviation(const std::vector<mat4>& a,const std::vector<mat4>& b) {
    float worst=0;
    require(a.size()==b.size(),"palette size changed");
    for(size_t i=0;i<a.size();++i)
        for(int j=0;j<4;++j)for(int k=0;k<4;++k) {
            const float diff=std::abs(a[i][j][k]-b[i][j][k]);
            require(std::isfinite(diff),"invalid transform");
            worst=std::max(worst,diff);
        }
    return worst;
}
Json layer(Json clip,float end=4) {
    return {{"source","bank"},{"clip",clip},{"start",0},{"end",end}};
}
Json score(const std::string& name,Json layers) {
    if(layers.is_object())layers=Json::array({layers});
    Json source={{"id","bank"},{"asset","assets/characters/"+name},{"translation","all"}};
    return {{"duration",4},{"skeleton",{{"sources",Json::array({source})},{"clips",layers}}}};
}
Json& source(Json& ir){return ir["skeleton"]["sources"][0];}
Json& first(Json& ir){return ir["skeleton"]["clips"][0];}

void sourceRecords() {
    using Input=wire::MotionSourceInput;
    const Json base={{"id","123-Z_"},{"asset","a.glb"}};
    const auto defaults=base.get<Input>();
    require(defaults.translation==wire::MotionTranslation::Root&&defaults.sampler==wire::MotionSampler::Native&&
            !defaults.root&&!defaults.joints&&!defaults.scale&&!defaults.yaw,"source defaults changed");
    auto good=base;
    good["id"]=std::string(64,'a');
    good["joints"]=Json::object();
    for(int i=0;i<4096;++i)good["joints"][std::to_string(i)]="j"+std::to_string(i);
    const auto decoded=good.get<Input>();
    const Json again=decoded;
    require(decoded.joints&&decoded.joints->size()==4096&&decoded.joints->at("1024")=="j1024"&&
            again["joints"]==good["joints"]&&again.get<Input>()==decoded,"joint mapping round trip");
    auto rejectValue=[](const Json& value,std::string_view at){
        try{(void)value.get<Input>();}
        catch(const std::invalid_argument& e){
            require(std::string_view(e.what()).contains(at),"wrong motion source field reported");
            return;
        }
        throw std::runtime_error("unsupported source was accepted");
    };
    good["joints"]["overflow"]="too many";
    rejectValue(good,"joints");
    for(auto id:{std::string(),std::string("x!"),std::string("x\n"),std::string(65,'a')}) {
        auto bad=base;bad["id"]=id;rejectValue(bad,"id");
    }
    for(const auto& mapping:Json::parse(R"([{},null,[],{"":"target"},{"src":""},{"src":null},{"src":1}])")) {
        auto bad=base;bad["joints"]=mapping;
        rejectValue(bad,"joints");
    }
    auto bad=base;bad["joints"]={{"bone.id",false}};
    rejectValue(bad,"joints[\"bone.id\"]");
    std::string globe;
    for(int i=0;i<1020;++i)globe+="\xf0\x9f\x8c\x90";
    auto longPath=base;longPath["asset"]=globe+".glb";
    require(longPath.get<Input>().asset==globe+".glb"&&studio::score_test::scoreAsset({{"skeleton",{{"asset",longPath.at("asset")}}}})==globe+".glb",
            "code point limit split non-BMP path");
    longPath["asset"]=globe+"x.glb";
    rejectValue(longPath,"asset");
}
void travel(Character& c,const Animation::Resolve& resolve) {
    auto ir=score("gestures.gltf",{layer("quarterTurn")});
    auto& l=first(ir);
    l["rootMotion"]="extract";
    const float height=Animation::inspect(c).at("height");
    source(ir)["scale"]=height/1.72f;
    Animation a;
    studio::score_test::compileScore(a,ir,c,resolve);
    auto report=a.motionReport();
    require(report.at("rootKeys").get<int>()>=480,"no extracted root timeline");
    const auto& summary=report.at("layers")[0];
    require(std::abs(summary.at("yaw").get<float>()-.45f)<1.e-5f,"wrong source facing");
    require(summary.at("root")=="Pelvis","automatic pelvis mapping failed");
    CharacterPose p;
    p.yaw=.34f;p.feet={-.3f,0,.68f};
    auto relative=[&](vec3 pos){return p.feet+glm::angleAxis(p.yaw,Y)*(pos*(p.height/1.72f));};
    float worst=0,turn=0;
    const auto at=[&](float t,vec3 pos,float angle) {
        p.time=t;a.update(c,p);
        worst=std::max(worst,glm::distance(c.root(),relative(pos)));
        turn=std::max(turn,std::abs(c.rootYaw()-p.yaw-angle));
    };
    const float q=std::numbers::pi_v<float>/2.f;
    // Full loops compose in SE(2); negative speed goes through the inverse.
    at(4,{0,0,0},4*q);at(1.5f,{.5f,0,1},1.5f*q);
    at(.5f,{0,0,.5f},.5f*q);at(2,{1,0,1},2*q);at(3,{1,0,0},3*q);
    p.height=1.45f;at(1.21f,{.21f,0,1},1.21f*q);
    l["speed"]=-1.f;studio::score_test::compileScore(a,ir,c,resolve);at(1,{1,0,0},-q);at(2,{1,0,1},-2*q);
    l["speed"]=2.f;l["offset"]=.25f;l["loop"]=false;studio::score_test::compileScore(a,ir,c,resolve);
    const auto delta=glm::angleAxis(-.25f*q,Y)*Z*.75f;
    at(2,delta,.75f*q);at(0,{0,0,0},0);
    l["clip"]="advance";l["offset"]=0;l["loop"]=true;l["speed"]=1;
    l["start"]=.25f;l["end"]=2.75f;l["fadeIn"]=.5f;l["fadeOut"]=.5f;studio::score_test::compileScore(a,ir,c,resolve);
    at(0,{0,0,0},0);at(.50f,{0,0,.0625f},0);at(3.1f,{0,0,2},0);
    // At a long timeline position one float spans enough travel to see
    // a false hold, even though the midpoint rounds to the boundary.
    auto cut=ir;
    cut["duration"]=2050;
    constexpr float t=2048.f;
    const float left=std::nextafter(t,0.f),right=std::nextafter(t,2050.f);
    auto& outgoing=first(cut);
    outgoing.update({{"start",left},{"end",t},{"fadeIn",0},{"fadeOut",0},{"speed",16},{"includeEnd",false}});
    auto incoming=outgoing;
    incoming.update({{"start",t},{"end",right},{"speed",4},{"includeEnd",true}});
    cut["skeleton"]["clips"].push_back(incoming);
    studio::score_test::compileScore(a,cut,c,resolve);
    const float advance=16.f*(t-left),both=advance+4.f*(right-t);
    at(right,{0,0,both},0);at(t,{0,0,advance},0);at(left,{0,0,0},0);at(2050,{0,0,both},0);
    auto merged=ir;
    auto& list=merged["skeleton"]["clips"];
    list[0]["start"]=0;list[0]["fadeIn"]=0;list[0]["end"]=2;
    auto second=list[0];
    second["start"]=1.5;second["end"]=4;second["fadeIn"]=.5f;
    second["fadeOut"]=0;second["speed"]=2;
    list.push_back(second);studio::score_test::compileScore(a,merged,c,resolve);
    at(4,{0,0,6.25f},0);
    l["start"]=0;l["fadeIn"]=0;l["fadeOut"]=0;l["rootMotion"]="inPlace";
    studio::score_test::compileScore(a,ir,c,resolve);
    at(0,{0,0,0},0);const auto bind=c.pelvis();
    at(.5f,{0,0,0},0);const auto lift=c.pelvis()-bind;
    require(std::abs(lift.y-.035f*p.height/1.72f)<2.e-5f&&std::hypot(lift.x,lift.z)<2.e-5f,
            "in-place removed vertical movement or retained horizontal movement");
    l["rootMotion"]="bone";studio::score_test::compileScore(a,ir,c,resolve);
    at(.5f,{0,0,0},0);const auto displacement=c.pelvis()-bind;
    require(glm::distance(displacement,relative({0,.035f,.5f})-p.feet)<2.e-5f,"bone displacement wrong");
    std::cout<<"root_m="<<worst<<" root_rad="<<turn<<" ";
    require(worst<.00015f&&turn<.00015f,"root motion drifted with seek, speed, heading or loop");
}

void reject(Character& c,const Animation::Resolve& resolve) {
    auto valid=score("gestures.gltf",{layer("wave")});
    Animation a;studio::score_test::compileScore(a,valid,c,resolve);
    CharacterPose p;p.time=.83f;
    a.update(c,p);
    auto reference=c.skinMatrices();
    int count=0;
    auto bad=[&](auto mutate) {
        auto ir=valid;mutate(ir,source(ir),first(ir));
        try{studio::score_test::compileScore(a,ir,c,resolve);}catch(const std::exception&){
            ++count;a.update(c,p);
            require(maxDeviation(reference,c.skinMatrices())==0,"rejected import destroyed active animation");
            return;
        }
        throw std::runtime_error("bad external motion accepted");
    };
    bad([](auto&,auto& s,auto&){s["asset"]="../bad.glb";});
    bad([](auto&,auto& s,auto&){s["scale"]=0;});
    bad([](auto&,auto& s,auto&){s["yaw"]="120";});
    bad([](auto&,auto& s,auto&){s["id"]="bank 2";});
    bad([](auto&,auto& s,auto&){s["joints"]={{"Back","Spine"}};});
    bad([](auto&,auto& s,auto&){s["joints"]={{"Travel","Missing"}};});
    bad([](auto&,auto& s,auto&){s["joints"]={{"Pelvis","Hips"},{"Travel","Hips"}};});
    bad([](auto&,auto& s,auto&){s["root"]="unknown";});
    bad([](auto&,auto& s,auto&){s["translation"]="bad";});
    bad([](auto&,auto& s,auto&){s["sampler"]="bad";});
    bad([](auto&,auto&,auto& l){l["source"]="missing";});
    bad([](auto&,auto&,auto& l){l["clip"]="walk";});
    bad([](auto&,auto&,auto& l){l["clip"]=999;});
    bad([](auto&,auto&,auto& l){l["rootMotion"]="extract";});
    bad([](auto&,auto&,auto& l){l["rootMotion"]="frozen";});
    bad([](auto&,auto&,auto& l){l["mask"]={"LeftArm"};});
    bad([](auto&,auto&,auto& l){l["clip"]="advance";l["rootMotion"]="extract";l["mode"]="additive";});
    bad([](auto& x,auto&,auto& l){
        l["clip"]="advance";l["rootMotion"]="extract";
        x["skeleton"]["locomotion"]["root"]=Json::array({{{"t",0}}});
    });
    bad([](auto& x,auto& s,auto&){auto duplicate=s;x["skeleton"]["sources"].push_back(duplicate);});
    bad([](auto& x,auto& s,auto&){auto duplicate=s;duplicate["id"]="unused";x["skeleton"]["sources"].push_back(duplicate);});
#if !defined(STUDIO_TEST_OZZ)
    bad([](auto&,auto& s,auto&){s["sampler"]="ozz";});
#endif
    std::cout<<"rejected="<<count<<" rollback_ok ";
}
void fixture(Character& c,const Animation::Resolve& resolve,const std::string& file,const Json& demo) {
    Animation a,b;
    auto from=score(file,{layer(0),layer("walk")});
    first(from)["weight"]=.65f;from["skeleton"]["clips"][1]["weight"]=.35f;
    auto local=from;
    local["skeleton"].erase("sources");
    for(auto& l:local["skeleton"]["clips"])l.erase("source");
    studio::score_test::compileScore(a,from,c,resolve);studio::score_test::compileScore(b,local,c,resolve);
    float err=0;
    CharacterPose pose;
    for(int k=0;k<=240;++k) {
        pose.time=(k*19%241)/60.f;
        b.update(c,pose);auto truth=c.skinMatrices();
        a.update(c,pose);
        err=std::max(err,maxDeviation(truth,c.skinMatrices()));
    }
    std::cout<<"native_same_rig_matrix="<<err<<" ";
    require(err<2.e-5f,"same-rig motion import changed the pose");
    studio::score_test::compileScore(a,demo,c,resolve);
    auto report=a.motionReport();
    require(report["layers"].size()==5,"missing external layers");
    require(std::abs(report["layers"][1]["yaw"].get<float>()-.45f)<1.e-6f,"gesture facing mismatch");
    require(report["layers"][1]["channels"]==4,"semantic aliases failed");
    float highest=0,contacts=0;
    std::vector<std::vector<mat4>> frames;
    for(int k=0;k<240;++k) {
        pose.time=k/30.f;
        a.update(c,pose);frames.push_back(c.skinMatrices());
        highest=std::max(highest,c.rightHand().y);
        for(auto leg:{c.leftLeg(),c.rightLeg()})if(leg.planted)contacts=std::max(contacts,leg.targetError);
    }
    for(int i=0;i<240;++i) {
        int k=(i*157)%240;
        pose.time=k/30.f;a.update(c,pose);
        require(maxDeviation(frames[k],c.skinMatrices())<1.e-6f,"external clip not seekable");
    }
    std::cout<<"wave_peak_m="<<highest<<" contacts_m="<<contacts<<" ";
    require(highest>1.32f&&highest<1.90f&&contacts<5.e-5f,"external arm gesture or planted foot failed");

    auto badge=score("gestures.gltf",{layer("wave")});
    first(badge)["mask"]={"RightArm"};
    studio::score_test::compileScore(a,badge,c,resolve);
    pose.time=.65f;c.update(pose);
    auto left=c.leftHand(),right=c.rightHand();
    a.update(c,pose);
    require(glm::distance(c.leftHand(),left)<2.e-6f&&glm::distance(c.rightHand(),right)>.45f,"bad imported mask");
    auto target=c.rightHand()+vec3(.04f,-.07f,.03f);
    pose.rightTarget=target;pose.rightWeight=1;
    a.update(c,pose);
    require(glm::distance(c.rightHand(),target)<.001f,"IK failed to take control after retargeting");
}
void cost(Character& c,const Animation::Resolve& resolve,const std::string& file) {
    auto ir=score(file,{layer("walk"),layer("run")});
    first(ir)["weight"]=.65f;
    auto& b=ir["skeleton"]["clips"][1];b["weight"]=.35f;b["speed"]=.90f;
    Animation a;
    auto start=Clock::now();studio::score_test::compileScore(a,ir,c,resolve);
    double load=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    Animation second;
    start=Clock::now();studio::score_test::compileScore(second,ir,c,resolve);
    auto shared=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    std::cout<<"compile_cold_ms="<<load<<" warm_ms="<<shared<<" ";
    auto bench=[&](const char* name,Animation& animation) {
        std::vector<double> series;
        double token=0;
        CharacterPose p;
        for(int i=-12;i<120;++i) {
            auto t=Clock::now();
            for(int j=0;j<60;++j) {
                p.time=((i+12)*60+j)%180/60.f;
                animation.update(c,p);
                token+=c.rightHand().z;
            }
            if(i>=0)series.push_back(std::chrono::duration<double,std::nano>(Clock::now()-t).count()/60);
        }
        std::sort(series.begin(),series.end());
        std::cout<<name<<"_batch_ns_p50="<<int(series[60])<<" p95="<<int(series[114])<<" token="<<token<<" ";
    };
    bench("native",a);
#if defined(STUDIO_TEST_OZZ)
    source(ir)["sampler"]="ozz";
    Animation fast;
    studio::score_test::compileScore(fast,ir,c,resolve);
    require(fast.motionReport()["layers"][0]["compressedBytes"].get<size_t>()>0,"no compressed clip");
    bench("ozz",fast);
    float max=0;
    for(int i=0;i<=480;++i) {
        CharacterPose p;p.time=((i*191)%481)/120.f;
        a.update(c,p);
        std::array<vec3,6> x{c.rightLeg().sole,c.leftLeg().sole,c.rightHand(),c.leftHand(),c.leftElbow(),c.rightElbow()};
        fast.update(c,p);
        std::array<vec3,6> y{c.rightLeg().sole,c.leftLeg().sole,c.rightHand(),c.leftHand(),c.leftElbow(),c.rightElbow()};
        for(size_t j=0;j<x.size();++j)max=std::max(max,glm::distance(x[j],y[j]));
    }
    std::cout<<"hybrid_max_mm="<<max*1000<<" ";
    require(max<.0025f,"optional ozz sampling deviated too far");
    // This clip comprises a glTF Hermite channel and a step channel. Both
    // must bypass interpolation and half-float conversion in the accelerator.
    auto discrete=score("gestures.gltf",{layer("nod")});
    studio::score_test::compileScore(a,discrete,c,resolve);
    source(discrete)["sampler"]="ozz";studio::score_test::compileScore(fast,discrete,c,resolve);
    for(float t:{.149999f,.15f,.150001f,.35f,.49f,.81f}) {
        CharacterPose p;p.time=t;a.update(c,p);auto ref=c.skinMatrices();
        fast.update(c,p);require(maxDeviation(ref,c.skinMatrices())==0,"nonlinear glTF channel changed in ozz");
    }
#endif
}
} // namespace
int main(int argc,char** argv) {
    try {
        require(argc==2,"need project directory");
        sourceRecords();
        fs::path home=argv[1];
        Animation::Resolve resolve=[&](const auto& p){return home/p;};
        auto catalog=Animation::inspectMotion(resolve("assets/characters/gestures.gltf"));
        require(catalog["clips"].size()==5&&catalog["clips"][4]["keysBegin"]==.25,"source metadata invalid");
        auto demo=Json::parse(std::ifstream(home/"authoring/examples/locomotion-library.ir.json"));
        for(std::string file:{"studio.glb","companion.glb"}) {
            std::cout<<file<<" ";
            Character actor;actor.load(resolve("assets/characters/"+file));
            travel(actor,resolve);reject(actor,resolve);fixture(actor,resolve,file,demo);
            cost(actor,resolve,file=="studio.glb"?"companion.glb":"studio.glb");
            std::cout<<"\n";
        }
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
