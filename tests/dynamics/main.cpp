#include "../physics/Download.hpp"
#include <array>
#include <glm/geometric.hpp>

namespace {
using namespace studio_test;

struct Observation {
    float middle{},lowest{},highest{},liquidLow{},liquidHigh{},liquidMean{},radial{};
    float pinnedError{};
    uint32_t inside{};
};

Observation observe(const DynamicsState& s,const std::vector<P4>& raw) {
    Observation result{};
    unsigned padCount=s.padColumns*s.padRows;
    check(s.pad.range==padCount*sizeof(P4) && s.fluid.range==s.fluidCount*sizeof(P4),"wrong descriptor range");
    check(raw.size()==padCount+s.fluidCount,"short snapshot");
    for(unsigned i=0;i<raw.size();i++) {
        auto p=raw[i];
        check(std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z)&&std::isfinite(p.w),"non-finite geometry");
        if(i<padCount) {
            if(i==padCount/2) result.middle=p.y;
            result.lowest=i==0?p.y:std::min(result.lowest,p.y);
            result.highest=i==0?p.y:std::max(result.highest,p.y);
            const auto col=i%s.padColumns,row=i/s.padColumns;
            if (col==0 || col+1==s.padColumns || row==0 || row+1==s.padRows) {
                result.pinnedError=std::max({result.pinnedError,std::abs(p.y-1.055f),
                    std::abs(p.x-(.09f+col*.02f)),std::abs(p.z-(.26f+row*.02f))});
                check(p.w==0.f,"pinned FEM contour became mobile");
            } else check(p.w>0.f,"interior FEM particle became fixed");
        } else {
            result.liquidLow=i==padCount ? p.y : std::min(result.liquidLow,p.y);
            result.liquidHigh=i==padCount ? p.y : std::max(result.liquidHigh,p.y);
            result.liquidMean+=p.y;
            float radial=std::hypot(p.x-.469f,p.z-.485f);
            if (radial<.079f && p.y>=1.010f && p.y<1.155f) result.inside++;
            result.radial=std::max(result.radial,radial);
            check(p.w>0.f,"invalid fluid inverse mass");
        }
    }
    if (s.fluidCount) result.liquidMean/=s.fluidCount;
    return result;
}

void warmIsolation(Physics& p,Download& copy,PhysicsConfig cfg) {
    cfg.enablePad=cfg.enableFluid=true;
    cfg.enableProp=false;
    cfg.bodies={{72,BodyShape::Box,{-.38f,1.06f,.54f},{0,0,0,1},{.06f,.045f,.038f},.03f,.15f}};
    p.reset(cfg);
    const auto original=p.state();
    auto a=copy.get(original.dynamics);
    auto initial=p.bodyState(72).value();
    cfg.prewarm=true;
    p.reset(cfg);
    const auto primed=p.state();
    const auto m=p.metrics();
    check(m.prewarmSteps>0 && m.prewarmMs>0 && !m.steps && !primed.tick &&
          primed.generation==original.generation+1 && !primed.grabbed &&
          !primed.contacts.handTable && !primed.justReleased,"warmup state leaked to the authored scene");
    auto b=copy.get(primed.dynamics);
    check(a.size()==b.size(),"prewarm changed surface topology");
    float peak=0.f;
    for (size_t i=0;i<a.size();i++)
        peak=std::max({peak,std::abs(a[i].x-b[i].x),std::abs(a[i].y-b[i].y),std::abs(a[i].z-b[i].z)});
    check(peak<1.e-4f && glm::length(primed.hand.position-original.hand.position)<1.e-5f &&
          glm::length(p.bodyState(72)->position-initial.position)<1.e-5f,"simulation inherited transient contact motion");
    std::printf("prewarm steps=%u ms=%.3f max_position_delta=%.8f\n",m.prewarmSteps,m.prewarmMs,peak);
    // Two distinct mirrors pending on one queue. Reset must retire their
    // writers even if neither display view was consumed by a renderer.
    p.publish(1);
    p.publish(2);
    p.reset(cfg);
    check(!p.metrics().prewarmSteps && !p.metrics().prewarmMs && !p.state().tick,
          "repeated scene reload performed the same prewarm twice");
    check(!p.metrics().errors && !p.metrics().warnings,"SDK diagnostics during prewarm");
}

