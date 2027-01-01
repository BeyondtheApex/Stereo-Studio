#include "Score.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <iostream>
#include <memory>

namespace {
using namespace studio;
using glm::vec3;
using Json=nlohmann::json;
using Clock=std::chrono::steady_clock;
namespace fs=std::filesystem;

void require(bool ok,const char* message) {
    if(!ok)throw std::runtime_error(message);
}
template<class F> void reject(F action,const char* message) {
    try{action();}catch(const std::runtime_error&){return;}
    throw std::runtime_error(message);
}
struct Snapshot {
    std::vector<glm::mat4> palette;
    std::vector<float> shapes;
    glm::vec2 sleeves;
    std::array<vec3,8> points;
    explicit Snapshot(const Character& c)
        :palette(c.skinMatrices()),shapes(c.morphWeights()),sleeves(c.sleeveBlend()),
         points{c.root(),c.pelvis(),c.rightLeg().sole,c.leftLeg().sole,c.rightHand(),
                c.leftHand(),c.eyeCenter(),c.gazeDirection()} {}
    bool operator==(const Snapshot&) const=default;
};
void checkSharing(const Character& a,const Character& b) {
    require(a.sharesAsset(b)&&b.sharesAsset(a),"wrong asset identity");
    require(&a.vertices()==&b.vertices()&& &a.indices()==&b.indices()&&
            &a.primitives()==&b.primitives()&& &a.materials()==&b.materials()&&
            &a.textures()==&b.textures()&& &a.clips()==&b.clips()&&
            &a.skinOverrides()==&b.skinOverrides()&& &a.morphNames()==&b.morphNames()&&
            &a.morphRanges()==&b.morphRanges()&& &a.morphDeltas()==&b.morphDeltas(),
            "a static array was copied");
    require(a.skinMatrices().data()!=b.skinMatrices().data(),"palette was shared");
    if(!a.morphWeights().empty())require(a.morphWeights().data()!=b.morphWeights().data(),"shapes were shared");
}
Json score() {
    auto ir=Json::parse(R"({"duration":3,"skeleton":{
        "sources":[{"id":"bank","asset":"gestures.gltf"}],
        "clips":[{"source":"bank","clip":"wave","start":0,"end":3,"speed":0.83}],
        "expressions":[{"target":"eyeBlinkLeft","keys":[{"t":0,"value":0},{"t":2.1,"value":0.82}]},
                       {"target":"mouthSmileRight","keys":[{"t":0,"value":0.36}]}]}})");
#ifdef STUDIO_TEST_OZZ
    ir["skeleton"]["sources"][0]["sampler"]="ozz";
