#include "../physics/PublicationDraw.hpp"
#include <glm/geometric.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>

namespace {
using namespace studio_test;
constexpr uint32_t payload=81,head=82,stirrer=83;
constexpr float dt=1.f/120.f;
struct Blend {float u,v;};
Blend smooth(float t,float begin,float end) {
    const float k=std::clamp((t-begin)/(end-begin),0.f,1.f);
    return {k*k*(3.f-2.f*k),6.f*k*(1.f-k)/(end-begin)};
}
float manipulated(Physics& p,PhysicsBackend backend,bool opposing,FILE* csv) {
    PhysicsConfig cfg;
    cfg.backend=backend;
    cfg.enableTable=false;
    cfg.enableProp=false;
    const glm::vec3 initial{0,1.35f,.38f};
    cfg.handStart=initial+glm::vec3(0,.09f,0);
    cfg.bodies={{.id=payload,.shape=BodyShape::Sphere,.position=initial,.radius=.054f,.mass=.18f}};
    p.reset(cfg);
    BodyDrive target{payload,initial};
    target.frequencyHz=5.5f;target.maxForce=5.f;
    size_t grabs=0,drops=0;
    float peak=0,handLoad=0,rest=0,settled=0;
    const char* path=backend==PhysicsBackend::Cpu?"cpu":"gpu";
    for (uint32_t i=1;i<=180;i++) {
        const float t=float(i)*dt;
        auto lift=smooth(t,.16f,.48f);
        auto position=cfg.handStart+glm::vec3(.19f,.235f,0)*lift.u;
        PhysicsInput in;
        in.target=position;in.frameSlot=i%3;
        in.grip=t>=.10f && t<.72f;
        // Keep the paired control identical through acquisition. During
        // the hold, only the test case opposes hand motion with a spring.
        if (opposing || t<.16f || !in.grip) in.drives=std::span(&target,1u);
        auto s=p.step(in);
        auto b=p.bodyState(payload).value();
        check(s.contacts.valid && s.contacts.sampled,"missing grip feedback");
        grabs+=s.justGrabbed;drops+=s.justReleased;
        if(s.grabbed) check(s.grabbedId==payload,"wrong driven body held");
        if(t>.55f && t<.69f) {
            peak=std::max(peak,b.position.x-initial.x);
            handLoad=std::max(handLoad,position.x-s.hand.position.x);
        }
        if(t<.10f) rest=b.position.y;
        if(t>1.38f) settled=std::max(settled,std::abs(b.position.x-initial.x));
        if(csv) std::fprintf(csv,"%s,%u,%u,%.6f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%u,%u,%u\n",
            path,unsigned(opposing),i,t,position.x,position.y,s.hand.position.x,s.hand.position.y,b.position.x,b.position.y,
            unsigned(s.grabbed),unsigned(s.justGrabbed),unsigned(s.justReleased));
    }
    std::printf("grip backend=%s opposing=%d grabbed=%zu released=%zu peak=%.5f load_gap=%.6f start_y=%.6f final_dx=%.7f\n",
       path,int(opposing),grabs,drops,peak,handLoad,rest,settled);
    check(grabs==1 && drops==1 && peak>.175f && settled<.002f,"grab, hold or recovery failed");
    const auto m=p.metrics();
    check(!m.rejectedCommands && !m.invalidContacts,"grip diagnostics");
    return handLoad;
}
glm::vec3 position(const std::vector<uint32_t>& words,size_t body) {
    const auto base=28+7*body+4;
    return {std::bit_cast<float>(words.at(base)),std::bit_cast<float>(words.at(base+1)),
            std::bit_cast<float>(words.at(base+2))};
}

struct Response {glm::vec3 probe;float mean{},center{};};
constexpr uint32_t length=216;
using Trace=std::array<Response,length>;
void press(Physics& p,PublicationDraw& draw,Trace& active,bool control,FILE* csv) {
    PhysicsConfig cfg;
    cfg.enableHand=cfg.enableProp=false;
    cfg.enablePad=cfg.enableFluid=true;
    cfg.enableProfiling=true;
    const glm::vec3 pad{cfg.padCenter.x,cfg.tableTop,cfg.padCenter.y};
    const glm::vec3 cup{cfg.fluidCenter.x,cfg.tableTop,cfg.fluidCenter.y};
    constexpr float half=.012f,toolRadius=.031f,probeRadius=.027f;
    cfg.bodies={
        {.id=payload,.position=pad+glm::vec3(0,.083f,0),.halfExtents={.046f,half,.043f},.mass=.04f},
        {.id=head,.shape=BodyShape::Sphere,.position=pad+glm::vec3(0,.2f,0),.radius=toolRadius,.mass=.06f},
        {.id=stirrer,.shape=BodyShape::Sphere,.position=cup+glm::vec3(0,.24f,0),.radius=probeRadius,.mass=.08f}
    };
    p.reset(cfg);
    std::array<BodyDrive,2> drives{{{head},{stirrer}}};
    drives[0].maxForce=3.2f; drives[1].maxForce=8.f;
    float y0=0,yMin=2,yMax=0,yEnd=0,freeEnd=0;
    float gap=0,block=0,waterDelta=0,padDelta=0,near=1,slip=0;
    uint32_t samples=0,inside=0;
    uint32_t escaped=0;
    for(uint32_t i=1;i<=length;i++) {
        float t=float(i)*dt;
        auto down=smooth(t,.24f,.68f),up=smooth(t,1.05f,1.46f);
        const float level=control ? 0.f : down.u-up.u,speed=control ? 0.f : down.v-up.v;
        drives[0].position=pad+glm::vec3(0,.2f-.154f*level,0);
        drives[0].linearVelocity={0,-.154f*speed,0};
        const float theta=8.f*t;
        const glm::vec3 side{.016f*std::sin(theta),-.16f,.016f*std::cos(theta)};
        const glm::vec3 tangent{.128f*std::cos(theta),0,-.128f*std::sin(theta)};
        drives[1].position=cup+glm::vec3(0,.24f,0)+level*side;
        drives[1].linearVelocity=level*tangent+speed*side;
        PhysicsInput in;
        in.frameSlot=i%3;in.output=PhysicsOutput::DeviceOnly;in.drives=drives;
        const auto s=p.step(in);
        const auto m=p.lastPublish();
        check(s.output==PhysicsOutput::DeviceOnly && !s.contacts.sampled && !m.hostBytes &&
              !m.contactBytes && m.snapshotBytes==8912 && m.publishSubmissions==1,
              "unexpected mixed publication");
        if (i%24==0) draw.verify(s,m);
        const auto rigid=draw.download.get(s.gpu);
        const auto points=draw.download.get(s.dynamics);
        check(!rigid.at(14) && points.size()==557,"invalid mixed draw");
        const auto free=position(rigid,0),tool=position(rigid,1),probe=position(rigid,2);
        const float y=points[71].y;
        auto& snapshot=active[i-1];
        const auto reference=control ? snapshot.probe : probe;
        const bool measuring=t>.78f && t<1.03f;
        float water=0,distance=1;
        for(uint32_t k=143;k<points.size();k++) {
            const auto a=points[k];
            const glm::vec3 point{a.x,a.y,a.z};
            check(std::isfinite(a.x+a.y+a.z),"nonfinite fluid point");
            water+=a.y;
            escaped+=(glm::length(glm::vec2(a.x-cup.x,a.z-cup.z))>.084f || a.y<cup.y+.012f);
            auto gapToProbe=glm::length(point-reference);
            distance=std::min(distance,gapToProbe);
            if (measuring && gapToProbe<probeRadius) ++inside;
        }
        water/=414.f;
        if(!control) snapshot={probe,water,y};
        if(t<.24f) y0=y;
        if(measuring) {
            yMin=std::min(yMin,y); yMax=std::max(yMax,y);
            near=std::min(near,distance);
            gap=std::max(gap,std::abs(tool.y-toolRadius-free.y-half));
            block=std::max(block,tool.y-drives[0].position.y);
            waterDelta+=snapshot.mean-water;
            padDelta+=y-snapshot.center;
            ++samples;
        }
        if(t>1.72f) {yEnd=y;freeEnd=free.y;}
        slip=std::max(slip,glm::length(glm::vec2(free.x-pad.x,free.z-pad.z)));
        if(csv) std::fprintf(csv,"%u,%u,%.6f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%u\n",
            unsigned(control),i,t,drives[0].position.y,tool.y,free.y,y,free.x,free.z,drives[1].position.y,probe.y,
            water,distance,escaped);
    }
    check(samples>0 && !escaped,"particles outside vessel");
    waterDelta/=float(samples);
    padDelta/=float(samples);
    std::printf("mixed control=%d y0=%.5f y_press=%.5f y_end=%.5f free_y=%.5f jitter=%.6f gap=%.6f block=%.6f slip=%.6f water=%.7f near=%.6f escaped=%u overlap=%.2f pad_delta=%.6f\n",
        int(control),y0,yMin,yEnd,freeEnd,yMax-yMin,gap,block,slip,waterDelta,near,escaped,
        float(inside)/float(samples),padDelta);
    if (control) {
        // The stationary control must leave particles where the moving
        // stirrer was, averaged over the same fixed ticks.
        check(inside>samples*6 && near<.01f && waterDelta>.00015f,
              "no measurable fluid displacement relative to control");
        check(padDelta>.004f,"press did not load membrane relative to control");
    } else {
        check(y0-yMin>.005f && yEnd-yMin>.005f && yMax-yMin<.001f && std::abs(yEnd-y0)<.002f,
              "membrane did not compress, settle or recover");
        check(gap<.002f && block>.025f && slip<.015f,"free plate missed the driven tool");
        check(!inside && near>probeRadius && near<probeRadius+.009f,"particles crossed driven probe");
    }
}
}

