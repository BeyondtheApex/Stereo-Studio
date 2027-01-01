#include "Device.hpp"
#include <array>
#include <glm/common.hpp>

namespace {
using namespace studio_test;
struct Key {
    float time;
    glm::vec3 target;
    bool grip{};
};

// Frozen reproduction of the first 2026-12-26 interaction trace. Live
// creative timelines may legitimately change without invalidating this test.
Key recorded(float t) {
    static constexpr Key keys[]={
        {0,{-.40f,1.18f,.23f}},{.50f,{-.27f,1.26f,.32f}},
        {.83f,{-.27f,1.163f,.32f},true},{1.03f,{-.27f,1.163f,.32f},true},
        {1.52f,{-.14f,1.383f,.32f},true},{1.88f,{-.14f,1.383f,.32f},true},
        {2.28f,{.016f,1.345f,.32f}},{2.65f,{-.025f,1.37f,.32f}},
        {3.30f,{.08f,1.21f,.33f}},{3.65f,{.11f,.95f,.32f}},{3.92f,{.11f,.95f,.32f}},
        {4.40f,{.08f,1.21f,.33f}},{5.20f,{-.10f,1.28f,.33f}}
    };
    for (size_t i=1;i<std::size(keys);i++) {
        if (t>=keys[i].time) continue;
        auto a=keys[i-1],b=keys[i];
        const float u=(t-a.time)/(b.time-a.time);
        return {t,glm::mix(a.target,b.target,u*u*(3-2*u)),a.grip};
    }
    return keys[std::size(keys)-1];
}

struct Playback {
    std::string mode;
    PhysicsConfig cfg;
    uint32_t steps=42;
    bool longTrace=false;
    explicit Playback(std::string name,bool profile,bool warm):mode(std::move(name)) {
        cfg.enableProfiling=profile;
        cfg.prewarm=warm;
        cfg.enablePad=cfg.enableFluid=mode!="base";
        if (mode=="full" || mode=="base") {
            steps=480;
            longTrace=true;
        } else if (mode=="ball") {
            cfg.propStart={cfg.padCenter.x-.147f,1.19f,cfg.padCenter.y};
        } else if (mode=="rim") {
            cfg.handStart={cfg.padCenter.x-.124f,1.155f,cfg.padCenter.y};
        } else if (mode=="pad") {
            cfg.handStart={cfg.padCenter.x,1.155f,cfg.padCenter.y};
        } else if (mode=="water") {
            cfg.handStart={cfg.fluidCenter.x,1.225f,cfg.fluidCenter.y};
        } else check(mode=="quiet","unknown replay mode");
    }
    Key target(uint32_t tick) const {
        float t=tick/120.f;
        if (longTrace) return recorded(t);
        auto p=cfg.handStart;
        if (mode=="rim" || mode=="pad" || mode=="water") p.y-=std::min(tick*.005f,.16f);
        return {t,p,false};
    }
    void simulate(Physics& p,const PhysicsDevice& device,uint32_t run,bool trace,FILE* csv) const {
        auto time=Clock::now();
        p.reset(cfg);
        const auto setup=std::chrono::duration<double,std::milli>(Clock::now()-time).count();
        auto previous=p.metrics();
        std::vector<double> elapsed,submitted,waited;
        const auto startup=p.metrics();
        double peakSolve=0,peakRead=0,peakWait=0,peakGpu=0;
        uint32_t peak=0,pressure=0,impact=0,grabs=0,drops=0;
        for (uint32_t i=1;i<=steps;i++) {
            auto k=target(i);
            if (trace) {
                // Harmless marker in the official Vulkan API dump. The SDK
                // already owns a queue and never requests it during a solve.
                VkQueue marker;
                vkGetDeviceQueue(device.device,device.family,0,&marker);
            }
            auto s=p.step({k.target,k.grip,i%cfg.frameSlots});
            auto m=p.metrics();
            auto wait=(m.sdkWaitNanoseconds-previous.sdkWaitNanoseconds)*1.e-6;
            auto gpu=(m.sdkGpuNanoseconds-previous.sdkGpuNanoseconds)*1.e-6;
            if (!peak || m.lastStepMs>elapsed[peak-1]) {
                peak=i; peakSolve=m.lastSolveMs; peakRead=m.lastReadMs; peakWait=wait; peakGpu=gpu;
            }
            elapsed.push_back(m.lastStepMs);
            submitted.push_back(m.lastPublishSubmitMs); waited.push_back(m.lastPublishWaitMs);
            if (!impact && s.prop.position.x+cfg.propRadius>cfg.padCenter.x-.128f &&
                s.prop.position.y<cfg.tableTop+.065f+cfg.propRadius) impact=i;
            if (!pressure && s.contacts.handImpulse.y>.001f) pressure=i;
            grabs+=s.justGrabbed;
            drops+=s.justReleased;
            if (csv) std::fprintf(csv,"%s,%u,%u,%.5f,%.5f,%.5f,%.5f,%.5f,%llu,%u,%u,%u,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f\n",
                mode.c_str(),run,i,m.lastStepMs,m.lastSolveMs,m.lastReadMs,wait,gpu,
                m.sdkSubmissions-previous.sdkSubmissions,s.contacts.pairCount,unsigned(s.grabbed),
                unsigned(s.contacts.valid),s.hand.position.y,s.prop.position.x,s.prop.position.y,
                s.contacts.handImpulse.x,s.contacts.handImpulse.y,m.lastPublishSubmitMs,m.lastPublishWaitMs);
            previous=m;
            check(s.contacts.valid,"unexpected invalid contact stream");
        }
        auto at=[&](size_t i){return i<=steps ? elapsed.at(i-1) : 0.;};
        std::printf("case=%s run=%u setup_ms=%.2f p50=%.3f p95=%.3f p99=%.3f max=%.3f tick=%u solve=%.3f read=%.3f wait=%.3f gpu=%.3f impact=%u pressure=%u t291=%.3f t292=%.3f t421=%.3f prewarm_steps=%u prewarm_ms=%.2f submit_p50=%.4f wait_p50=%.4f\n",
            mode.c_str(),run,setup,quantile(elapsed,.5),quantile(elapsed,.95),quantile(elapsed,.99),
            at(peak),peak,peakSolve,peakRead,peakWait,peakGpu,impact,pressure,at(291),at(292),at(421),startup.prewarmSteps,startup.prewarmMs,
            quantile(submitted,.5),quantile(waited,.5));
        check(!previous.errors && !previous.warnings,"SDK diagnostics");
        check(!longTrace || (grabs==1 && drops==1),"grasp or release missing from replay");
        check((mode!="pad" && mode!="rim") || pressure>0,"missing pressure during replay");
    }
};
} // namespace