void exercise(Physics& physics,Download& copy,PhysicsConfig cfg,FILE* csv,bool verbose) {
    const char* mode=cfg.enableFluid ? (cfg.enablePad?"both":"fluid") : "pad";
    auto t0=Clock::now();
    physics.reset(cfg);
    double reset=std::chrono::duration<double,std::milli>(Clock::now()-t0).count();
    const auto seed=physics.state();
    auto initial=copy.get(seed.dynamics);
    auto sv=observe(seed.dynamics,initial);
    std::printf("mode=%s reset_ms=%.3f pad=%ux%u particles=%u initial_y=%.5f fluid_y=%.5f\n",
        mode,reset,seed.dynamics.padColumns,seed.dynamics.padRows,seed.dynamics.fluidCount,
        sv.middle,sv.liquidMean);
    check(bool(seed.dynamics.pad.buffer)==cfg.enablePad && bool(seed.dynamics.fluid.buffer)==cfg.enableFluid,
          "actor flags disagree with published views");
    check(sv.pinnedError<1.e-5f,"fixed pad contour moved");
    glm::vec3 previous=cfg.handStart;
    std::vector<double> times,solve,read;
    float pressureDrop{},rebound{},maximumSpread{},minInCup=1.f,initialFluidLevel{},fluidExcursion{};
    float freeHeight{},deflected=1.e5f,endHeight{},peakPinError{},lowestMembrane=100.f;
    float supportReaction=0.f,holdLow=100.f,holdHigh=-100.f;
    uint32_t phase=0;
    auto move=[&](glm::vec3 target,unsigned steps) {
        ++phase;
        for (unsigned i=1;i<=steps;i++) {
            float u=float(i)/float(steps);
            u=u*u*(3.f-2.f*u);
            const uint32_t slot=(physics.state().tick+1)%cfg.frameSlots;
            auto pos=previous+(target-previous)*u;
            const auto sample=physics.step({pos,false,slot});
            check(sample.contacts.valid,"unexpected Direct snapshot failure");
            if (cfg.enablePad && phase==3 && !sample.contacts.handTable)
                supportReaction=std::max(supportReaction,sample.contacts.handImpulse.y);
            const auto m=physics.metrics();
            if (sample.tick>=65) {
                times.push_back(m.lastStepMs);
                solve.push_back(m.lastSolveMs);
                read.push_back(m.lastReadMs);
            }
            if (sample.tick==2) {
                const auto earlier=copy.get(seed.dynamics);
                check(earlier.size()==initial.size() && !std::memcmp(earlier.data(),initial.data(),initial.size()*sizeof(P4)),
                      "previous reader slot overwritten");
            }
            // Sample the final press at the physics rate. A 4-tick stride
            // would hide a 2-tick oscillation under a stationary load.
            const bool hold=cfg.enablePad && phase==3 && i>steps-20;
            if (!hold && (i%4)!=0 && i!=steps) continue;
            auto snapshot=copy.get(sample.dynamics);
            auto v=observe(sample.dynamics,snapshot);
            if (i==steps) {
                auto same=physics.publish((slot+1)%cfg.frameSlots);
                auto second=copy.get(same.dynamics);
                check(second.size()==snapshot.size() && same.tick==sample.tick &&
                      !std::memcmp(second.data(),snapshot.data(),snapshot.size()*sizeof(P4)),
                      "zero-step publish changed the world");
            }
            peakPinError=std::max(peakPinError,v.pinnedError);
            if (cfg.enablePad) {
                if (phase==1 && i==steps) freeHeight=v.middle;
                if (phase==2 || phase==3) deflected=std::min(deflected,v.middle);
                if (phase==5 && i==steps) endHeight=v.middle;
                if (hold) {
                    holdLow=std::min(holdLow,v.middle);
                    holdHigh=std::max(holdHigh,v.middle);
                }
                lowestMembrane=std::min(lowestMembrane,v.lowest);
            }
            if (cfg.enableFluid) {
                minInCup=std::min(minInCup,float(v.inside)/sample.dynamics.fluidCount);
                if (phase==6 && i==steps) initialFluidLevel=v.liquidMean;
                if (phase==7 || phase==8) {
                    maximumSpread=std::max(maximumSpread,v.liquidHigh-v.liquidLow);
                    fluidExcursion=std::max(fluidExcursion,std::abs(v.liquidMean-initialFluidLevel));
                }
            }
            if (verbose && ((i%12)==0 || i==steps)) {
                std::printf("%03llu stage=%u hand_y=%.5f pad_y=%.5f [%.5f,%.5f] pin=%.6f fluid_y=%.5f [%.5f,%.5f] n=%u r=%.4f ms=%.3f\n",
                    sample.tick,phase,sample.hand.position.y,v.middle,v.lowest,v.highest,v.pinnedError,
                    v.liquidMean,v.liquidLow,v.liquidHigh,v.inside,v.radial,m.lastStepMs);
            }
            if (csv) std::fprintf(csv,"%s,%llu,%u,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%u,%.7f,%.7f,%.7f\n",
                mode,sample.tick,phase,pos.y,sample.hand.position.x,sample.hand.position.y,sample.hand.position.z,
                v.middle,v.lowest,v.highest,v.pinnedError,v.liquidMean,v.liquidLow,v.liquidHigh,
                v.inside,v.radial,m.lastSolveMs,m.lastReadMs);
        }
        previous=target;
    };
    const glm::vec3 high(.21f,1.21f,.36f);
    const glm::vec3 low(.21f,1.022f,.36f);
    move(high,72); // establish free height
    move(low,46);
    move(low,36);
    move(high,38);
    move(high,72);
    if (cfg.enableFluid) {
        move({.469f,1.225f,.485f},44);
        move({.469f,1.065f,.485f},44);
        move({.480f,1.062f,.485f},30);
        move({.469f,1.245f,.485f},44);
        move({.469f,1.245f,.485f},82);
    }
    auto m=physics.metrics();
    std::printf("timing=%s steps=%llu samples=%zu p50=%.4f p95=%.4f p99=%.4f solve_p50=%.4f read_p50=%.4f sdk_submits=%llu timed=%llu sdk_gpu_us=%llu sdk_wait_us=%llu errors=%llu warnings=%llu\n",
        mode,m.steps,times.size(),quantile(times,.5),quantile(times,.95),quantile(times,.99),
        quantile(solve,.5),quantile(read,.5),m.sdkSubmissions,m.timedSdkSubmissions,
        m.sdkGpuNanoseconds/1000,m.sdkWaitNanoseconds/1000,m.errors,m.warnings);
    if (cfg.enablePad) {
        pressureDrop=freeHeight-deflected;
        rebound=endHeight-deflected;
        std::printf("membrane free=%.5f pressed=%.5f end=%.5f down=%.5f rebound=%.5f pin_error=%.7f min_y=%.5f reaction=%.5f hold_jitter=%.6f\n",
            freeHeight,deflected,endHeight,pressureDrop,rebound,peakPinError,lowestMembrane,supportReaction,holdHigh-holdLow);
#ifdef STUDIO_NATIVE_FEM_CONTACTS
        check(holdHigh>=holdLow && holdHigh-holdLow<.001f,"unstable resting pressure");
#endif
        check(pressureDrop>.010f && rebound>.008f,"membrane did not deform and recover");
        check(std::abs(endHeight-freeHeight)<.010f && peakPinError<1.e-5f,"unbounded pad deformation");
        check(lowestMembrane>=.998f && supportReaction>.02f,"membrane passed the backing or offered no reaction");
    }
    if (cfg.enableFluid) {
        std::printf("PBD min_inside=%.4f free_mean=%.5f excursion=%.5f max_spread=%.5f\n",
            minInCup,initialFluidLevel,fluidExcursion,maximumSpread);
        check(minInCup>.96f,"particle containment failed");
        check(fluidExcursion>.001f,"hand did not displace fluid");
    }
    check(!m.errors && !m.warnings,"unexpected SDK diagnostics");
    std::printf("PASS %s dynamics validation\n",mode);
}
} // namespace