int main(int argc,char** argv) try {
    using namespace studio_test;
    setvbuf(stdout,nullptr,_IONBF,0);
    bool validation=false;
    FILE* grip=nullptr,*mixed=nullptr;
    for (int i=1;i<argc;i++) {
        if(!std::strcmp(argv[i],"--validation")) validation=true;
        else if(!std::strcmp(argv[i],"--grip") && i+1<argc) {
            check(!grip && fopen_s(&grip,argv[++i],"wb")==0,"cannot open grip CSV");
            std::fputs("path,opposing,tick,t,target_x,target_y,hand_x,hand_y,object_x,object_y,grip,enter,release\n",grip);
        } else if(!std::strcmp(argv[i],"--mixed") && i+1<argc) {
            check(!mixed && fopen_s(&mixed,argv[++i],"wb")==0,"cannot open mixed CSV");
            std::fputs("control,tick,t,target_y,tool_y,plate_y,center_y,plate_x,plate_z,goal_y,probe_y,mean_y,nearest,escaped\n",mixed);
        } else throw std::runtime_error("usage: studio_coupling_check [--validation] [--grip file] [--mixed file]");
    }
    {
        TestDevice device; device.init(validation);
        Physics p(device.borrowed);
        PublicationDraw draw(device.borrowed);draw.init();
        for(auto backend:{PhysicsBackend::Cpu,PhysicsBackend::VulkanDirect}) {
            auto idle=manipulated(p,backend,false,grip);
            auto active=manipulated(p,backend,true,grip);
            // This is a displacement, not the joint force or an impulse.
            const float difference=active-idle;
            std::printf("opposing_hand_lag_mm=%.5f\n",difference*1000.f);
            check(difference>.001f && difference<.0025f,"drive did not oppose the grabbing hand");
        }
        Trace trajectory;
        press(p,draw,trajectory,false,mixed);
        press(p,draw,trajectory,true,mixed);
        const auto m=p.metrics();
        check(!m.errors && !m.warnings && !m.rejectedCommands && !m.invalidContacts,"SDK diagnostics");
    }
    if(grip) fclose(grip);
    if(mixed) fclose(mixed);
    check(!validationErrors && !validationWarnings,"Vulkan diagnostics");
    std::puts("PASS coupled drives");
    return 0;
} catch(const std::exception& e) {
    std::fprintf(stderr,"FAIL %s\n",e.what());
    return 1;
}
