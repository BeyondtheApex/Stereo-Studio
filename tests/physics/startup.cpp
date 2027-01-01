#include "Device.hpp"
#include <glm/geometric.hpp>

namespace {
using namespace studio_test;

enum class Case { Relay,Handless,Visual };
constexpr const char* names[]={"relay","handless","visual"};

struct Options {
    bool trace{},validation{},prewarm{},once{},profile=true;
    std::string mode="checks";
    FILE* csv{};
};

PhysicsConfig fixture(Case test,bool prewarm,bool profile) {
    PhysicsConfig c;
    c.prewarm=prewarm;
    c.warmLoads=c.warmDrives=c.enableJointReports=true;
    c.enableProp=false;
    c.enableHand=test==Case::Relay;
    c.enableProfiling=profile;
    c.bodies={{.id=23,.position={-.27f,1.04f,.32f},.mass=.18f},
              {.id=24,.shape=BodyShape::Sphere,.position={.14f,1.045f,.43f},.radius=.055f,.mass=.11f},
              {.id=25,.position={.53f,1.041f,.44f},.halfExtents={.019f,.051f,.175f}}};
    return c;
}

void clean(const PhysicsMetrics& m) {
    check(!m.errors && !m.warnings && !m.rejectedCommands && !m.invalidContacts,"physics diagnostics");
}

// The isolated warmup may not generate events, expose a transient joint,
// advance application time or populate the runtime reaction cache.
void initial(Physics& p,const PhysicsConfig& cfg,uint32_t loads,uint32_t reports) {
    const auto& s=p.state();
    const auto m=p.metrics();
    clean(m);
    check(!s.tick && !m.steps && s.contacts.valid && !s.grabbed && !s.justGrabbed && !s.justReleased &&
          s.grabbedId==noBody && s.generation,"startup leaked events or tick");
    check(m.prewarmLoads==loads && m.prewarmReports==reports,"wrong startup request count");
    if (!cfg.prewarm || cfg.backend==PhysicsBackend::Cpu)
        check(!m.prewarmSteps && !m.prewarmMs && !m.prewarmRequestMs,"prewarm bypass failed");
    if (cfg.enableProfiling && cfg.backend==PhysicsBackend::VulkanDirect) {
        check(m.publish.hostWaits==1 && m.publish.hostBytes==176u+4u*(unsigned(loads!=0)+reports),
              "startup fence or read cost changed");
        check(!m.jointReports && !m.jointBatches && !m.publish.jointReports,"transient report counted as user data");
    }
    JointReaction absent[]={{JointSource::Grip},{JointSource::BodyDrive,24}};
    check(!p.readReactions(absent) && !absent[0].observed && !absent[1].observed,"startup joint escaped");
    if (!cfg.enableHand) {
        JointReaction hand;
        check(!p.readReactions(std::span(&hand,1u)) && !hand.observed,"inactive hand returned a force");
    }
}

struct Sample {
    RigidState hand,box,ball;
    uint32_t held{};
    glm::vec3 force{},torque{};
};
using Tape=std::vector<Sample>;

double delta(const RigidState& a,const RigidState& b) {
    return std::max({glm::length(a.position-b.position),
        std::min(glm::length(a.rotation-b.rotation),glm::length(a.rotation+b.rotation)),
        glm::length(a.linearVelocity-b.linearVelocity),glm::length(a.angularVelocity-b.angularVelocity)});
}

void compare(const Tape& cold,const Tape& hot) {
    check(cold.size()==hot.size() && cold.size()==305,"startup comparison size mismatch");
    double peak=0;
    for (size_t i=0;i<cold.size();++i) {
        const auto& a=cold[i];
        const auto& b=hot[i];
        check(a.held==b.held,"prewarm changed a grasp");
        peak=std::max({peak,delta(a.hand,b.hand),delta(a.box,b.box),delta(a.ball,b.ball),
                       double(glm::length(a.force-b.force)),double(glm::length(a.torque-b.torque))});
    }
    std::printf("compared=%zu startup_peak_delta=%.9g\n",hot.size(),peak);
    check(peak<1.e-4,"prewarm changed physical results");
}

void play(const PhysicsDevice& d,std::unique_ptr<Physics>& engine,const Options& o,
          Case test,unsigned run,Tape* tape=nullptr,bool rewind=false) {
    PhysicsConfig c=fixture(test,o.prewarm,o.profile);
    const auto start=Clock::now();
    if (rewind) {
        const auto generation=engine->state().generation;
        engine->rewindLoop();
        check(engine->state().generation==generation+1,"wrong prepared scene generation");
    } else if (engine) engine->reset(c);
    else engine=std::make_unique<Physics>(d,c);
    const double init=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    auto& p=*engine;
    const auto initStats=p.metrics();
    auto previous=initStats;
    initial(p,c,c.prewarm ? 2u : 0u,c.prewarm ? 1u : 0u);
    std::printf("case=%s run=%u setup=%.4f warmSteps=%u warmMs=%.4f requestMs=%.4f loads=%u reports=%u\n",
        names[unsigned(test)],run,init,initStats.prewarmSteps,initStats.prewarmMs,initStats.prewarmRequestMs,
        initStats.prewarmLoads,initStats.prewarmReports);
    auto capture=[&](const PhysicsState& s,const JointReaction& r) {
        if (!tape) return;
        tape->push_back({s.hand,p.bodyState(23).value(),p.bodyState(24).value(),s.grabbedId,r.force,r.torque});
    };
    capture(p.state(),{});
    unsigned grabs=0,releases=0;
    std::vector<double> times;
    for (uint32_t i=1;i<=304;i++) {
        PhysicsInput in;
        in.frameSlot=i%c.frameSlots;
        in.target={-.27f,1.134f,.32f};
        in.grip=c.enableHand && i>=64 && i<=280;
        if (test==Case::Visual) in.output=PhysicsOutput::DeviceOnly;
        BodyLoad load{24,{.84f,0,0},{0,0,-.013f}};
        if (i>=267 && i<279) in.loads=std::span(&load,1u);
        BodyDrive drive{24,{.13f,1.07f,.43f}};
        drive.maxTorque=.05f;
        if (i>=282) in.drives=std::span(&drive,1u);
        JointReaction reaction;
        if (!c.enableHand) reaction={JointSource::BodyDrive,24};
        if (i>=299) in.reactions=std::span(&reaction,1u);
        if (o.trace) {
            // Same harmless API-dump marker consumed by trace.ps1 as in replay.cpp.
            VkQueue marker;
            vkGetDeviceQueue(d.device,d.family,0,&marker);
        }
        const auto s=p.step(in);
        const auto m=p.metrics();
        const auto& q=m.publish;
        check(s.tick==i && s.output==in.output,"step missing or output mode changed");
        check(reaction.observed==(i>=299),"missing or unexpected D6 report");
        if (reaction.observed) check(reaction.generation==s.generation && reaction.tick==i,"stale D6 report");
        if (s.justGrabbed) ++grabs;
        if (s.justReleased) ++releases;
        if (o.profile) {
            if (in.loads.empty()) check(!q.loadRequestMs,"absent loads have an input cost");
            check(q.jointReports==(i>=299 ? 1u : 0u),"wrong steady-state report count");
        }
        check(q.sdkWaits==m.sdkSubmissions-previous.sdkSubmissions &&
              q.sdkTimedSubmissions==m.timedSdkSubmissions-previous.timedSdkSubmissions &&
              q.sdkTimedSubmissions<=q.sdkWaits &&
              q.sdkGpuMs==double(m.sdkGpuNanoseconds-previous.sdkGpuNanoseconds)*1e-6 &&
              q.sdkWaitMs==double(m.sdkWaitNanoseconds-previous.sdkWaitNanoseconds)*1e-6,
              "SDK timing deltas mismatch");
        previous=m;
        capture(s,reaction);
        times.push_back(m.lastStepMs);
        if (i==1 || i==64 || i==267 || i==282 || i==299)
            std::printf("tick=%u step=%.5f load=%.5f simulate=%.5f read=%.5f joint=%.5f\n",i,
               m.lastStepMs,q.loadRequestMs,q.simulateMs,m.lastReadMs,q.jointRequestMs);
        if (o.csv) std::fprintf(o.csv,"%s,%u,%d,%d,%u,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%llu,%u,%d,%u,%zu,%u,%u,%.7f,%.7f\n",
            names[unsigned(test)],run,o.prewarm,o.profile,i,init,m.lastStepMs,m.lastSolveMs,q.loadRequestMs,
            q.simulateMs,q.fetchMs,m.lastReadMs,q.jointRequestMs,q.hostBytes,q.hostWaits,s.grabbed,q.jointReports,in.loads.size(),
            q.sdkWaits,q.sdkTimedSubmissions,q.sdkGpuMs,q.sdkWaitMs);
    }
    {
        std::lock_guard lock(*d.queueMutex);
        vk(vkDeviceWaitIdle(d.device),"drain final visual result");
    }
    clean(p.metrics());
    check(grabs==unsigned(c.enableHand) && releases==grabs,"startup altered interaction");
    std::printf("p50=%.5f p95=%.5f peak=%.5f\n",quantile(times,.5),quantile(times,.95),quantile(times,1.));
}

void checks(const PhysicsDevice& d,Options o) {
    std::unique_ptr<Physics> engine;
    for (Case scene:{Case::Relay,Case::Handless}) {
        Tape cold,warm;
        o.prewarm=false;
        play(d,engine,o,scene,1,&cold);
        o.prewarm=true;
        play(d,engine,o,scene,2,&warm);
        compare(cold,warm);
        const auto epoch=engine->state().generation;
        engine->prepareLoop();
        engine->prepareLoop();
        check(engine->state().generation==epoch&&engine->state().tick==304,"staging mutated the running world");
        for(unsigned i=0;i<2;++i) {
            Tape repeated;
            play(d,engine,o,scene,3+i,&repeated,true);
            compare(warm,repeated);
        }
        engine->finishLoop();
        engine->finishLoop();
    }
    auto& p=*engine;
    auto c=fixture(Case::Handless,true,true);
    c.warmLoads=c.warmDrives=false;
    p.reset(c); initial(p,c,0,0);
    c.enableProp=true;
    c.warmLoads=c.warmDrives=true;
    c.enableJointReports=false;
    c.propStart.y=1.8f;
    c.bodies.clear();
    p.reset(c); initial(p,c,1,0);
    const auto hot=p.state();
    check(!p.publish(2).tick && !p.publish(2).tick,"zero-step publication advanced world");
    BodyLoad force{propBody,{2,0,0},{0,.001f,0}};
    PhysicsInput first;
    first.loads=std::span(&force,1u);
    const auto moved=p.step(first);
    check(moved.prop.linearVelocity.x>.05f,"startup lost first real force");
    c.prewarm=false;
    p.reset(c); initial(p,c,0,0);
    check(delta(hot.prop,p.state().prop)<1.e-6 && delta(moved.prop,p.step(first).prop)<1.e-6,
          "startup changed initial free fall or first loaded tick");

    c.prewarm=true;
    c.enableProp=false;
    c.enableJointReports=true;
    c.bodies={{.id=99,.position={.3f,1.04f,.2f}}}; // static only, no legal load targets
    p.reset(c); initial(p,c,0,0);
    c=fixture(Case::Handless,true,true);
    c.enablePad=c.enableFluid=true;
    p.reset(c); initial(p,c,2,1);
    check(p.state().dynamics.fluid.buffer && p.state().dynamics.pad.buffer,"missing warmed dynamics");
    auto old=p.state();
    check(!p.storage(true),"unexpected standby storage before staging");
    p.prepareLoop();
    for(bool standby:{false,true}){
        auto bytes=p.storage(standby);
        check(bytes&&bytes->sdkDevice&&bytes->publishMapped,"scene storage missing");
        check(bytes->snapshotDevice>=c.frameSlots*(old.dynamics.pad.range+old.dynamics.fluid.range),
              "deformation slots missing in scene storage");
    }
    p.rewindLoop();
    check(!p.storage(true),"worker storage should not be queried");
    initial(p,c,2,1);
    check(p.state().dynamics.fluid.buffer!=old.dynamics.fluid.buffer &&
          p.state().dynamics.pad.buffer!=old.dynamics.pad.buffer,"stale deformation slots");
    check(p.state().generation==old.generation+1,"prepared generation alias");
    // A configuration change while the retired world is being rebuilt
    // joins it first and invalidates the waiting recipe.

    // A director can scrub to the start again while the old FEM/PBD
    // world is still being recreated. Never skip an epoch or expose old slots.
    for(unsigned i=0;i<4;++i){
        const auto prior=p.state().generation;
        check(p.publish(i%c.frameSlots).tick==0,"scrub changed the start time");
        p.rewindLoop();
        check(p.state().generation==prior+1,"rapid rewind skipped a generation");
        initial(p,c,2,1);
    }
    c.enableHand=true;
    p.reset(c); initial(p,c,2,1);
    bool rejected=false;
    try {p.rewindLoop();}catch(const std::runtime_error&){rejected=true;}
    check(rejected,"prepared world escaped a config change");
    c=fixture(Case::Relay,true,true);
    c.backend=PhysicsBackend::Cpu;
    p.reset(c); initial(p,c,0,0);
    const auto bytes=p.storage();
    check(bytes&&!bytes->snapshotDevice&&!bytes->publishDevice&&!bytes->sdkDevice,"stale device allocations");
    check(!p.metrics().prewarmRequestMs && p.step({c.handStart}).tick==1,"CPU prewarm bypass failed");
    p.prepareLoop();p.rewindLoop();
    initial(p,c,0,0);
    // Leave the final retired job in flight to exercise teardown ordering.
    clean(p.metrics());
}
} // namespace

