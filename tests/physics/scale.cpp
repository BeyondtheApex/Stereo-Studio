#include "Device.hpp"
#include "ScaleBodies.hpp"
#include <array>
#include <cstdlib>

namespace {
using namespace studio_test;
double elapsed(Clock::time_point start) {
    return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
}

void measure(Physics& p,PhysicsConfig cfg,unsigned count,unsigned samples,bool forces,FILE* csv) {
    addScaleBodies(cfg,count);
    auto reset=Clock::now();
    p.reset(cfg);
    const auto init=elapsed(reset);
    const auto startup=p.metrics();
    std::vector<double> solve,read,submit,wait,total,unchanged,reused;
    const auto mode=cfg.enableFluid ? (cfg.enablePad ? "both":"fluid") : cfg.enablePad ? "pad":"plain";
    uint32_t peakBytes=0;
    for (uint32_t i=0;i<samples+32;i++) {
        const auto slot=i%cfg.frameSlots;
        const BodyLoad load{count ? i%count+1 : propBody,{.06f,0,0},{0,0,.001f}};
        const auto batch=forces ? std::span(&load,1u) : std::span<const BodyLoad>{};
        const auto s=p.step({cfg.handStart,false,slot,UINT32_MAX,0,batch});
        const auto m=p.metrics();
        check(s.contacts.valid && s.gpu.bodyCount==count,"bad publication");
        peakBytes=std::max(peakBytes,s.contacts.requiredBytes);
        auto begin=Clock::now();
        const auto fresh=p.publish((slot+1)%cfg.frameSlots);
        const auto first=elapsed(begin);
        begin=Clock::now();
        const auto repeated=p.publish(slot);
        const auto second=elapsed(begin);
        check(s.tick==fresh.tick && s.tick==repeated.tick,"zero-step publish advanced simulation");
        if (i<32) continue;
        solve.push_back(m.lastSolveMs); read.push_back(m.lastReadMs);
        submit.push_back(m.lastPublishSubmitMs); wait.push_back(m.lastPublishWaitMs);
        total.push_back(m.lastStepMs); unchanged.push_back(first); reused.push_back(second);
        if (csv) std::fprintf(csv,"%s,%u,%u,%u,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%u,%u\n",mode,count,
            unsigned(forces),i,m.lastStepMs,m.lastSolveMs,m.lastReadMs,m.lastPublishSubmitMs,
            m.lastPublishWaitMs,first,second,s.contacts.pairCount,s.contacts.requiredBytes);
    }
    auto m=p.metrics();
    std::printf("%s n=%u loads=%u setup=%.2f warm=%.2f solve=%.4f read=%.4f submit=%.4f wait=%.4f p50=%.4f p95=%.4f p99=%.4f publish=%.4f repeat=%.4f bytes=%u sdk=%llu gpu_us=%llu wait_us=%llu\n",
        mode,count,unsigned(forces),init,startup.prewarmMs,quantile(solve,.5),quantile(read,.5),
        quantile(submit,.5),quantile(wait,.5),quantile(total,.5),quantile(total,.95),quantile(total,.99),
        quantile(unchanged,.5),quantile(reused,.5),peakBytes,m.sdkSubmissions,m.sdkGpuNanoseconds/1000,m.sdkWaitNanoseconds/1000);
    check(!m.errors && !m.warnings,"SDK diagnostics during measurement");
}
} // namespace

int main(int argc,char** argv) {
    setvbuf(stdout,nullptr,_IONBF,0);
    bool validation=false,forces=false;
    unsigned count=UINT32_MAX,samples=96;
    PhysicsConfig cfg;
    FILE* csv=nullptr;
    try {
        for (int i=1;i<argc;i++) {
            if (!std::strcmp(argv[i],"--validation")) validation=true;
            else if (!std::strcmp(argv[i],"--profile")) cfg.enableProfiling=true;
            else if (!std::strcmp(argv[i],"--prewarm")) cfg.prewarm=true;
            else if (!std::strcmp(argv[i],"--pad")) cfg.enablePad=true;
            else if (!std::strcmp(argv[i],"--fluid")) cfg.enableFluid=true;
            else if (!std::strcmp(argv[i],"--loads")) forces=true;
            else if (!std::strcmp(argv[i],"--count") && i+1<argc) count=std::stoul(argv[++i]);
            else if (!std::strcmp(argv[i],"--samples") && i+1<argc) samples=std::stoul(argv[++i]);
            else if (!std::strcmp(argv[i],"--csv") && i+1<argc) {
                check(fopen_s(&csv,argv[++i],"wb")==0,"cannot open CSV");
                std::fprintf(csv,"mode,count,loads,tick,total_ms,solve_ms,read_ms,submit_ms,wait_ms,publish_ms,repeat_ms,pairs,bytes\n");
            } else throw std::runtime_error("unknown option");
        }
        check(samples>0 && (count==UINT32_MAX || count<=1024),"invalid sweep size");
        {
            TestDevice d;
            d.init(validation);
            Physics p(d.borrowed);
            if (count==UINT32_MAX) for (unsigned n:{0u,8u,64u,256u}) measure(p,cfg,n,samples,forces,csv);
            else measure(p,cfg,count,samples,forces,csv);
        }
        check(!validationErrors && !validationWarnings,"validation errors or warnings");
        if (csv) fclose(csv);
        return 0;
    } catch(const std::exception& error) {
        std::fprintf(stderr,"FAIL: %s\n",error.what());
        if (csv) fclose(csv);
        return 1;
    }
}
