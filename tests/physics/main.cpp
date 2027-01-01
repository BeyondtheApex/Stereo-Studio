#include "Device.hpp"

namespace {
using namespace studio_test;
struct Scenario {
    const char* label;
    PhysicsConfig config;
    Physics& physics;
    std::vector<double> solve,read,total;
    FILE* csv{};
    unsigned enters=0,leaves=0,grabs=0,drops=0,cancels=0;
    float minY=1.e6f, maxY=-1.e6f;
    PhysicsState state{};
    bool verbose=false;
    PhysicsState step(glm::vec3 target,bool grip=false,uint32_t capacity=UINT32_MAX) {
        uint32_t slot=(physics.state().tick+1)%config.frameSlots;
        auto s=physics.step({target,grip,slot,capacity});
        const auto& r=s.contacts;
        check(s.gpu.buffer && s.gpu.slot==slot && s.gpu.bytes==112,"missing GPU pose");
        check(s.gpu.deviceSolved==(config.backend==PhysicsBackend::VulkanDirect),"pose residency mismatch");
        enters+=r.entered; leaves+=r.exited; grabs+=s.justGrabbed; drops+=s.justReleased; cancels+=r.cancelled;
        auto m=physics.metrics();
        if (s.tick>=65) {
            solve.push_back(m.lastSolveMs); read.push_back(m.lastReadMs); total.push_back(m.lastStepMs);
        }
        if (verbose && (s.tick%12==0||r.entered||r.exited||s.justGrabbed||s.justReleased||!r.valid)) {
            std::printf(" %03llu h=(%.4f %.4f %.4f) p=(%.4f %.4f %.4f) status=%u pairs=%u bytes=%u decoded=%u ht=%u hp=%u pt=%u imp=%.5f grabbed=%u ms=%.3f\n",
                s.tick,s.hand.position.x,s.hand.position.y,s.hand.position.z,
                s.prop.position.x,s.prop.position.y,s.prop.position.z,
                r.status,r.pairCount,r.requiredBytes,r.decodedPairs,r.handTable,r.handProp,r.propTable,
                r.handTableImpulse,s.grabbed,m.lastStepMs);
        }
        if (csv) std::fprintf(csv,"%s,%llu,%llu,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%.7f,%.7f,%.7f\n",
            label,s.generation,s.tick,target.x,target.y,target.z,s.hand.position.x,s.hand.position.y,s.hand.position.z,
            s.prop.position.x,s.prop.position.y,s.prop.position.z,s.prop.linearVelocity.x,s.prop.linearVelocity.y,s.prop.linearVelocity.z,
            grip,s.grabbed,r.valid,r.status,r.pairCount,r.requiredBytes,r.decodedPairs,r.handTable,r.propTable,r.handProp,
            r.entered,r.exited,r.cancelled,r.handTableImpulse,m.lastSolveMs,m.lastReadMs);
        state=s;
        return s;
    }
    void move(glm::vec3 end,unsigned frames,bool grip=false) {
        const auto start=physics.state().hand.position;
        for (unsigned i=1;i<=frames;i++) {
            float t=static_cast<float>(i)/frames;
            step(start+(end-start)*(t*t*(3-2*t)),grip);
        }
    }
    void hold(glm::vec3 target,unsigned frames,bool grip=false) {
        for(unsigned i=0;i<frames;i++) step(target,grip);
    }
    void report() {
        auto m=physics.metrics();
        std::printf("backend=%s steps=%llu rejected=%llu unknown=%llu enter=%u exit=%u grab=%u drop=%u cancel=%u "
            "errors=%llu warnings=%llu\n",label,m.steps,m.rejectedCommands,m.invalidContacts,enters,leaves,grabs,drops,
            cancels,m.errors,m.warnings);
        if (!total.empty()) std::printf("timing=%s samples=%zu solve_p50_ms=%.4f read_p50_ms=%.4f total_p50_ms=%.4f total_p95_ms=%.4f total_p99_ms=%.4f sdk_submissions=%llu timed=%llu sdk_gpu_us=%llu sdk_wait_us=%llu peak_device_mib=%.2f\n",
            label,total.size(),quantile(solve,.5),quantile(read,.5),quantile(total,.5),quantile(total,.95),quantile(total,.99),
            m.sdkSubmissions,m.timedSdkSubmissions,m.sdkGpuNanoseconds/1000,m.sdkWaitNanoseconds/1000,m.sdkPeakDeviceBytes/1048576.);
    }
};

void run(PhysicsDevice d,PhysicsBackend backend,bool verbose,bool profile,FILE* csv) {
    PhysicsConfig cfg;
    cfg.backend=backend;
    cfg.enableProfiling=profile;
    auto t0=Clock::now();
    Physics physics(d,cfg);
    Scenario s{backend==PhysicsBackend::Cpu?"cpu":"vulkan-direct",cfg,physics};
    s.csv=csv;
    s.verbose=verbose;
    std::printf("initialized=%s ms=%.3f\n",s.label,
        std::chrono::duration<double,std::milli>(Clock::now()-t0).count());
    try {
        const glm::vec3 desk={.16f,.91f,.38f};
        const glm::vec3 above={.16f,1.24f,.38f};
        s.hold(cfg.handStart,25);
        check(!s.state.contacts.handTable && s.state.contacts.propTable,"initial prop/table contact invalid");
        s.move(above,44);
        s.move(desk,32);
        s.hold(desk,30);
        check(s.state.contacts.handTable && s.enters==1,"hand contact missing or repeated");
        check(std::abs(s.state.hand.position.y-cfg.tableTop-cfg.handRadius)<.004f,"blocked hand leaked through desk");
        auto bad=s.step(desk,false,0);
        check(!bad.contacts.valid && bad.contacts.pairCount>0 && bad.contacts.status!=0 &&
              bad.contacts.decodedPairs==0 && bad.contacts.handTable && !bad.contacts.exited,
              "capacity rejection must not consume contacts or emit exit");
        s.hold(desk,12);
        check(s.state.contacts.handTable && s.enters==1 && !s.leaves,"recovery caused false transitions");
        s.move(above,35);
        s.hold(above,10);
        check(s.leaves==1 && !s.state.contacts.handTable,"missing desk exit");

        const auto pick=cfg.propStart+glm::vec3(0,.108f,0);
        s.move(pick+glm::vec3(0,.108f,0),42);
        s.move(pick,30);
        s.hold(pick,12,true);
        check(s.grabs==1 && s.state.grabbed,"prop not grasped");
        const auto raised=pick+glm::vec3(.13f,.22f,0);
        s.move(raised,45,true);
        s.hold(raised,15,true);
        check(s.state.prop.position.y>cfg.propStart.y+.18f,"prop did not follow hand");
        // Add a failed contact sample while the prop is held. Pressing the
        // prop down onto the table creates the contact for the capacity test.
        const auto low=pick+glm::vec3(.13f,-.04f,0);
        s.move(low,40,true);
        s.hold(low,14,true);
        bad=s.step(low,true,0);
        check(!bad.contacts.valid && bad.grabbed && !bad.justReleased && !bad.contacts.decodedPairs,
              "held prop was dropped on a failed read");
        s.move(raised,36,true);
        for (int i=1;i<=12;i++) s.step(raised+glm::vec3(i*.006f,0,0),true);
        auto release=s.step(raised+glm::vec3(.072f,.02f,0),false);
        check(release.justReleased && !release.grabbed && release.prop.linearVelocity.x>.12f,
              "released prop lost throw velocity");
        const auto frozen=physics.publish((release.gpu.slot+1)%cfg.frameSlots);
        check(frozen.tick==release.tick && !frozen.justReleased && frozen.prop.position==release.prop.position,
              "publish must not advance simulation or duplicate release");
        s.hold(raised+glm::vec3(.072f,.08f,0),84);
        check(s.state.prop.position.y<release.prop.position.y-.12f && s.state.prop.position.x>release.prop.position.x+.04f,
              "thrown object did not travel and fall");
        check(s.enters==1 && s.leaves==1 && s.grabs==1 && s.drops==1,"event cardinality mismatch");
        s.move(desk,46);
        s.hold(desk,24);
        for(unsigned i=0;i<5;i++) s.step(desk,false,0);
        check(s.cancels==1 && s.leaves==1 && !s.state.contacts.handTable,"sustained rejection must cancel exactly once");
        const auto previous=s.state.generation;
        s.report();
        check(!physics.metrics().errors && !physics.metrics().warnings,"unexpected SDK diagnostics");
        physics.reset(cfg);
        const auto reset=physics.state();
        const auto stale=physics.step({desk,true,2,UINT32_MAX,previous});
        check(stale.generation!=previous && stale.tick==reset.tick && !stale.grabbed &&
              stale.hand.position==reset.hand.position && physics.metrics().rejectedCommands==1,"generation lost");
        const auto newState=physics.step({cfg.handStart,false,0});
        check(newState.tick==1 && newState.contacts.valid,"new generation failed to resume");
        std::printf("PASS %s overflows, transitions, blocked tracking, grip, throw, cancel, generation\n",s.label);
    } catch (...) {
        s.report();
        throw;
    }
}
} // namespace

