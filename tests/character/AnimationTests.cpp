#include "Score.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace studio;
using Json=nlohmann::json;
using Palette=std::vector<glm::mat4>;
void require(bool value,std::string_view reason) {
    if(!value)throw std::runtime_error(std::string(reason));
}
float delta(const Palette& a,const Palette& b) {
    require(a.size()==b.size(),"palette size changed");
    float worst=0;
    for(size_t i=0;i<a.size();++i)for(int j=0;j<4;++j)for(int k=0;k<4;++k) {
        float x=std::abs(a[i][j][k]-b[i][j][k]);
        require(std::isfinite(x),"nonfinite pose");
        worst=std::max(worst,x);
    }
    return worst;
}
template<class F> void reject(F f,std::string_view reason) {
    try {f();}catch(const std::exception& e){
        if(std::string_view(e.what()).find(reason)!=std::string_view::npos)return;
        throw;
    }
    throw std::runtime_error("Expected rejection for "+std::string(reason));
}
void layerRecords() {
    using Input=wire::ClipLayerInput;
    const Json base{{"clip","1"},{"start",0},{"end",4}};
    const auto named=base.get<Input>();
    require(std::get<std::string>(named.clip)=="1"&&named.loop&&named.includeEnd&&named.weight==1&&named.speed==1&&
            named.fadeIn==0&&named.fadeOut==0&&named.offset==0&&
            named.mode==wire::ClipBlendMode::Override&&!named.mask&&!named.source&&!named.rootMotion,
            "changed defaults or numeric-looking clip name");
    const Json roundTrip=named;
    require(roundTrip.at("clip").is_string()&&roundTrip.get<Input>()==named,"symbol round trip");
    for(const auto& scalar:Json::parse(R"([0,1.0,4294967295])")){
        auto value=base;
        value["clip"]=scalar;
        auto item=value.get<Input>();
        const Json result=item;
        require(result.at("clip")==scalar&&result.at("clip").is_number_unsigned()&&result.get<Input>()==item,
                "numeric clip round trip");
    }
    for(const auto& scalar:Json::parse(R"([null,true,"",-1,0.5,4294967296,{},[]])")){
        auto value=base;
        value["clip"]=scalar;
        reject([&]{(void)value.get<Input>();},"clip");
    }
}
void test(const std::filesystem::path& asset,const Json& performance) {
    Character c; c.load(asset);
    const auto info=Animation::inspect(c);
    require(info.at("joints").size()>=24&&info.at("clips").size()>=2,"inspect lost rig metadata");
    require(studio::score_test::scoreAsset(performance)=="assets/characters/studio.glb","wrong asset");
    Animation motion;
    CharacterPose p;
    const auto reference=[&](CharacterPose direct){ c.update(direct); return c.skinMatrices(); };
    const auto pose=[&]{motion.update(c,p);return c.skinMatrices();};
    Json program=Json::parse(R"({"duration":4,"skeleton":{"clips":[{"clip":"walk","start":0,"end":4}]}})");
    auto& layers=program["skeleton"]["clips"];
    studio::score_test::compileScore(motion,program,c);
    require(motion.active(),"clip was ignored");
    float worst=0;
    for(int i=0;i<=400;++i) {
        p.time=.01f*i;
        auto direct=p;
        direct.clip=1;
        const auto expected=reference(direct);
        worst=std::max(worst,delta(pose(),expected));
    }
    require(worst<2.e-5f,"full override does not match direct sampling");
    p.time=1.5f;
    layers[0].update({{"offset",.7},{"start",1},{"speed",-0.6},{"loop",false}});
    studio::score_test::compileScore(motion,program,c);
    auto direct=p;direct.clip=1;direct.loop=false;direct.time=.4f;
    auto expected=reference(direct);
    require(delta(pose(),expected)<2.e-5f,"clip offset, direction, speed or start");
    p.time=3;
    direct.time=0;
    expected=reference(direct);
    require(delta(pose(),expected)<2.e-5f,"reverse playback clamp");
    // Interpolate the actual native clips once through the direct player,
    // once through two normalized layers in a 1 second crossfade.
    layers=Json::parse(R"([{"clip":"walk","start":0,"end":1,"fadeOut":1},{"clip":0,"start":0,"end":1,"fadeIn":1}])");
    studio::score_test::compileScore(motion,program,c);
    for(int i=0;i<=100;++i) {
        p.time=.01f*i;
        direct=p;direct.clip=1;direct.blendClip=0;direct.clipBlend=p.time;
        expected=reference(direct);
        worst=std::max(worst,delta(pose(),expected));
    }
    require(worst<2.e-5f,"crossfade discontinuity");
    // Keep the sample phases fixed. At exactly one second both authored
    // clips meet. Distinguish an inclusive endpoint from a hard switch.
    layers=Json::parse(R"([{"clip":1,"start":0,"end":1,"offset":0.5,"speed":0},
                           {"clip":0,"start":1,"end":4,"offset":0.5,"speed":0}])");
    studio::score_test::compileScore(motion,program,c);
    auto fixed=p;fixed.time=.5f;fixed.clip=1;
    const auto older=reference(fixed);
    fixed.clip=0;
    const auto newer=reference(fixed);
    fixed.clip=1;fixed.blendClip=0;fixed.clipBlend=.5f;
    const auto mixture=reference(fixed);
    p.time=std::nextafter(1.f,0.f);
    const auto before=pose();
    p.time=std::nextafter(1.f,2.f);
    const auto after=pose();
    p.time=1.f;
    const auto boundary=pose();
    require(delta(before,older)<2.e-5f&&delta(after,newer)<2.e-5f&&
            delta(boundary,mixture)<2.e-5f&&delta(boundary,newer)>.01f,"legacy boundary control");

    layers[0]["includeEnd"]=true;
    studio::score_test::compileScore(motion,program,c);
    require(delta(pose(),mixture)<2.e-5f,"explicit closed endpoint changed");
    layers[0]["includeEnd"]=false;
    studio::score_test::compileScore(motion,program,c);
    for(float t:{1.f,std::nextafter(1.f,2.f),1.f,std::nextafter(1.f,0.f),1.f}) {
        p.time=t;
        require(delta(pose(),t<1.f?older:newer)<2.e-5f,"half-open clip activation on seek");
    }
    p.time=.42f;
    layers=Json::parse(R"([{"clip":"walk","start":0,"end":4,"mask":["RightArm"]}])");
    const auto idle=reference(p);
    auto left=c.leftHand(),right=c.rightHand();
    studio::score_test::compileScore(motion,program,c);
    const auto arm=pose();
    require(glm::distance(c.leftHand(),left)<2.e-5f&&glm::distance(c.rightHand(),right)>.03f,"limb mask affected other limb");
    require(delta(arm,idle)>.1f,"mask not applied");
    p.rightTarget=c.rightShoulder()+glm::vec3(-.09f,-.27f,.32f); p.rightWeight=1;
    pose();
    require(glm::distance(c.rightHand(),p.rightTarget)<2.e-5f,"IK was not last");
    p.rightWeight=0;
    layers=Json::array();
    auto& bones=program["skeleton"]["bones"];
    bones=Json::parse(R"([{"joint":"Head","mode":"additive","keys":[{"t":0,"value":[0,0,0,1],"ease":"step"},{"t":1,"value":[0,1,0,2]}]}])");
    studio::score_test::compileScore(motion,program,c);
    require(delta(idle,pose())<2.e-5f,"step advanced early");
    p.time=1;
    expected=reference(p);
    require(delta(expected,pose())>.2f,"step did not advance at key");
    left=c.leftHand();right=c.rightHand();
    bones[0]["keys"][1]["value"]=Json::array({0,-1,0,-2});
    const auto frame=pose();
    studio::score_test::compileScore(motion,program,c);
    require(delta(frame,pose())<2.e-5f,"quaternion sign affected pose");
    require(glm::distance(left,c.leftHand())<2.e-5f&&glm::distance(right,c.rightHand())<2.e-5f,"bone channel escaped its branch");
    const auto invalid=[&](const Json& spec,std::string_view why) {
        reject([&]{studio::score_test::compileScore(motion,Json{{"duration",4},{"skeleton",spec}},c);},why);
        require(delta(frame,pose())<2.e-5f,"invalid reload corrupted prior program");
    };
    invalid({{"asset","../bad.glb"}},"relative");
    invalid({{"foo",true}},"skeleton.foo");
    invalid(Json::parse(R"({"clips":[{"clip":"fly","start":0,"end":4}]})"),"unknown clip");
    invalid(Json::parse(R"({"clips":[{"clip":2,"start":0,"end":4}]})"),"index out");
    invalid(Json::parse(R"({"clips":[{"clip":1,"start":0,"end":1,"fadeIn":0.7,"fadeOut":0.4}]})"),"fades");
    invalid(Json::parse(R"({"clips":[{"clip":false,"start":0,"end":1}]})"),"clips[0].clip");
    invalid(Json::parse(R"({"clips":[{"clip":1,"start":0,"end":1,"includeEnd":0}]})"),"clips[0].includeEnd");
    invalid(Json::parse(R"({"clips":[{"clip":1,"start":0,"end":1,"mask":["RightArm",""]}]})"),"clips[0].mask[1]");
    invalid(Json::parse(R"({"clips":[{"clip":1,"start":0,"end":1,"speed":16.01}]})"),"clips[0].speed");
    invalid(Json::parse(R"({"clips":[{"clip":1,"start":0,"end":1,"slot":true}]})"),"clips[0].slot");
    invalid(Json::parse(R"({"clips":[{"clip":"1","start":0,"end":1}]})"),"unknown clip");
    invalid(Json::parse(R"({"clips":[{"clip":1,"start":0,"end":4,"mask":["omitted"]}]})"),"unknown mask");
    invalid(Json::parse(R"({"bones":[{"joint":"Neck","keys":[]}]})"),"skeleton.bones[0].keys");
    invalid(Json::parse(R"({"bones":[{"joint":"Neck","keys":[{"t":0,"value":[0,0,0,1]}]}]})"),"unknown bone");
    invalid(Json::parse(R"({"bones":[{"joint":"Head","keys":[{"t":0,"value":[0,0,0,0]}]}]})"),"invalid local");
    invalid(Json::parse(R"({"bones":[{"joint":"Head","keys":[{"t":0,"value":[0,0,0,1]},{"t":0,"value":[0,0,0,1]}]}]})"),"increase");
    studio::score_test::compileScore(motion,performance,c);
    std::vector<Palette> original;
    for(int i=0;i<=480;++i){p.time=i/60.f;original.push_back(pose());}
    for(int i=0;i<=480;++i){int k=(103*i)%481;p.time=k/60.f;require(delta(original[k],pose())<1.e-6f,"seek is not deterministic");}
    c.load(asset);
    reject([&]{pose();},"rig changed");
    studio::score_test::compileScore(motion,Json::object(),c);
    require(!motion.active(),"no skeleton should clear prior layers");
    std::cout<<asset.filename()<<" direct and crossfade matrix max "<<worst<<", 481 reproducible seeks, 17 invalid reloads\n";
}
}
int main(int argc,char** argv) {
    try {
        require(argc==3,"animation_tests ASSETS PERFORMANCE");
        layerRecords();
        Json performance=Json::parse(std::ifstream(argv[2]));
        for(const auto name:{"studio.glb","companion.glb"})test(std::filesystem::path(argv[1])/name,performance);
        return 0;
    } catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