#endif
    return ir;
}
void runPose(Character& c,const Animation& animation,int actor,int frame) {
    CharacterPose p;
    p.time=float((frame*47+actor*27)%257)/90.f;
    p.yaw=actor*.72f;p.feet={actor*.9f,0,0};
    const auto q=glm::angleAxis(p.yaw,vec3(0,1,0));
    p.clip=1;p.clipBlend=.34f;
    p.leftTarget=p.feet+q*vec3(.24f,1.2f,.32f);
    p.leftWeight=.57f;
    p.leftElbowTarget=p.feet+q*vec3(.34f,.93f,-.33f);
    p.leftElbowWeight=.1f*(actor+1);
    p.rightFingers[0]=std::abs(std::sin(p.time));
    p.leftFoot.position=p.feet+q*vec3(.1f,0,.06f);
    p.leftFoot.rotation=q;p.leftFoot.plant=actor%2==1;
    animation.update(c,p);
    const auto target=c.eyeCenter()+q*vec3(.15f*std::sin(1.42f*p.time),.01f,.75f);
    c.trackGaze(target);
}
void simultaneous(Character& source, const Animation::Resolve& resolve) {
    constexpr int count=8,samples=257;
    const auto plan=score();
    std::array<std::vector<Snapshot>,count> expected;
    Character reference=source.instance();
    Animation animation;
    studio::score_test::compileScore(animation,plan,reference,resolve);
    for(int actor=0;actor<count;++actor)for(int frame=0;frame<samples;++frame) {
        runPose(reference,animation,actor,frame);
        expected[actor].emplace_back(reference);
    }
    auto worker=[&](int actor) {
        auto child=source.instance();
        Character& active=actor==0?source:child;
        auto clip=animation.bind(active);
        for(int frame=0;frame<samples;++frame) {
            runPose(active,clip,actor,frame);
            require(Snapshot(active)==expected[actor][frame],"parallel evaluation diverged from serial replay");
            if(frame%17==0) {
                auto sibling=source.instance();
                checkSharing(active,sibling);
                require(Snapshot(active)==expected[actor][frame],"constructing a sibling perturbed an active pose");
            }
        }
    };
    std::vector<std::future<void>> jobs;
    for(int i=0;i<count;++i)jobs.push_back(std::async(std::launch::async,worker,i));
    for(auto& job:jobs)job.get();
    std::cout<<" actors="<<count<<" parallel_samples="<<count*samples;
}
template<class T> size_t payload(const std::vector<T>& items) {return sizeof(T)*items.size();}
void cost(const Character& c) {
    size_t shared=payload(c.vertices())+payload(c.indices())+payload(c.primitives())+
                  payload(c.materials())+payload(c.morphDeltas())+payload(c.morphRanges())+
                  payload(c.skinOverrides());
    for(const auto& image:c.textures())shared+=image.bytes.size();
    std::vector<Character> crowd;
    constexpr int count=128;
    crowd.reserve(count);
    auto start=Clock::now();
    for(int i=0;i<count;++i)crowd.push_back(c.instance());
    auto us=std::chrono::duration<double,std::micro>(Clock::now()-start).count()/count;
    for(const auto& actor:crowd)checkSharing(c,actor);
    std::cout<<" instance_us="<<us<<" shared_payload_bytes="<<shared;
}
void verify(const fs::path& dir,const std::string& name) {
    const auto path=dir/name;
    auto resolve=[&dir](const fs::path& file){return dir/file;};
    Character a,b;
    require(!a.sharesAsset(b)&&!a.sharesAsset(a),"unloaded actor has an asset");
    reject([&](){auto missing=a.instance();},"created an empty instance");
    auto start=Clock::now();
    a.load(path);
    auto ms=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    std::cout<<name<<" load_ms="<<ms;
    const Snapshot rest(a);
    const auto plan=score();
    Animation clip;
    studio::score_test::compileScore(clip,plan,a,resolve);
    runPose(a,clip,1,58);
    const auto before=Snapshot(a);
    b=a.instance();
    require(Snapshot(b)==rest&&Snapshot(a)==before&&before!=rest,"instance did not start at neutral pose");
    checkSharing(a,b);
    require(Animation::inspect(a)==Animation::inspect(b),"instance lost calibration");
    reject([&](){clip.update(b,{});},"shared an actor-bound sampler");
    require(Snapshot(b)==rest,"failed animation update mutated a sibling");
    auto child=clip.bind(b);
    require(child.motionReport()==clip.motionReport(),"Rebinding lost compiled motion metadata");
    reject([&](){child.update(a,{});},"rebound sampler accepted the original actor");
    runPose(b,child,1,58);
    require(Snapshot(b)==before,"source and instance sampled different poses");
    reject([&](){a.load(dir/"missing-avatar.glb");},"missing avatar loaded");
    checkSharing(a,b);
    require(Snapshot(a)==before,"failed reload mutated active state");
    runPose(a,clip,1,58);
    a.load(path);
    require(!a.sharesAsset(b),"reload reused an old asset");
    require(Snapshot(a)==rest&&Snapshot(b)==before,"reloading disturbed an active sibling");
    reject([&](){clip.update(a,{});},"accepted an animation compiled before reload");
    reject([&](){auto invalid=clip.bind(a);},"rebound stale channels to a new asset generation");
    auto retained=clip.bind(b);
    runPose(b,retained,1,58);
    require(Snapshot(b)==before,"Live sibling lost compiled channels after reload");
    a={};
    auto descendant=b.instance();
    checkSharing(b,descendant);
    Character moved=std::move(b);
    require(!b.loaded()&&!b.sharesAsset(moved)&&moved.sharesAsset(descendant),"incorrect identity after move");
    runPose(moved,child,1,58);
    require(Snapshot(moved)==before,"program lost its owner on move");
    moved={};
    require(Snapshot(descendant)==rest,"last instance did not survive asset owner destruction");
    cost(descendant);
    simultaneous(descendant,resolve);
    std::cout<<"\n";
}
} // namespace

int main(int argc,char** argv) {
    try {
        require(argc==2,"expected avatar directory");
        for(auto file:{"studio.glb","companion.glb"})verify(argv[1],file);
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
