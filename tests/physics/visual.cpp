#include "PublicationDraw.hpp"
#include <charconv>
#include <glm/geometric.hpp>
#include <array>
#include <bit>

namespace {
using namespace studio_test;
using Output=PhysicsOutput;
using Path=PhysicsPublishPath;
constexpr uint32_t dynamicId=42;
struct Reference {
    RigidState body{},loaded{};
    std::vector<P4> points;
};
PhysicsConfig scene(const std::string& mode,bool profile) {
    PhysicsConfig c;
    c.enableProfiling=profile;
    c.enableHand=false;
    c.enableProp=mode=="prop" || mode=="mixed";
    c.enablePad=mode=="pad" || mode=="both" || mode=="mixed";
    c.enableFluid=mode=="fluid" || mode=="both" || mode=="mixed";
    if (mode=="rigids" || mode=="mixed") {
        SceneBody platform;
        platform.id=9; platform.position={-.55f,1.05f,.33f};
        platform.halfExtents={.09f,.06f,.11f};
        c.bodies.push_back(platform);
        for (uint32_t i=0;i<8;i++) {
            SceneBody b;
            b.id=dynamicId+i;
            b.mass=.046f;
            b.position={-.55f+.13f*float(i%4),1.34f+.046f*float(i),.34f+.22f*float(i/4)};
            if (i%2) {b.shape=BodyShape::Sphere;b.radius=.024f;}
            else {
                b.halfExtents={.029f,.018f,.028f};
                b.rotation={0,std::sin(.2f),0,std::cos(.2f)};
            }
            // One body presses the FEM pad during the mixed case.
            if (mode=="mixed" && !i) b.position={c.padCenter.x,1.16f,c.padCenter.y};
            c.bodies.push_back(b);
        }
    }
    return c;
}
glm::vec3 poseAt(const std::vector<uint32_t>& words,size_t offset) {
    return {std::bit_cast<float>(words.at(offset+4)),std::bit_cast<float>(words.at(offset+5)),
            std::bit_cast<float>(words.at(offset+6))};
}
void checkPoint(const glm::vec3& a,const glm::vec3& b,const char* message,float limit=.00001f) {
    check(glm::length(a-b)<limit,message);
}

struct Run {
    Physics& physics;
    Download& copy;
    const PhysicsConfig& cfg;
    std::string mode;
    std::vector<Reference> reference;
    FILE* csv{};
    uint32_t steps{};
    bool bench{},loads{};
    PublicationDraw* draw{};

