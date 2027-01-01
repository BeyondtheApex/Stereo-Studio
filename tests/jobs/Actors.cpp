#include "../character/Score.hpp"
#include "runtime/Jobs.hpp"
#include "runtime/jobs/Schedule.hpp"
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <numeric>

namespace {
using namespace studio;
namespace fs=std::filesystem;
using Clock=std::chrono::steady_clock;
using Json=nlohmann::json;

struct Role {
    Character character;
    Animation animation;
    glm::vec3 eyes;
};

// Real imported channels, two concurrent clips, nonuniform sampling and a
// second rig. Deliberately no renderer or physics in this CPU timing.
struct Crowd {
    std::vector<Role> roles;
    struct Sample {
        std::vector<Role>& roles;
        uint32_t index;
        CharacterPose lead;
        float phase{};
        jobs::Extent count()const{return {uint32_t(roles.size()-1)};}
        void prepare(){lead.clip=1;lead.clipBlend=.34f;lead.yaw=.4f;}
        void clock(){phase=float(index%360)/90.f;}
        void runOne(uint32_t id,CharacterPose p){
            p.time=std::fmod(float(index%360)/90.f+float(id)*.11f,4.f);
            p.yaw+=.02f*float(id);
            p.feet.x=float(id)*.65f;
            auto& r=roles[id];
            r.animation.update(r.character,p);
        }
        void others(uint32_t a,uint32_t b,uint32_t){for(;a<b;++a)runOne(a+1,{});}
        void hero(){lead.leftGrip=phase*.2f;runOne(0,lead);}
        void snapshot(){for(auto& role:roles)role.eyes=role.character.eyeCenter();}
        void attention(){
            for(size_t i=0;i<roles.size();++i)
                roles[i].character.trackGaze(roles[(i+1)%roles.size()].eyes+glm::vec3(0,0,.63f),.71f);
        }
    };
    jobs::Schedule<Sample> frame;
    double compileMs{};
    Crowd(uint32_t count,Character& asset,const fs::path& directory,bool ozz) {
        frame.task<&Sample::prepare>({"curve",{},{"baseline"}});
        frame.task<&Sample::clock>({"clock",{},{"phase"}});
        frame.range<&Sample::others,&Sample::count>({"batch",{},{"roles"}});
        frame.task<&Sample::hero>({"hero",{"baseline","phase"},{"lead"}});
        frame.task<&Sample::snapshot>({"targets",{"roles","lead"},{"eyes"},{},Jobs::Affinity::Owner});
        frame.task<&Sample::attention>({"gaze",{"eyes"},{},{},Jobs::Affinity::Owner});
        frame.compile();
        Json score=Json::parse(R"({"duration":4,"skeleton":{
            "sources":[{"id":"bank","asset":"studio.glb","translation":"all"}],
            "clips":[{"source":"bank","clip":0,"start":0,"end":4,"speed":0.73,"weight":0.45},
                     {"source":"bank","clip":1,"start":0,"end":4,"speed":1.21,"weight":0.55}],
            "expressions":[{"target":"eyeBlinkLeft","keys":[{"t":0,"value":0},{"t":2,"value":0.75}]}]}})");
        if(ozz)score["skeleton"]["sources"][0]["sampler"]="ozz";
        auto start=Clock::now();
        roles.resize(count);
        for(auto& role:roles) {
            role.character=asset.instance();
            studio::score_test::compileScore(role.animation,score,role.character,[&](auto file){return directory/file;});
        }
        compileMs=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
        if(count>1) {
            bool rejected=false;
            try {
                auto copy=roles[0].animation;
                copy.update(roles[1].character,{});
            } catch(const std::exception&){rejected=true;}
            if(!rejected)throw std::runtime_error("cross-instance sampler accepted");
        }
    }

    void sample(Jobs& jobs,Jobs::Mode mode,uint32_t index,jobs::FrameProfile* profile=nullptr) {
        Sample state{roles,index,{}};
        frame.dispatch(jobs,state,mode,profile);
    }
    template<class T> static bool same(const std::vector<T>& a,const std::vector<T>& b) {
        return a.size()==b.size()&&(a.empty()||std::memcmp(a.data(),b.data(),a.size()*sizeof(T))==0);
    }
    void compare(const Crowd& other) const {
        for(size_t i=0;i<roles.size();++i) {
            const auto& a=roles[i].character;
            const auto& b=other.roles[i].character;
            if(!a.sharesAsset(b)||a.skinMatrices().data()==b.skinMatrices().data()||
               !same(a.skinMatrices(),b.skinMatrices())||!same(a.morphWeights(),b.morphWeights()))
                throw std::runtime_error("serial / task pose mismatch at role "+std::to_string(i));
        }
    }
};