int main(int argc,char** argv) try {
    using namespace studio_test;
    setvbuf(stdout,nullptr,_IONBF,0);
    Options o;
    for (int i=1;i<argc;i++) {
        if (!std::strcmp(argv[i],"--validation")) o.validation=true;
        else if (!std::strcmp(argv[i],"--trace")) o.trace=true;
        else if (!std::strcmp(argv[i],"--prewarm")) o.prewarm=true;
        else if (!std::strcmp(argv[i],"--once")) o.once=true;
        else if (!std::strcmp(argv[i],"--no-profile")) o.profile=false;
        else if (!std::strcmp(argv[i],"--mode") && i+1<argc) o.mode=argv[++i];
        else if (!std::strcmp(argv[i],"--csv") && i+1<argc) {
            check(!o.csv && fopen_s(&o.csv,argv[++i],"wb")==0,"cannot open startup CSV");
            std::fputs("case,run,warm,profile,tick,setup_ms,step_ms,solve_ms,load_ms,simulate_ms,fetch_ms,read_ms,joint_ms,host_B,host_waits,grip,reports,loads,sdk_waits,sdk_timed_submissions,sdk_gpu_ms,sdk_wait_ms\n",o.csv);
        } else throw std::runtime_error("invalid startup option");
    }
    {
        TestDevice d; d.init(o.validation);
        if (o.mode=="checks") checks(d.borrowed,o);
        else {
            const auto mode=std::find(std::begin(names),std::end(names),o.mode);
            check(mode!=std::end(names),"expected checks, relay, handless or visual");
            std::unique_ptr<Physics> p;
            for (unsigned run=1;run<=(o.once?1u:2u);run++)
                play(d.borrowed,p,o,Case(mode-std::begin(names)),run);
        }
    }
    if (o.csv) std::fclose(o.csv);
    check(!validationErrors && !validationWarnings,"Vulkan diagnostics");
    std::puts("PASS startup");
    return 0;
} catch(const std::exception& e) {
    std::fprintf(stderr,"FAIL %s\n",e.what());
    return 1;
}