    void compare(const PhysicsState& s,Reference& target,bool save) {
        if (draw) draw->verify(s,physics.lastPublish());
        if (!cfg.bodies.empty() || cfg.enableProp) {
            const auto id=!cfg.bodies.empty() ? dynamicId : propBody;
            auto b=physics.bodyState(id);
            check(bool(b),"explicit active body unavailable");
            if (save) target.body=*b;
            else {
                checkPoint(b->position,target.body.position,"device-only positional drift",.003f);
                checkPoint(b->linearVelocity,target.body.linearVelocity,"device-only velocity drift",.025f);
            }
            check(!physics.bodyState(noBody),"unknown body resolved");
            const auto data=copy.get(s.gpu);
            check(data.size()>=28 && data.at(14)==0 && s.gpu.deviceSolved,"invalid visual pose slot");
            checkPoint(poseAt(data,id==propBody ? 7u : 28u),b->position,"stale graphics body");
            if (cfg.enableProp) checkPoint(poseAt(data,7),physics.bodyState(propBody)->position,"stale prop");
            if (!cfg.bodies.empty()) {
                checkPoint(physics.bodyState(9)->position,cfg.bodies.front().position,"static body changed");
                check(s.gpu.bodyCount==8,"static shape leaked into pose count");
                auto loaded=physics.bodyState(dynamicId+1);
                check(bool(loaded),"loaded actor unavailable");
                if (save) target.loaded=*loaded;
                else {
                    checkPoint(loaded->position,target.loaded.position,"loaded position drift",.003f);
                    checkPoint(loaded->linearVelocity,target.loaded.linearVelocity,"loaded velocity drift",.025f);
                    checkPoint(loaded->angularVelocity,target.loaded.angularVelocity,"loaded spin drift",.2f);
                }
                checkPoint(poseAt(data,28+7),loaded->position,"stale loaded actor");
                auto last=physics.bodyState(dynamicId+7);
                check(last.has_value(),"missing final body");
                checkPoint(poseAt(data,28+7*7),last->position,"wrong author order");
            }
        } else if (!save) check(!s.gpu.buffer,"pure dynamics requested unused rigid poses");
        if (cfg.enablePad || cfg.enableFluid) {
            const auto raw=copy.get(s.dynamics);
            check(raw.size()==(cfg.enablePad ? 143u : 0u)+(cfg.enableFluid ? 414u : 0u),"dynamics size");
            if (save) target.points=raw;
            else {
                check(raw.size()==target.points.size(),"missing reference snapshot");
                for (uint32_t i=0;i<raw.size();i++) {
                    const auto a=raw[i],b=target.points[i];
                    checkPoint({a.x,a.y,a.z},{b.x,b.y,b.z},"device-only dynamics drift",.002f);
                }
            }
        }
    }
    void exercise(Output requested,uint32_t round) {
        const bool save=requested==Output::Interactive;
        const bool grouped=requested==Output::AdvanceOnly;
        const char* label=save ? "full" : grouped ? "grouped" : "device";
        physics.reset(cfg);
        check(physics.state().tick==0 && physics.state().output==Output::Interactive,"missing initial solve");
        auto initial=physics.publish(2);
        check(initial.tick==0 && initial.gpu.slot==2 && initial.contacts.sampled,"initial mirror");
        const auto generation=initial.generation;
        std::vector<double> times,reads,gathers;
        uint64_t contacts=0,copies=0,host=0,submits=0,waits=0;
        for (uint32_t i=1;i<=steps;i++) {
            auto slot=((i-1)/3)%3;
            auto output=grouped && i%3==0 ? Output::DeviceOnly : requested;
            const bool force=(loads || (!bench && i==22)) && (!cfg.bodies.empty() || cfg.enableProp);
            const auto actor=cfg.bodies.empty() ? propBody : dynamicId+1;
            const BodyLoad load{actor,{.08f,0,0},{0,0,.003f}};
            auto forces=force ? std::span(&load,1u) : std::span<const BodyLoad>{};
            const auto before=Clock::now();
            auto s=physics.step({{},false,slot,UINT32_MAX,generation,forces,output});
            auto wall=std::chrono::duration<double,std::milli>(Clock::now()-before).count();
            auto metrics=physics.metrics();
            auto t=physics.lastPublish();
            check(s.tick==i && s.generation==generation && s.gpu.slot==slot,"changed simulation time or slot");
            check(s.output==output,"unexpected fallback");
            const bool cpu=s.output==Output::Interactive;
            check(s.contacts.sampled==cpu && s.contacts.valid==cpu,"unsampled contact reported as valid or invalid");
            check(!s.contacts.entered && !s.contacts.exited && !s.contacts.cancelled && !s.grabbed,"phantom contact");
            if (!cpu) check(!s.contacts.status && !s.contacts.decodedPairs && !s.contacts.pairCount,
                            "stale contact data");
            if (cfg.enableProfiling) {
                auto expected=cpu ? Path::Solve : output==Output::DeviceOnly ? Path::DeviceOnly : Path::AdvanceOnly;
                check(t.path==expected && t.tick==s.tick && t.slot==slot,"wrong telemetry");
                if (!cpu) {
                    check(t.hostBytes==(force ? sizeof(uint32_t) : 0u) && !t.contactBytes && !t.readyValid,
                          "unexpected host or contact activity on a visual tick");
                    if (output==Output::AdvanceOnly) check(!t.publishSubmissions && !t.snapshotBytes &&
                         !t.poseBytes && !s.gpu.buffer && !s.dynamics.pad.buffer && !s.dynamics.fluid.buffer,
                         "intermediate step published");
                    else check(t.publishSubmissions==1,
                               "extra visual work");
                }
            } else check(t.path==Path::None,"profiling disabled");
            if (i>18) {
                times.push_back(wall);
                reads.push_back(metrics.lastReadMs);
                gathers.push_back(metrics.lastSolveMs);
                contacts+=t.contactBytes; copies+=t.snapshotBytes; host+=t.hostBytes;
                submits+=t.publishSubmissions; waits+=t.hostWaits;
            }
            if (csv) std::fprintf(csv,"%s,%s,%u,%u,%u,%u,%u,%u,%u,%u,%u,%llu,%llu,%llu,%llu,%.7f,%.7f,%.7f,%u,%u,%u\n",
                mode.c_str(),label,i,slot,unsigned(s.output),s.contacts.sampled,t.queueSubmissions,t.solveSubmissions,
                t.publishSubmissions,t.hostWaits,t.sdkWaits,t.poseBytes,t.contactBytes,t.snapshotBytes,t.hostBytes,
                wall,metrics.lastSolveMs,metrics.lastReadMs,round,cfg.enableProfiling,force);
            if (!bench && i==14 && grouped) {
                if (cfg.enableProp || !cfg.bodies.empty()) {
                    const auto b=physics.bodyState(cfg.bodies.empty() ? propBody : dynamicId);
                    check(bool(b),"bodyState unavailable on deferred tick");
                    checkPoint(b->position,reference.at(i).body.position,"deferred body position",.003f);
                    checkPoint(b->linearVelocity,reference.at(i).body.linearVelocity,"deferred body velocity",.025f);
                    check(physics.state().output==Output::AdvanceOnly,"bodyState materialized frame");
                }
                s=physics.publish(slot);
                check(s.tick==i && s.output==Output::DeviceOnly && !s.contacts.sampled,
                      "zero-step publish failed to materialize deferred output");
            }
            if ((i==steps || (!bench && (i%12==0 || i==14))) && s.output!=Output::AdvanceOnly) {
                compare(s,reference.at(i),save);
                if (bench) continue;
                const uint32_t other=(slot+1)%3;
                auto mirror=physics.publish(other);
                check(mirror.output==s.output && mirror.tick==s.tick && mirror.gpu.slot==other &&
                      mirror.contacts.sampled==cpu,"wrong mirror state");
                compare(mirror,reference.at(i),save);
                auto reuse=physics.publish(other);
                check(reuse.tick==s.tick && reuse.gpu.slot==other && reuse.output==s.output &&
                      (!cfg.enableProfiling || physics.lastPublish().path==Path::Reuse),"reused slot was resubmitted");
            }
        }
        const auto m=physics.metrics();
        check(!m.errors && !m.warnings && !m.rejectedCommands && !m.invalidContacts,"invalid SDK or event status");
        auto n=double(times.size());
        std::printf("mode=%s path=%s round=%u profile=%u n=%zu step_p50=%.5f step_p95=%.5f solve=%.5f read=%.5f",
            mode.c_str(),label,round,unsigned(cfg.enableProfiling),times.size(),quantile(times,.5),
            quantile(times,.95),quantile(gathers,.5),quantile(reads,.5));
        if (cfg.enableProfiling)
            std::printf(" submits=%.3f waits=%.3f host_B=%.1f contact_B=%.1f dyn_B=%.1f",
                        submits/n,waits/n,host/n,contacts/n,copies/n);
        std::puts("");
    }
};
void namedBodies(Physics& p,Download& copy,PublicationDraw* draw) {
    auto cfg=scene("rigids",true);
    p.reset(cfg);
    const auto gen=p.state().generation;
    PhysicsInput request{.frameSlot=1,.generation=gen,.posesOnly=true};
    auto state=p.step(request);
    auto t=p.lastPublish();
    check(state.output==Output::Interactive && state.tick==1 && !state.contacts.sampled &&
          !state.contacts.valid && !state.contacts.status && !state.contacts.pairCount &&
          !state.contacts.entered && !state.contacts.exited && !state.contacts.cancelled,
          "named publication invented an event");
    check(t.path==Path::BodyPoses && t.publishSubmissions==1 && t.hostWaits==1 &&
          !t.contactBytes && !t.summaryStartTicks && t.poseBytes==8*52+4 && t.hostBytes==4,
          "named publication fetched contacts or hidden bodies");
    const auto first=p.bodyState(dynamicId);
    const auto last=p.bodyState(dynamicId+7);
    check(first && last && !p.bodyState(propBody) && !p.bodyState(noBody),"bad named body lookup");
    checkPoint(p.bodyState(9)->position,cfg.bodies.front().position,"static body moved");
    for (uint32_t slot:{1u,2u,0u,1u}) {
        auto view=p.publish(slot);
        check(view.tick==1 && view.generation==gen && view.gpu.slot==slot &&
              view.gpu.deviceSolved && view.gpu.bodyCount==8 && !view.contacts.sampled,
              "zero-step publication lost named records");
        if (draw) draw->verify(view,p.lastPublish());
        auto words=copy.get(view.gpu);
        check(words.at(14)==0,"named pose status");
        checkPoint(first->position,poseAt(words,28),"stale first named body");
        checkPoint(last->position,poseAt(words,28+7*7),"stale final named body");
        checkPoint(last->linearVelocity,p.bodyState(dynamicId+7)->linearVelocity,"stale velocity");
    }
    check(p.metrics().bodyReadbacks==0,"mapped records forced another readback");

    // Interleave distinct diagnostic readers, then change publication slots
    // without advancing the solve. A new tick must invalidate both records.
    for (auto output:{Output::DeviceOnly,Output::AdvanceOnly}) {
        const auto prior=p.metrics().bodyReadbacks;
        state=p.step({.frameSlot=2,.output=output,.posesOnly=true});
        check(state.output==output,"poses-only changed deferred policy");
        const auto a=p.bodyState(dynamicId);
        const auto b=p.bodyState(dynamicId+7);
        check(a && b && a->position.y<first->position.y,"new solve returned an old pose");
        checkPoint(a->position,p.bodyState(dynamicId)->position,"explicit query lost its first cached body");
        checkPoint(b->angularVelocity,p.bodyState(dynamicId+7)->angularVelocity,"lost spin");
        auto view=p.publish(0);
        auto words=copy.get(view.gpu);
        checkPoint(a->position,poseAt(words,28),"new solve and cached pose differ");
        checkPoint(b->position,p.bodyState(dynamicId+7)->position,"cache invalidated by publication");
        check(p.metrics().bodyReadbacks==prior+2,"same-tick diagnostics repeated a readback");
    }
    auto full=[&](PhysicsInput cmd) {
        auto s=p.step(cmd);
        check(s.output==Output::Interactive && s.contacts.sampled && p.lastPublish().path!=Path::BodyPoses,
              "explicit CPU consumer was dropped");
    };
    full({.grip=true,.posesOnly=true});
    full({.maxContactPairs=0,.posesOnly=true});
    const BodyLoad load{dynamicId,{.02f,0,0},{}};
    full({.loads=std::span(&load,1u),.posesOnly=true});
    JointReaction joint{};
    full({.reactions=std::span(&joint,1u),.posesOnly=true});
    check(!joint.observed,"missing joint became observable");

    cfg.bodies[1].position.y+=.23f;
    p.reset(cfg);
    state=p.step(request);
    check(state.tick==0 && state.generation!=gen && state.contacts.sampled &&
          p.metrics().rejectedCommands==1 && !p.metrics().bodyReadbacks,"stale generation reused");
    p.step({.output=Output::AdvanceOnly});
    p.step({.output=Output::DeviceOnly});
    check(p.bodyState(dynamicId)->position.y>first->position.y+.2f &&
          p.metrics().bodyReadbacks==1,"explicit query crossed reload");
    cfg.enableProfiling=false;
    p.reset(cfg);
    state=p.step({.posesOnly=true});
    check(!state.contacts.sampled && p.lastPublish().path==Path::None,"named publication needs profiling");
    p.step({.output=Output::AdvanceOnly});
    check(p.bodyState(dynamicId) && !p.metrics().bodyReadbacks,"disabled profiling counted a query");
    cfg.enableHand=true; p.reset(cfg); full({.target=cfg.handStart,.posesOnly=true});
    cfg.enableHand=false; cfg.enableProp=true; p.reset(cfg); full({.posesOnly=true});
    cfg.enableProp=false; cfg.enablePad=true; p.reset(cfg); full({.posesOnly=true});
    cfg.enablePad=false; cfg.backend=PhysicsBackend::Cpu; p.reset(cfg); full({.posesOnly=true});
}
void guard(Physics& p) {
    PhysicsConfig cfg;
    cfg.enableProfiling=true;
    p.reset(cfg);
    auto s=p.step({{},false,1,UINT32_MAX,0,{},Output::AdvanceOnly});
    check(s.output==Output::Interactive && s.contacts.sampled && s.gpu.buffer,"hand incorrectly skipped");
    cfg.enableHand=false;
    p.reset(cfg);
    s=p.step({{},false,1,0,0,{},Output::DeviceOnly});
    check(s.output==Output::Interactive && s.contacts.sampled,"explicit contact cap ignored");
    s=p.step({{},false,1,UINT32_MAX,0,{},Output::AdvanceOnly});
    check(s.output==Output::AdvanceOnly && !s.gpu.buffer,"stale test did not defer");
    const auto now=s.tick;
    s=p.step({{},false,2,UINT32_MAX,s.generation+1,{},Output::DeviceOnly});
    check(s.tick==now && s.gpu.slot==2 && s.gpu.buffer && !s.contacts.sampled &&
          s.output==Output::DeviceOnly && p.metrics().rejectedCommands==1,"stale command advanced world");
    const BodyLoad bad{noBody,{.12f,0,0},{}};
    s=p.step({{},false,1,UINT32_MAX,s.generation,std::span(&bad,1u),Output::AdvanceOnly});
    check(s.tick==now && s.gpu.slot==1 && s.gpu.buffer && !s.contacts.sampled &&
          s.output==Output::DeviceOnly && p.metrics().rejectedCommands==2,"unknown load advanced world");
    // The first force after reset must affect that fixed tick, including
    // when the display reuses it without requesting another simulation.
    cfg.enableTable=false;
    cfg.propStart.y=1.35f;
    const BodyLoad pulse{propBody,{1,0,0},{0,0,.006f}};
    const auto batch=std::span(&pulse,1u);
    for (auto requested:{Output::AdvanceOnly,Output::DeviceOnly}) {
        const auto old=s.generation;
        p.reset(cfg);
        s=p.publish(1);
        check(s.tick==0 && s.generation!=old && s.output==Output::Interactive &&
              s.gpu.slot==1 && s.contacts.sampled && p.metrics().steps==0,"bad reload publication");
        s=p.step({{},false,2,UINT32_MAX,old,batch,requested});
        check(!s.tick && s.output==Output::Interactive && p.metrics().rejectedCommands==1,
              "stale load crossed reload");
        s=p.step({{},false,1,UINT32_MAX,s.generation,batch,requested});
        check(s.output==requested && s.tick==1 && !s.contacts.sampled &&
              p.lastPublish().hostBytes==4 && !p.lastPublish().contactBytes,
              "first load forced host publication");
        const auto b=p.bodyState(propBody);
        check(b && b->linearVelocity.x>.01f && b->angularVelocity.z>.01f,
              "first load did not reach the solver");
        s=p.publish(2);
        check(s.output==Output::DeviceOnly && s.tick==1 && s.gpu.slot==2 &&
              s.gpu.buffer && !s.contacts.sampled && !p.lastPublish().hostBytes,
              "zero-step load repeated or dropped");
        const auto again=p.bodyState(propBody);
        check(bool(again),"body missing after repeated publication");
        checkPoint(b->linearVelocity,again->linearVelocity,"zero-step load replayed");
        s=p.step({{},false,0,UINT32_MAX,s.generation,batch,Output::Interactive});
        check(s.output==Output::Interactive && s.contacts.sampled && s.tick==2 &&
              p.lastPublish().hostBytes==180 && s.prop.linearVelocity.x>b->linearVelocity.x,
              "switch to interactive did not restore synchronous contract");
        s=p.step({{},false,1,UINT32_MAX,s.generation,batch,requested});
        check(s.tick==3 && s.output==requested,"switch back to deferred or device failed");
        // Reset immediately, possibly with an outstanding visual publication.
    }
    cfg.backend=PhysicsBackend::Cpu;
    p.reset(cfg);
    s=p.step({{},false,1,UINT32_MAX,0,{},Output::DeviceOnly});
    check(s.output==Output::Interactive && s.contacts.sampled,"CPU incorrectly skipped");
}
} // namespace