int main(int argc,char** argv) {
    setvbuf(stdout,nullptr,_IONBF,0);
    bool verbose=false,validation=false,profile=false;
    std::string mode="all";
    FILE* csv=nullptr;
    try {
        for(int i=1;i<argc;i++) {
            if (!std::strcmp(argv[i],"--validation")) validation=true;
            else if (!std::strcmp(argv[i],"--profile")) profile=true;
            else if (!std::strcmp(argv[i],"--verbose")) verbose=true;
            else if (!std::strcmp(argv[i],"--mode") && i+1<argc) mode=argv[++i];
            else if (!std::strcmp(argv[i],"--csv") && i+1<argc) {
                check(fopen_s(&csv,argv[++i],"wb")==0,"cannot open CSV");
                std::fprintf(csv,"case,tick,stage,ty,hx,hy,hz,center,min_y,max_y,pinned_error,fluid_mean,fluid_min,fluid_max,inside,max_radial,solve_ms,read_ms\n");
            } else throw std::runtime_error("unknown option");
        }
        check(mode=="all" || mode=="pad" || mode=="fluid" || mode=="both","choose pad, fluid, both or all");
        {
            TestDevice device;
            device.init(validation);
            PhysicsConfig cfg;
            cfg.enableProfiling=profile;
            Physics physics(device.borrowed,cfg);
            Download copy(device.borrowed);
            copy.init();
            for(const char* example:{"pad","fluid","both"}) {
                if(mode!="all" && mode!=example) continue;
                cfg.enablePad=std::strcmp(example,"fluid")!=0;
                cfg.enableFluid=std::strcmp(example,"pad")!=0;
                exercise(physics,copy,cfg,csv,verbose);
            }
            if (mode=="all") warmIsolation(physics,copy,cfg);
            cfg.enablePad=cfg.enableFluid=false;
            physics.reset(cfg);
            check(!physics.state().dynamics.pad.buffer && !physics.state().dynamics.fluid.buffer,
                  "disabled actor retained a stale snapshot");
            cfg.backend=PhysicsBackend::Cpu;
            cfg.enableFluid=true;
            bool rejected=false;
            try {physics.reset(cfg);} catch(const std::exception&) {rejected=true;}
            check(rejected,"CPU unsupported fluid request was not rejected");
        }
        std::printf("validation_errors=%u validation_warnings=%u\n",validationErrors.load(),validationWarnings.load());
        check(!validationErrors && !validationWarnings,"unexpected Vulkan diagnostics");
        if (csv) fclose(csv);
        return 0;
    } catch(const std::exception& e) {
        std::fprintf(stderr,"FAIL: %s\n",e.what());
        if (csv) fclose(csv);
        return 1;
    }
}