int main(int argc,char** argv) {
    setvbuf(stdout,nullptr,_IONBF,0);
    bool validation=false,profile=false,verbose=false,cpu=true,gpu=true;
    FILE* csv=nullptr;
    try {
        for (int i=1;i<argc;i++) {
            if (!std::strcmp(argv[i],"--validation")) validation=true;
            else if (!std::strcmp(argv[i],"--profile")) profile=true;
            else if (!std::strcmp(argv[i],"--verbose")) verbose=true;
            else if (!std::strcmp(argv[i],"--cpu")) gpu=false;
            else if (!std::strcmp(argv[i],"--gpu")) cpu=false;
            else if (!std::strcmp(argv[i],"--csv") && i+1<argc) {
                check(fopen_s(&csv,argv[++i],"wb")==0,"cannot open CSV");
                std::fprintf(csv,"backend,generation,tick,tx,ty,tz,hx,hy,hz,px,py,pz,vx,vy,vz,grip,held,valid,status,pairs,bytes,decoded,ht,pt,hp,enter,exit,cancel,impulse,solve_ms,read_ms\n");
            } else throw std::runtime_error("unknown option");
        }
        check(cpu||gpu,"choose one backend, or both by default");
        {
            TestDevice device;
            device.init(validation);
            if (cpu) run(device.borrowed,PhysicsBackend::Cpu,verbose,profile,csv);
            if (gpu) run(device.borrowed,PhysicsBackend::VulkanDirect,verbose,profile,csv);
        }
        std::printf("validation_errors=%u validation_warnings=%u\n",validationErrors.load(),validationWarnings.load());
        check(!validationErrors && !validationWarnings,"validation errors or warnings");
        if (csv) fclose(csv);
        return 0;
    } catch(const std::exception& error) {
        std::fprintf(stderr,"FAIL: %s\n",error.what());
        if (csv) fclose(csv);
        return 1;
    }
}