int main(int argc,char** argv) try {
    using namespace studio_test;
    setvbuf(stdout,nullptr,_IONBF,0);
    bool validation=false,profile=true,bench=false,draw=false,loads=false;
    uint32_t rounds=1;
    FILE* csv=nullptr;
    std::string mode="all";
    for (int i=1;i<argc;i++) {
        if (!std::strcmp(argv[i],"--validation")) validation=true;
        else if (!std::strcmp(argv[i],"--bench")) bench=true;
        else if (!std::strcmp(argv[i],"--draw")) draw=true;
        else if (!std::strcmp(argv[i],"--loads")) loads=true;
        else if (!std::strcmp(argv[i],"--repeat") && i+1<argc) {
            const auto* value=argv[++i];
            const auto* end=value+std::strlen(value);
            const auto parsed=std::from_chars(value,end,rounds);
            check(parsed.ec==std::errc{} && parsed.ptr==end && rounds,"invalid repetition count");
        }
        else if (!std::strcmp(argv[i],"--no-profile")) profile=false;
        else if (!std::strcmp(argv[i],"--mode") && i+1<argc) mode=argv[++i];
        else if (!std::strcmp(argv[i],"--csv") && i+1<argc) {
            check(fopen_s(&csv,argv[++i],"wb")==0,"cannot open CSV");
            std::fputs("mode,path,tick,slot,output,sampled,submits,solve_submits,publish_submits,host_waits,sdk_waits,pose_B,contact_B,snapshot_B,host_B,elapsed_ms,solve_ms,publish_ms,round,profile,loaded\n",csv);
        } else throw std::runtime_error("usage: studio_visual_check [--mode name] [--csv path] [--bench] [--no-profile] [--validation] [--draw] [--loads] [--repeat N]");
    }
    bool ran=false;
    {
        TestDevice device;
        device.init(validation);
        Physics p(device.borrowed);
        Download copy(device.borrowed); copy.init();
        PublicationDraw probe(device.borrowed);
        if (draw) probe.init();
        const uint32_t steps=bench ? 192 : 72;
        for (const char* label:{"rigids","prop","fluid","pad","both","mixed"}) {
            const bool loadable=mode=="loaded" && (!std::strcmp(label,"rigids") ||
                                !std::strcmp(label,"prop") || !std::strcmp(label,"mixed"));
            if (mode!="all" && mode!=label && !loadable && !(mode=="quick" &&
                (!std::strcmp(label,"both") || !std::strcmp(label,"mixed")))) continue;
            ran=true;
            auto cfg=scene(label,profile);
            Run r{p,copy,cfg,label,std::vector<Reference>(steps+1),csv,steps,bench,loads,draw ? &probe : nullptr};
            constexpr Output paths[]={Output::Interactive,Output::DeviceOnly,Output::AdvanceOnly};
            // Every third round places each path first, second and last.
            for (uint32_t round=0;round<rounds;round++)
                for (uint32_t i=0;i<3;i++) r.exercise(paths[(round%3+i)%3],round);
        }
        if (!bench) namedBodies(p,copy,draw ? &probe : nullptr);
        guard(p);
    }
    if (csv) fclose(csv);
    check(ran,"unknown mode");
    check(!validationErrors && !validationWarnings,"debug callback diagnostics");
    std::puts("PASS device-only publication");
    return 0;
} catch(const std::exception& e) {
    std::fprintf(stderr,"FAIL %s\n",e.what());
    return 1;
}