int main(int argc,char** argv) {
    setvbuf(stdout,nullptr,_IONBF,0);
    bool profile=false,trace=false,warm=false;
    unsigned runs=2;
    std::string select="all";
    FILE* csv=nullptr;
    try {
        for (int i=1;i<argc;i++) {
            if (!std::strcmp(argv[i],"--profile")) profile=true;
            else if (!std::strcmp(argv[i],"--trace")) trace=true;
            else if (!std::strcmp(argv[i],"--prewarm")) warm=true;
            else if (!std::strcmp(argv[i],"--mode") && i+1<argc) select=argv[++i];
            else if (!std::strcmp(argv[i],"--once")) runs=1;
            else if (!std::strcmp(argv[i],"--csv") && i+1<argc) {
                check(fopen_s(&csv,argv[++i],"wb")==0,"cannot open CSV");
                std::fprintf(csv,"case,run,tick,step_ms,solve_ms,read_ms,wait_ms,gpu_ms,submits,pairs,grasp,valid,hy,px,py,ix,iy,publish_submit_ms,publish_wait_ms\n");
            } else throw std::runtime_error("unknown option");
        }
        TestDevice d;
        d.init(false);
        Physics p(d.borrowed);
        if (select=="all") {
            for (auto name:{"full","base","quiet","ball","rim","pad","water"})
                for (unsigned i=1;i<=runs;++i) Playback(name,profile,warm).simulate(p,d.borrowed,i,trace,csv);
        } else {
            for (unsigned i=1;i<=runs;++i) Playback(select,profile,warm).simulate(p,d.borrowed,i,trace,csv);
        }
        if (csv) fclose(csv);
        return 0;
    } catch(const std::exception& error) {
        std::fprintf(stderr,"FAIL: %s\n",error.what());
        if (csv) fclose(csv);
        return 1;
    }
}
