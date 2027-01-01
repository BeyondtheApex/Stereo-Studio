#include "Device.hpp"
#include "physics/BodySupport.hpp"
#include <glm/geometric.hpp>
#include <array>
#include <cmath>

namespace {
using namespace studio_test;
using Backend=PhysicsBackend;
using Source=JointSource;
using Output=PhysicsOutput;
constexpr uint32_t actor=23;

// Every ordered transition between no producers, load only, reaction
// only and both. A rejected contact stream still consumes the submitting
// semaphores. The next step must see neither stale reports nor a hung wait.
void producerTransitions(Physics& p) {
    PhysicsConfig cfg;
    cfg.enableJointReports=cfg.enableProfiling=true;
    p.reset(cfg);
    JointReaction hand{Source::HandDrive};
    BodyLoad load{propBody,{.02f,0,0},{0,0,.0001f}};
    constexpr unsigned modes[]={0,0,1,0,2,0,3,1,1,2,1,3,2,2,3,3,0};
    PhysicsInput in;
    in.generation=p.state().generation;
    in.target=cfg.handStart;
    uint32_t tick=0,reportCount=0;
    for (unsigned mode:modes) {
        const bool force=(mode&1u)!=0, reaction=(mode&2u)!=0;
        in.frameSlot=++tick%3;
        in.loads=force ? std::span(&load,1u) : std::span<const BodyLoad>{};
        in.reactions=reaction ? std::span(&hand,1u) : std::span<JointReaction>{};
        const bool reject=tick==7;
        in.maxContactPairs=reject ? 0u : UINT32_MAX;
        const auto s=p.step(in);
        const auto& t=p.lastPublish();
        check(s.tick==tick && s.contacts.sampled && s.contacts.valid!=reject,"stale producer or contact state");
        if (reaction) {
            ++reportCount;
            check(hand.observed && hand.tick==tick && hand.generation==s.generation,"unavailable reaction after transition");
        }
        const uint32_t producers=reaction ? 1u : 0u;
        check(t.hostWaits==1 && t.jointReports==producers && t.hostBytes==176u+(force?4u:0u)+28u*producers &&
              t.publishSubmissions==1,"wrong producer accounting");
    }
    const auto m=p.metrics();
    check(!m.errors && !m.warnings && !m.rejectedCommands && m.invalidContacts==1 &&
          m.jointReports==reportCount && m.jointBatches==reportCount,"invalid transition diagnostics");
}

void empty(const JointReaction& r) {
    check(!r.observed && !r.tick && !r.generation && r.bodyId==noBody &&
          r.force==glm::vec3(0) && r.torque==glm::vec3(0),"stale joint reaction");
}

PhysicsConfig make(Backend backend) {
    PhysicsConfig cfg;
    cfg.backend=backend;
    cfg.enableTable=false;
    cfg.enableProfiling=true;
    cfg.enableJointReports=true;
    cfg.handStart={.05f,1.4f,.2f};
    cfg.propStart={.05f,1.295f,.2f};
    cfg.bodies={{.id=actor,.position={-.6f,1.4f,.5f},.mass=.4f},
                {.id=actor+1,.position={.7f,.6f,.7f}}};
    return cfg;
}

void checkBatch(Physics& p,Backend backend) {
    const bool gpu=backend==Backend::VulkanDirect;
    auto cfg=make(backend);
    p.reset(cfg);
    std::array<JointReaction,7> a{{
        {Source::HandDrive},{Source::Grip},{Source::BodyDrive,actor},{Source::BodyDrive,actor},
        {Source::BodyDrive,propBody},{Source::BodyDrive,actor+1},{Source::Grip,actor}}};
    JointIntegral hand,grip;
    BodyDrive goal{actor,{-.15f,1.4f,.5f},{0,0,.38941834f,.92106099f}};
    goal.maxForce=2.f; goal.maxTorque=.012f;
    PhysicsInput in;
    in.frameSlot=1; in.generation=p.state().generation;
    in.target=cfg.handStart+glm::vec3(.15f,0,0);
    in.drives=std::span(&goal,1u);in.reactions=a;
    const auto s1=p.step(in);
    const auto m1=p.lastPublish();
    if (gpu) check(m1.jointReports==2 && m1.jointBytes==52 && m1.hostBytes==228 &&
                   m1.hostWaits==1 && m1.publishSubmissions==1,"wrong merged D6 request");
    for (auto index:{1,4,5,6}) empty(a[index]);
    for (auto index:{0,2,3})
        check(a[index].observed && a[index].tick==1 && a[index].generation==s1.generation,"missing report");
    check(a[2].force==a[3].force && a[2].torque==a[3].torque && a[2].bodyId==actor,"duplicate not reused");
    const auto body=p.bodyState(actor).value();
    const float inertia=.4f*(.05f*.05f+.05f*.05f)/3.f;
    check(std::abs(a[0].force.x-55.f)<.01f && std::abs(a[2].force.x-2.f)<.001f,"force sign or limit");
    check(a[2].torque.z>.005f && a[2].torque.z<goal.maxTorque &&
          std::abs(a[2].torque.z-inertia*body.angularVelocity.z/cfg.fixedDt)<.0001f,"torque sign or units");
    check(hand.add(a[0],cfg.fixedDt) && !hand.add(a[0],cfg.fixedDt) &&
          std::abs(hand.impulse.x-.55f*s1.hand.linearVelocity.x)<.0005f,"first hand impulse");
    p.publish(2);
    check(p.readReactions(a,in.generation) && !hand.add(a[0],cfg.fixedDt),"zero-step replay");
    if (gpu) check(p.metrics().jointBatches==1,"duplicate submitted after mirror");

    // No implicit D6 publication. A partial diagnostic request followed by
    // an overlapping request must preserve the first lane and append two.
    in.reactions={};in.grip=true;in.frameSlot=0;
    const auto s2=p.step(in);
    if (gpu) check(!p.lastPublish().jointReports && p.lastPublish().hostBytes==176,
                   "unrequested report in step");
    auto single=std::span(&a[1],1u);
    check(s2.justGrabbed && p.readReactions(single) && a[1].bodyId==propBody &&
          a[1].force.x<0,"grip direction");
    const auto cached=a[1];
    check(p.readReactions(a) && a[1].force==cached.force && a[1].torque==cached.torque,"partial query cache");
    empty(a[6]);
    if (gpu) {
        const auto stats=p.metrics();
        check(stats.jointReports==5 && stats.jointBatches==3 && stats.jointBytes==132,
              "partial batch duplicated GPU work");
    }
    const auto handForce=.55f*(s2.hand.linearVelocity.x-s1.hand.linearVelocity.x)/cfg.fixedDt;
    const auto propForce=.18f*s2.prop.linearVelocity.x/cfg.fixedDt;
    check(std::abs(a[0].force.x+a[1].force.x-handForce)<.08f &&
          std::abs(a[1].force.x+propForce)<.08f,"reaction disagrees with measured momentum");
    const glm::vec3 lever=s2.prop.position-s2.hand.position;
    check(hand.add(a[0],cfg.fixedDt) && grip.add(a[1],cfg.fixedDt,lever),"integrator missed tick");
    check(glm::length(grip.angularImpulse-cfg.fixedDt*(a[1].torque+glm::cross(lever,a[1].force)))<.00001f,
          "moment arm not integrated");
    check(!grip.add(a[0],cfg.fixedDt),"integrator mixed sources");
    const BodyLoad force{actor,{0,.02f,0},{}};
    in.loads=std::span(&force,1u);in.reactions=a;
    const auto s3=p.step(in);
    const auto m3=p.lastPublish();
    check(s3.grabbed && hand.add(a[0],cfg.fixedDt) && grip.add(a[1],cfg.fixedDt),"third report unavailable");
    if (gpu) check(m3.hostBytes==256 && m3.jointBytes==76 && m3.hostWaits==1 &&
                   m3.publishSubmissions==1,"extra waits with force and joint requests");
    check(std::abs((hand.impulse.x+grip.impulse.x)-.55f*s3.hand.linearVelocity.x)<.001f,
          "combined impulse disagrees with hand motion");
    std::printf("momentum backend=%s hand_N=%.5f grip_N=%.5f actor_N=%.5f torque_Nm=%.7f combined_Ns=%.6f\n",
                gpu?"gpu":"cpu",a[0].force.x,cached.force.x,a[2].force.x,a[2].torque.z,
                hand.impulse.x+grip.impulse.x);

    in.grip=false; in.drives={};in.loads={};
    const auto s4=p.step(in);
    check(s4.justReleased && a[0].observed,"hand disappeared on release");
    for (size_t k=1;k<a.size();k++) empty(a[k]);
    check(!p.readReactions(single),"vanished grip reported");
    check(!p.readReactions(a,s4.generation+1),"stale generation reported");
    for (const auto& r:a) empty(r);
    p.step(in);
    check(!hand.add(a[0],cfg.fixedDt),"dropped tick silently aggregated");
    hand.reset();
    check(hand.add(a[0],cfg.fixedDt) && hand.steps==1,"integrator reset failed");
    p.reset(cfg);
    check(!p.step(in).tick,"stale command on reset");
    for (const auto& r:a) empty(r);
    in.generation=p.state().generation;
    p.step(in);
    check(!hand.add(a[0],cfg.fixedDt),"old integration survived reset");
    cfg.enableJointReports=false;
    p.reset(cfg);
    in.generation=0;
    p.step(in);
    check(!p.readReactions(a) && !p.metrics().jointBatches,"disabled reports produced output");
    for (const auto& r:a) empty(r);
}

void checkDeferred(Physics& p) {
    auto cfg=make(Backend::VulkanDirect);
    cfg.enableHand=false;
    p.reset(cfg);
    std::array<BodyDrive,2> targets{{{propBody,cfg.propStart},{actor,cfg.bodies.front().position}}};
    std::array<JointReaction,3> rows{{{Source::HandDrive},{Source::BodyDrive,actor},{Source::BodyDrive,propBody}}};
    PhysicsInput in;
    in.drives=targets; in.reactions=rows;
    const BodyLoad force{actor,{.01f,0,0},{}};
    for (uint32_t i=1;i<=6;i++) {
        in.frameSlot=i%3;
        in.output=i%2 ? Output::AdvanceOnly : Output::DeviceOnly;
        in.loads=i==2 ? std::span(&force,1u) : std::span<const BodyLoad>{};
        const auto s=p.step(in);
        const auto t=p.lastPublish();
        empty(rows.front());
        check(s.tick==i && s.output==in.output && !s.contacts.sampled && !t.contactBytes &&
              t.hostBytes==(i==2 ? 56u : 52u) && t.jointReports==2 &&
              rows[1].observed && rows[2].observed,"explicit D6 changed visual contract");
        const auto batches=p.metrics().jointBatches;
        check(p.publish(1).tick==i && p.readReactions(rows) && p.metrics().jointBatches==batches,
              "deferred frame lost cached reports");
    }
}
void support(Physics& p,Backend backend,FILE* csv) {
    const char* label=backend==Backend::Cpu?"cpu":"gpu";
    auto cfg=make(backend);
    cfg.enableProp=false;
    cfg.handStart={.37f,1.3f,.38f};
    cfg.bodies={{.id=actor,.shape=BodyShape::Sphere,.position={.37f,1.21f,.38f},.radius=.05f,.mass=.8f}};
    p.reset(cfg);
    JointReaction row{Source::Grip};
    JointIntegral integral;
    BodySupport controller;
    SupportInput input;
    input.left.position={-.095f,0,0}; input.right.position={.095f,0,0};
    PhysicsInput in;
    in.target=cfg.handStart;
    in.reactions=std::span(&row,1u);
    float mean=0,hold=0,peak=0,final=0;
    for (uint32_t i=1;i<=240;i++) {
        in.frameSlot=i%3; in.grip=i<=84;
        const auto state=p.step(in);
        SupportLoad load;
        input.loads={};
        if(in.grip) {
            check(state.grabbed && row.observed && row.bodyId==actor,"held reaction missing");
            load.point=p.bodyState(actor).value().position;
            load.force=row.force;load.torque=row.torque;
            input.loads=std::span(&load,1u);
            check(integral.add(row,cfg.fixedDt,load.point-input.centerOfMass),"carry tick missed");
            if(i>48) mean+=row.force.y;
        } else empty(row);
        const auto result=controller.step(cfg.fixedDt,input);
        const float tilt=glm::length(result.torsoRotation);
        peak=std::max(peak,tilt);
        if(i==84) hold=tilt;
        if(i==240) final=tilt;
        if(csv) std::fprintf(csv,"%s,%u,%u,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f\n",label,i,unsigned(row.observed),
            row.force.y,row.torque.z,result.pelvisOffset.y,result.torsoRotation.x,result.torsoRotation.z,tilt);
    }
    mean/=36.f;
    std::printf("support backend=%s weight_N=%.5f grip_Ns=%.5f hold=%.7f peak=%.7f final=%.7f\n",
                label,mean,integral.impulse.y,hold,peak,final);
    check(std::abs(mean+.8f*9.81f)<.24f && integral.steps==84 && hold>.001f && final<.0002f,
          "carry load or post-release recovery incorrect");
}

enum class Route { Off, Idle, Sparse, Explicit, Merged };
void measure(Physics& p,uint32_t count,Route route,bool profile,uint32_t steps,FILE* csv) {
    constexpr const char* names[]={"off","idle","sparse","explicit","merged"};
    auto cfg=make(Backend::VulkanDirect);
    cfg.enableJointReports=route!=Route::Off;
    cfg.enableProfiling=profile;
    cfg.enableProp=false;
    cfg.bodies.clear();
    std::vector<BodyDrive> drives;
    std::vector<JointReaction> rows;
    for(uint32_t k=0;k<count;k++) {
        const auto position=glm::vec3(-.6f+.17f*float(k%8),1.35f,.46f+.17f*float(k/8));
        cfg.bodies.push_back({.id=actor+k,.position=position,.mass=.21f});
        drives.push_back({actor+k,position});
        rows.push_back({Source::BodyDrive,actor+k});
    }
    p.reset(cfg);
    PhysicsInput in;
    in.target=cfg.handStart;
    in.drives=drives;
    if(route==Route::Merged) in.reactions=rows;
    std::vector<double> times,diagnostics;
    uint64_t expected=0;
    for (uint32_t i=1;i<=steps;i++) {
        in.frameSlot=i%3;
        for (uint32_t k=0;k<count;k++) {
            auto angle=float(i)*.035f+.2f*float(k);
            drives[k].position.y=1.35f+.09f*std::sin(angle);
            drives[k].linearVelocity.y=.378f*std::cos(angle);
        }
        const auto start=Clock::now();
        auto s=p.step(in);
        const auto solved=Clock::now();
        const auto& t=p.lastPublish();
        const bool diagnostic=route==Route::Explicit || (route==Route::Sparse && i%12==0);
        if (diagnostic) check(p.readReactions(rows,s.generation),"low-rate query empty");
        const auto end=Clock::now();
        const double elapsed=std::chrono::duration<double,std::milli>(end-start).count();
        const double diagnosticMs=diagnostic ? std::chrono::duration<double,std::milli>(end-solved).count() : 0.;
        if (diagnostic || route==Route::Merged) {
            ++expected;
            for(auto& r:rows) check(r.observed && r.tick==i && r.bodyId==r.id,"stale reaction lane");
        }
        if (profile) {
            auto n=route==Route::Merged ? count : 0u;
            check(t.jointReports==n && t.hostBytes==(176u+(n?4u+24u*n:0u)) &&
                  t.hostWaits==1 && t.publishSubmissions==1,
                  "bad publication metrics");
            check(!t.poseMs && !t.contactMs && !t.summarySubmitMs,"combined request double-counted timings");
        }
        if(i>12) {
            times.push_back(elapsed);
            if (diagnostic) diagnostics.push_back(diagnosticMs);
        }
        if (csv) std::fprintf(csv,"%u,%s,%u,%u,%u,%u,%u,%llu,%llu,%.7f,%.7f,%.7f\n",count,names[unsigned(route)],i,
              unsigned(profile),unsigned(diagnostic),t.publishSubmissions,t.hostWaits,t.hostBytes,t.jointBytes,
              t.jointRequestMs,diagnosticMs,elapsed);
    }
    auto m=p.metrics();
    if (profile) check(m.jointBatches==expected && m.jointReports==count*expected &&
                       m.jointBytes==expected*(4+24*count),"unexpected batch count or byte volume");
    check(!m.errors && !m.warnings && !m.invalidContacts && !m.rejectedCommands,"invalid reaction metrics");
    std::printf("reports count=%u route=%s profile=%d n=%zu p50=%.6f p95=%.6f diagnostic=%.6f\n",count,
         names[unsigned(route)],profile,times.size(),quantile(times,.5),quantile(times,.95),
         diagnostics.empty()?0.:quantile(diagnostics,.5));
}
} // namespace