int64_t quantile(const std::vector<int64_t>& sorted,double q) {
    return sorted[size_t(std::ceil(q*double(sorted.size())))-1];
}

void run(const fs::path& directory,const std::string& name,bool ozz,uint32_t count,uint32_t frames) {
    Character asset;
    asset.load(directory/name);
    Jobs jobs(4);
    Crowd serial(count,asset,directory,ozz),parallel(count,asset,directory,ozz);
    uint64_t participants=0;
    std::unique_ptr<Crowd> native;
    if(ozz)native=std::make_unique<Crowd>(count,asset,directory,false);
    float maxError=0;
    for(uint32_t i=0;i<129;++i) {
        auto f=(i*47)%357;
        jobs::FrameProfile profile;
        serial.sample(jobs,Jobs::Mode::Serial,f);
        parallel.sample(jobs,Jobs::Mode::Automatic,f,&profile);
        for(auto& stage:profile.nodes)participants|=stage.workers;
        serial.compare(parallel);
        if(native) {
            native->sample(jobs,Jobs::Mode::Serial,f);
            auto points=[](const Character& c){
                return std::array{c.leftHand(),c.rightHand(),c.leftElbow(),c.rightElbow(),
                                  c.leftLeg().sole,c.rightLeg().sole};
            };
            for(size_t role=0;role<count;++role) {
                auto ref=points(native->roles[role].character);
                auto tested=points(serial.roles[role].character);
                for(size_t j=0;j<ref.size();++j) {
                    auto delta=glm::distance(ref[j],tested[j]);
                    if(!std::isfinite(delta))throw std::runtime_error("nonfinite hybrid sample");
                    maxError=std::max(maxError,delta);
                }
            }
        }
    }
    std::cout<<"model="<<name<<" sampler="<<(ozz?"ozz":"native")<<" actors="<<count
             <<" frames=129 workers_seen="<<participants<<" verify=PASS"
             <<" prepare_ms="<<parallel.compileMs<<" hybrid_max_mm="<<maxError*1000<<'\n';
    // Same 2.5 mm limit as the MotionLibrary single-actor cross check.
    if(maxError>=.0025f)throw std::runtime_error("hybrid motion exceeded world-space tolerance");
    if(!frames)return;
    for(int repetition=0;repetition<4;++repetition)for(int choice=0;choice<2;++choice) {
        const bool scheduled=((choice+repetition)%2)!=0;
        auto& crowd=scheduled?parallel:serial;
        auto mode=scheduled?Jobs::Mode::Automatic:Jobs::Mode::Serial;
        std::vector<int64_t> ns;
        ns.reserve(frames);
        for(uint32_t i=0;i<frames+60;++i) {
            auto start=Clock::now();
            crowd.sample(jobs,mode,i);
            auto dt=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count();
            if(i>=60)ns.push_back(dt);
        }
        std::sort(ns.begin(),ns.end());
        std::cout<<"model="<<name<<" sampler="<<(ozz?"ozz":"native")<<" actors="<<count
                 <<" frames="<<frames<<" trial="<<repetition<<" backend="<<(scheduled?"enki":"serial")
                 <<" p50_ns="<<quantile(ns,.50)<<" p95_ns="<<quantile(ns,.95)
                 <<" p99_ns="<<quantile(ns,.99)<<" max_ns="<<ns.back()<<'\n';
    }
    serial.compare(parallel);
}
} // namespace

int main(int argc,char** argv) try {
    if(argc<2||argc>3)throw std::invalid_argument("studio_jobs_actors ASSET_DIRECTORY [TIMED_FRAMES]");
    const uint32_t frames=argc==3?uint32_t(std::stoul(argv[2])):0;
    for(auto name:{"studio.glb","companion.glb"})for(auto count:{1u,2u,4u,8u,16u}) {
        run(argv[1],name,false,count,frames);
#ifdef STUDIO_TEST_OZZ
        run(argv[1],name,true,count,frames);
#endif
    }
} catch(const std::exception& ex) {std::cerr<<ex.what()<<'\n';return 1;}
