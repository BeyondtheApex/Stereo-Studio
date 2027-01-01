#include "PublicationDraw.hpp"
#include <array>

namespace {
using namespace studio_test;
const char* path(PhysicsPublishPath p) {
    switch (p) {
    case PhysicsPublishPath::None: return "none";
    case PhysicsPublishPath::Solve: return "solve";
    case PhysicsPublishPath::Copy: return "copy";
    case PhysicsPublishPath::Reuse: return "reuse";
    case PhysicsPublishPath::DeviceOnly: return "device";
    case PhysicsPublishPath::AdvanceOnly: return "advance";
    case PhysicsPublishPath::BodyPoses: return "poses";
    }
    return "invalid";
}
struct Events {
    unsigned enters{},exits{},grabs{},releases{},unknown{},cancelled{};
    bool operator==(const Events&) const=default;
    void add(const PhysicsState& s) {
        enters+=s.contacts.entered;
        exits+=s.contacts.exited;
        grabs+=s.justGrabbed;
        releases+=s.justReleased;
        unknown+=!s.contacts.valid;
        cancelled+=s.contacts.cancelled;
    }
};
struct Series {
    std::vector<double> total,solve,read,submit,wait,lock,queue,pose,contact,summary,snapshot,gpu,barrier,draw;
    void add(const PhysicsMetrics& m,double elapsed) {
        auto& t=m.publish;
        total.push_back(elapsed); solve.push_back(m.lastSolveMs); read.push_back(m.lastReadMs);
        submit.push_back(m.lastPublishSubmitMs); wait.push_back(t.waitMs);
        lock.push_back(t.queueLockMs); queue.push_back(t.queueSubmitMs);
        pose.push_back(t.poseMs); contact.push_back(t.contactMs);
        summary.push_back(t.summaryGpuMs); snapshot.push_back(t.snapshotGpuMs);
    }
    void output(const char* mode,bool profiled,const Events& e) const {
        std::printf("mode=%s profile=%u samples=%zu p50_ms=%.5f p95_ms=%.5f p99_ms=%.5f solve_ms=%.5f read_ms=%.5f",
            mode,unsigned(profiled),total.size(),quantile(total,.5),quantile(total,.95),quantile(total,.99),
            quantile(solve,.5),quantile(read,.5));
        if (profiled) {
            std::printf(" submit_us=%.2f wait_us=%.2f lock_us=%.2f queue_us=%.2f pose_us=%.2f contact_us=%.2f summary_gpu_us=%.2f snapshot_gpu_us=%.2f",
                1000*quantile(submit,.5),1000*quantile(wait,.5),1000*quantile(lock,.5),1000*quantile(queue,.5),
                1000*quantile(pose,.5),1000*quantile(contact,.5),1000*quantile(summary,.5),1000*quantile(snapshot,.5));
            if (!barrier.empty()) std::printf(" ready_to_draw_us=%.2f",1000*quantile(barrier,.5));
            if (!draw.empty()) std::printf(" draw_gpu_us=%.2f",1000*quantile(draw,.5));
        }
        std::printf(" enter=%u exit=%u grab=%u release=%u unknown=%u cancel=%u\n",e.enters,e.exits,e.grabs,e.releases,e.unknown,e.cancelled);
    }
};
void printCsv(FILE* csv,const char* mode,bool profile,const PhysicsState& s,const PhysicsMetrics& m,
              double elapsed,double toDraw=-1,double draw=-1) {
    if (!csv) return;
    const auto& p=m.publish;
    std::fprintf(csv,"%s,%u,%s,%llu,%llu,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%llu,%llu,%llu,%llu,%u,%u,%u,%u,%u,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%llu,%u,%.4f,%.7f,%.7f\n",
        mode,unsigned(profile),path(p.path),s.generation,s.tick,s.gpu.slot,p.sourceSlot,
        s.contacts.valid,s.contacts.status,s.contacts.pairCount,s.contacts.decodedPairs,s.contacts.handTable,
        s.contacts.handProp,s.contacts.propTable,s.contacts.entered,s.contacts.exited,s.contacts.cancelled,
        s.grabbed,s.justGrabbed,s.justReleased,s.grabbedId,
        p.poseBytes,p.contactBytes,p.snapshotBytes,p.hostBytes,p.queueSubmissions,p.solveSubmissions,p.publishSubmissions,p.sdkWaits,p.hostWaits,
        elapsed,m.lastStepMs,m.lastSolveMs,m.lastReadMs,m.lastPublishSubmitMs,p.waitMs,
        p.queueLockMs,p.queueSubmitMs,p.simulateMs,p.fetchMs,p.particleFetchMs,p.prepareMs,
        p.poseMs,p.contactMs,p.summarySubmitMs,p.consumeMs,p.summaryGpuMs,p.snapshotGpuMs,s.hand.position.y,
        p.readyTicks,p.timestampValidBits,p.timestampPeriodNs,toDraw,draw);
}
constexpr auto columns="mode,profile,path,generation,tick,slot,source,valid,status,pairs,decoded,hand_table,hand_prop,prop_table,entered,exited,cancelled,grabbed,just_grabbed,just_released,grab_id,pose_B,contact_B,snapshot_B,host_B,submits,solver_submits,publish_submits,sdk_waits,host_waits,elapsed_ms,step_ms,solve_ms,read_ms,submit_ms,wait_ms,lock_ms,queue_ms,simulate_ms,fetch_ms,particle_fetch_ms,prepare_ms,pose_ms,contact_ms,summary_submit_ms,consume_ms,summary_gpu_ms,snapshot_gpu_ms,hand_y,ready_ticks,bits,period_ns,to_draw_ms,draw_ms\n";

Events exercise(Physics& physics,PhysicsConfig cfg,const char* mode,FILE* csv,PublicationDraw* draw) {
    physics.reset(cfg);
    Series perf;
    Events events;
    glm::vec3 previous=cfg.handStart;
    unsigned loads=0;
    auto step=[&](glm::vec3 goal,bool grip,uint32_t cap=UINT32_MAX,bool apply=false) {
        auto slot=uint32_t((physics.state().tick+1)%3);
        BodyLoad wind{propBody,{.12f,0,0},{0,.0001f,0}};
        auto forces=apply ? std::span(&wind,1u) : std::span<const BodyLoad>{};
        auto started=Clock::now();
        auto s=physics.step({goal,grip,slot,cap,0,forces});
        const auto elapsed=std::chrono::duration<double,std::milli>(Clock::now()-started).count();
        const auto m=physics.metrics();
        const auto& p=physics.lastPublish();
        check(p.path==m.publish.path && p.readyTicks==m.publish.readyTicks,"publication accessor mismatch");
        if (cfg.enableProfiling) {
            check(p.path==PhysicsPublishPath::Solve && p.slot==slot && p.sourceSlot==slot &&
                  p.tick==s.tick && p.generation==s.generation,"mismatched solve telemetry");
            check(p.queueSubmissions==p.solveSubmissions+p.publishSubmissions &&
                  p.publishSubmissions==1 &&
                  p.hostWaits==1 && p.hostBytes==(apply ? 180 : 176),"inconsistent submit or host count");
            check(!p.poseMs && !p.contactMs && !p.summarySubmitMs,"combined request double-counted timings");
            check(p.snapshotBytes==s.dynamics.pad.range+s.dynamics.fluid.range,"wrong snapshot byte count");
        } else check(p.path==PhysicsPublishPath::None && !p.readyValid && !p.hostBytes &&
                     !p.sdkWaits && !p.sdkTimedSubmissions && !p.sdkGpuMs && !p.sdkWaitMs,"profile leaked into uninstrumented step");
        if (s.tick>32) perf.add(m,elapsed);
        if (apply) ++loads;
        events.add(s);
        auto image=draw ? draw->verify(s,p) : std::array<double,2>{-1,-1};
        if (s.tick>32) {
            if (image[0]>=0) perf.barrier.push_back(image[0]);
            if (image[1]>=0) perf.draw.push_back(image[1]);
        }
        printCsv(csv,mode,cfg.enableProfiling,s,m,elapsed,image[0],image[1]);
        if (s.tick%17==0 || s.justGrabbed || s.justReleased) {
            uint32_t other=(slot+1)%3;
            for (bool copy:{true,false}) {
                auto before=Clock::now();
                auto re=physics.publish(other);
                auto took=std::chrono::duration<double,std::milli>(Clock::now()-before).count();
                auto rm=physics.metrics();
                const auto& q=physics.lastPublish();
                check(q.path==rm.publish.path && q.slot==rm.publish.slot,"mirror accessor mismatch");
                check(s.tick==re.tick && re.gpu.slot==other && re.grabbed==s.grabbed && !re.justGrabbed &&
                      !re.justReleased && !re.contacts.entered && !re.contacts.exited && !re.contacts.cancelled,"event replayed");
                if (cfg.enableProfiling)
                    check(q.path==(copy ? PhysicsPublishPath::Copy : PhysicsPublishPath::Reuse) &&
                          q.tick==s.tick && q.slot==other && !q.readyValid && !q.hostBytes &&
                          !q.sdkWaits && !q.sdkTimedSubmissions && !q.sdkGpuMs && !q.sdkWaitMs &&
                          q.queueSubmissions==(copy?1u:0u) && !q.solveSubmissions && !q.hostWaits,"wrong mirror/reuse telemetry");
                if (draw) draw->verify(re,q);
                printCsv(csv,mode,cfg.enableProfiling,re,rm,took);
            }
        }
        previous=goal;
        return s;
    };
    auto move=[&](glm::vec3 goal,unsigned n,bool grip=false) {
        const auto start=previous;
        for (unsigned i=1;i<=n;i++) {
            float u=float(i)/n;
            step(start+(goal-start)*(u*u*(3-2*u)),grip);
        }
    };
    move(cfg.handStart,32);
    glm::vec3 high{-.03f,1.26f,.42f},low{-.03f,.93f,.42f};
    move(high,30); move(low,34); move(low,12);
    check(physics.state().contacts.handTable && events.enters==1,"missing hand contact");
    auto bad=step(low,false,0);
    check(!bad.contacts.valid && bad.contacts.handTable && !bad.contacts.exited,"unknown interpreted as empty");
    move(low,8); move(high,32);
    check(events.exits==1,"missing hand exit");
    const auto pick=cfg.propStart+glm::vec3{0,.108f,0};
    move(pick+glm::vec3{0,.09f,0},28); move(pick,26); move(pick,8,true);
    check(physics.state().grabbed && physics.state().grabbedId==propBody,"pickup failed");
    const auto raised=pick+glm::vec3{.11f,.17f,0};
    move(raised,36,true); move(raised,9,true);
    check(physics.state().prop.position.y>cfg.propStart.y+.12f,"grip failed to lift");
    check(step(raised,false).justReleased,"release missing");
    for (unsigned i=0;i<8;i++) step(raised,false,UINT32_MAX,true);
    move(raised,40);
    if (cfg.enablePad) {
        const glm::vec3 over{cfg.padCenter.x,cfg.tableTop+.23f,cfg.padCenter.y};
        move(over,41); move(over-glm::vec3{0,.186f,0},36); move(over,40);
    }
    if (cfg.enableFluid) {
        const glm::vec3 over{cfg.fluidCenter.x,cfg.tableTop+.245f,cfg.fluidCenter.y};
        move(over,40); move(over-glm::vec3{0,.17f,0},44); move(over,45);
    }
    auto m=physics.metrics();
    check(!m.errors && !m.warnings && !m.rejectedCommands && loads==8,"bad SDK diagnostics or discarded loads");
    check(events.grabs==1 && events.releases==1 && events.unknown==1 && !events.cancelled,"incorrect lifecycle");
    perf.output(mode,cfg.enableProfiling,events);
    return events;
}
} // namespace