int main(int argc,char** argv) try {
    using namespace studio_test;
    setvbuf(stdout,nullptr,_IONBF,0);
    bool validation=false,bench=false,profile=true;
    FILE* csv=nullptr,*perf=nullptr;
    for (int i=1;i<argc;i++) {
        if (!std::strcmp(argv[i],"--validation")) validation=true;
        else if (!std::strcmp(argv[i],"--bench")) bench=true;
        else if (!std::strcmp(argv[i],"--no-profile")) profile=false;
        else if (!std::strcmp(argv[i],"--csv") && i+1<argc) {
            check(!csv && fopen_s(&csv,argv[++i],"wb")==0,"cannot open load CSV");
            std::fputs("backend,tick,observed,force_y,torque_z,pelvis_y,tilt_x,tilt_z,tilt_norm\n",csv);
        } else if(!std::strcmp(argv[i],"--perf") && i+1<argc) {
            check(!perf && fopen_s(&perf,argv[++i],"wb")==0,"cannot open timing CSV");
            std::fputs("count,route,tick,profile,diagnostic,submits,waits,host_B,joint_B,request_ms,diagnostic_ms,elapsed_ms\n",perf);
        } else throw std::runtime_error("usage: studio_reactions_check [--validation] [--bench] [--no-profile] [--csv file] [--perf file]");
    }
    {
        TestDevice d; d.init(validation);
        Physics p(d.borrowed);
        if(!bench) {
            for (auto backend:{Backend::Cpu,Backend::VulkanDirect}) {
                checkBatch(p,backend);
                support(p,backend,csv);
            }
            checkDeferred(p);
            producerTransitions(p);
        }
        for(uint32_t n:{1u,8u,32u}) {
            if(!bench && n!=8) continue;
            for(auto mode:{Route::Off,Route::Idle,Route::Sparse,Route::Explicit,Route::Merged})
                measure(p,n,mode,profile,bench?192u:48u,perf);
        }
    }
    if(csv) fclose(csv);
    if(perf) fclose(perf);
    check(!validationErrors && !validationWarnings,"Vulkan diagnostics");
    std::puts("PASS joint reactions");
    return 0;
} catch(const std::exception& e) {
    std::fprintf(stderr,"FAIL %s\n",e.what());
    return 1;
}