int main(int argc,char** argv) try {
    using namespace studio_test;
    setvbuf(stdout,nullptr,_IONBF,0);
    FILE* csv=nullptr;
    bool validation=false,draw=false;
    std::string only="all";
    for (int i=1;i<argc;i++) {
        if (!std::strcmp(argv[i],"--validation")) validation=true;
        else if (!std::strcmp(argv[i],"--draw")) draw=true;
        else if (!std::strcmp(argv[i],"--mode") && i+1<argc) only=argv[++i];
        else if (!std::strcmp(argv[i],"--csv") && i+1<argc) {
            check(fopen_s(&csv,argv[++i],"wb")==0,"cannot open CSV");
            std::fputs(columns,csv);
        } else throw std::runtime_error("unknown argument");
    }
    check(only=="all" || only=="base" || only=="both" || only=="pad" || only=="fluid","unknown mode");
    {
        TestDevice device;
        device.init(validation,VK_API_VERSION_1_4,true,false,draw);
        Physics physics(device.borrowed);
        PublicationDraw probe(device.borrowed);
        if (draw) probe.init();
        for (const char* mode:{"base","pad","fluid","both"}) {
            if (only!="all" && only!=mode) continue;
            PhysicsConfig cfg;
            cfg.enablePad=std::strcmp(mode,"pad")==0 || std::strcmp(mode,"both")==0;
            cfg.enableFluid=std::strcmp(mode,"fluid")==0 || std::strcmp(mode,"both")==0;
            auto expected=exercise(physics,cfg,mode,csv,draw ? &probe : nullptr);
            cfg.enableProfiling=true;
            check(exercise(physics,cfg,mode,csv,draw ? &probe : nullptr)==expected,"instrumentation changed gameplay");
        }
    }
    if (csv) fclose(csv);
    check(!validationErrors && !validationWarnings,"validation layer diagnostics");
    std::puts("PASS publication");
    return 0;
} catch(const std::exception& e) {
    std::fprintf(stderr,"FAIL %s\n",e.what());
    return 1;
}
