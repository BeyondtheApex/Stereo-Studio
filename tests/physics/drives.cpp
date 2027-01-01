#include "PublicationDraw.hpp"
#include <glm/geometric.hpp>
#include <array>
#include <bit>
#include <limits>
#include <numbers>
#include <glm/gtc/quaternion.hpp>

namespace {
using namespace studio_test;
using Output=PhysicsOutput;
using Backend=PhysicsBackend;
constexpr uint32_t actor=11;
constexpr glm::vec3 start{-.24f,1.42f,.38f};
constexpr glm::vec3 size{.04f,.05f,.03f};
PhysicsConfig scene(Backend backend,uint32_t rate=120,float mass=.4f) {
    PhysicsConfig c;
    c.backend=backend;
    c.enableHand=c.enableProp=c.enableTable=false;
    c.enableProfiling=backend==Backend::VulkanDirect;
    c.fixedDt=1.f/float(rate);
    c.bodies={{.id=actor,.position=start,.halfExtents=size,.mass=mass}};
    return c;
}
glm::vec4 rotateZ(float a) {return {0,0,std::sin(a*.5f),std::cos(a*.5f)};}
const char* tag(Backend b) {return b==Backend::VulkanDirect?"gpu":"cpu";}
PhysicsInput command(uint32_t slot,std::span<const BodyDrive> drives,Output output=Output::Interactive) {
    PhysicsInput input;
    input.frameSlot=slot;
    input.output=output;
    input.drives=drives;
    return input;
}
void caps(Physics& p,Backend backend,uint32_t rate,float mass) {
    auto cfg=scene(backend,rate,mass);
    p.reset(cfg);
    const auto first=p.bodyState(actor).value();
    BodyDrive goal{actor,start+glm::vec3(.8f,0,0),rotateZ(.8f)};
    goal.maxForce=2.f; goal.maxTorque=.012f;
    const auto batch=std::span(&goal,1u);
    p.step(command(1,batch));
    auto b=p.bodyState(actor).value();
    const auto inertia=mass*(size.x*size.x+size.y*size.y)/3.f;
    float f=mass*(b.linearVelocity.x-first.linearVelocity.x)*float(rate);
    float torque=inertia*(b.angularVelocity.z-first.angularVelocity.z)*float(rate);
    auto free=p.step(command(2,{}));
    auto after=p.bodyState(actor).value();
    std::printf("caps backend=%s rate=%u kg=%.3f force=%.6f torque=%.7f vx=%.5f wz=%.5f release_v=%.5f release_w=%.5f\n",
                tag(backend),rate,mass,f,torque,b.linearVelocity.x,b.angularVelocity.z,
                after.linearVelocity.x,after.angularVelocity.z);
    check(free.tick==2,"free tick");
    // Single-axis SLERP response includes cos(theta/2)/sqrt(3).
    const float expected=goal.maxTorque*std::cos(.4f)/std::numbers::sqrt3_v<float>;
    check(f>1.97f && f<2.01f && std::abs(torque-expected)<.0001f,
          "drive did not honor per-axis force or torque limits");
    check(after.linearVelocity.x>0 && after.angularVelocity.z>0 &&
          std::abs(after.linearVelocity.x-b.linearVelocity.x)<.002f &&
          std::abs(after.angularVelocity.z-b.angularVelocity.z)<.02f,
          "drive release applied another force or erased momentum");
}
void diagonal(Physics& p,Backend backend,uint32_t rate) {
    auto cfg=scene(backend,rate,.4f);
    cfg.bodies.front().shape=BodyShape::Sphere;
    cfg.bodies.front().radius=.055f;
    auto control=cfg.bodies.front();
    control.id+=1;control.position.z+=.5f;
    cfg.bodies.push_back(control);
    const auto& body=cfg.bodies.front();
    p.reset(cfg);
    const auto q=glm::angleAxis(.16f,glm::normalize(glm::vec3(1,1,-1)));
    BodyDrive d{actor,start+glm::vec3(.32f,.32f,-.32f),{q.x,q.y,q.z,q.w}};
    d.maxForce=2.f; d.maxTorque=.012f;
    p.step(command(1,std::span(&d,1u)));
    auto b=p.bodyState(actor).value();
    const float inertia=.4f*body.mass*body.radius*body.radius;
    // A free twin subtracts gravity AND implicit damping at this rate.
    const auto passive=p.bodyState(control.id).value();
    const float torque=inertia*glm::length(b.angularVelocity-passive.angularVelocity)*float(rate);
    auto f=body.mass*(b.linearVelocity-passive.linearVelocity)*float(rate);
    std::printf("diagonal backend=%s rate=%u force=[%.6f %.6f %.6f] torque_norm=%.7f\n",
                tag(backend),rate,f.x,f.y,f.z,torque);
    check(std::abs(f.x-d.maxForce)<.01f && std::abs(f.y-d.maxForce)<.01f &&
          std::abs(f.z+d.maxForce)<.01f && torque<d.maxTorque+.00001f && torque>.0118f,
          "combined torque or world-axis force cap failed");
}
void obstacle(Physics& p,Backend backend,uint32_t rate) {
    auto cfg=scene(backend,rate,.24f);
    cfg.bodies[0].shape=BodyShape::Sphere;
    cfg.bodies[0].radius=.04f;
    cfg.bodies.push_back({.id=77,.position={0,start.y,start.z},.halfExtents={.018f,.34f,.19f}});
    p.reset(cfg);
    BodyDrive target{actor,{.11f,start.y,start.z}};
    target.maxForce=25.f;
    const auto batch=std::span(&target,1u);
    float high=-1.f,low=1.f,peak=-1.f,settle=0;
    for (uint32_t i=1;i<=rate;i++) {
        if (i>rate/2) target.position=start;
        p.step(command(i%3,batch));
        auto b=p.bodyState(actor).value();
        peak=std::max(peak,b.position.x);
        if (i>rate/4 && i<=rate/2) {
            high=std::max(high,b.position.x);
            low=std::min(low,b.position.x);
        }
        if (i>rate*9/10) settle=std::max(settle,std::abs(b.position.x-start.x));
    }
    const float penetration=std::max(peak+.058f,0.f);
    std::printf("wall backend=%s rate=%u peak=%.6f penetration=%.6f jitter=%.7f recovery=%.7f\n",
                tag(backend),rate,peak,penetration,high-low,settle);
    check(peak>-.060f && penetration<.001f && high-low<.0008f,"drive crossed or vibrated against wall");
    check(settle<.001f,"wall release failed to recover");
}
void tracking(Physics& p,Backend backend,uint32_t rate,float mass,FILE* csv) {
    auto cfg=scene(backend,rate,mass);
    p.reset(cfg);
    BodyDrive d{actor,start};
    d.maxForce=20.f; d.maxTorque=.18f;
    const auto batch=std::span(&d,1u);
    const auto hitTick=rate*3/4;
    RigidState prev=p.bodyState(actor).value();
    float maxErr=0,maxTurn=0,maxStep=0,recovery=0,worst=0,steady=0,spin=0,maxAccel=0;
    for (uint32_t i=1;i<=rate*5/4;i++) {
        const float at=float(i)/float(rate);
        const float u=std::clamp(at*2.f,0.f,1.f);
        const float value=u*u*(3.f-2.f*u),velocity=12.f*u*(1.f-u);
        d.position=start+glm::vec3(.32f*value,0,0);
        d.linearVelocity={.32f*velocity,0,0};
        d.rotation=rotateZ(.72f*value);
        d.angularVelocity={0,0,.72f*velocity};
        auto input=command(i%3,batch);
        // Keep the disturbance impulse fixed as the sample rate changes.
        const BodyLoad pulse{actor,{.55f*float(rate),0,0},{0,0,.003f*float(rate)}};
        if (i==hitTick) input.loads=std::span(&pulse,1u);
        auto s=p.step(input);
        auto b=p.bodyState(actor).value();
        const float xErr=b.position.x-d.position.x;
        const float angle=2.f*std::atan2(b.rotation.z,b.rotation.w);
        const float aErr=angle-.72f*value;
        const float v=(b.position.x-prev.position.x)*float(rate);
        if (i<hitTick) {
            maxErr=std::max(maxErr,std::abs(xErr));
            maxTurn=std::max(maxTurn,std::abs(aErr));
            maxStep=std::max(maxStep,std::abs(v));
            maxAccel=std::max(maxAccel,std::abs(b.linearVelocity.x-prev.linearVelocity.x)*float(rate));
        } else {
            worst=std::max(worst,std::abs(xErr));
            if (std::abs(xErr)>.002f || std::abs(aErr)>.02f) recovery=at-.75f;
        }
        if (at>1.2f) {
            steady=std::max(steady,std::abs(xErr));
            spin=std::max(spin,std::abs(aErr));
        }
        if (csv) std::fprintf(csv,"%s,%u,%.4f,%llu,%.6f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%d\n",
           tag(backend),rate,mass,s.tick,at,d.position.x,b.position.x,b.linearVelocity.x,.72f*value,angle,
           b.angularVelocity.z,xErr,aErr,i==hitTick);
        prev=b;
    }
    std::printf("track backend=%s rate=%u kg=%.2f dx=%.6f angle=%.6f peak_mps=%.4f accel=%.4f kick_dx=%.6f recovery_s=%.4f rest_dx=%.7f rest_rad=%.7f\n",
        tag(backend),rate,mass,maxErr,maxTurn,maxStep,maxAccel,worst,recovery,steady,spin);
    check(maxErr<.005f && maxTurn<.012f && maxStep<1.08f && maxAccel<11.f,"target discontinuity");
    check(worst>.008f && recovery<.23f && steady<.0005f && spin<.001f,"disturbance or recovery missing");
}
void rotation(Physics& p,Backend backend) {
    auto cfg=scene(backend);
    const auto axis=glm::normalize(glm::vec3(.31f,.83f,-.61f));
    const auto initial=glm::angleAxis(.78f,glm::normalize(glm::vec3(.7f,-.2f,.15f)));
    cfg.bodies[0].rotation={initial.x,initial.y,initial.z,initial.w};
    p.reset(cfg);
    BodyDrive d{actor,start};
    d.maxTorque=.4f;
    float angleError=0,peak=0;
    for(uint32_t i=1;i<=90;i++) {
        const float at=float(i)/120.f;
        const auto q=glm::angleAxis(at,axis)*initial;
        d.rotation=glm::vec4(q.x,q.y,q.z,q.w)*(i>=40?-1.f:1.f);
        d.angularVelocity=axis;
        p.step(command(i%3,std::span(&d,1u)));
        const auto b=p.bodyState(actor).value();
        const auto r=b.rotation;
        const auto delta=q*glm::conjugate(glm::quat(r.w,r.x,r.y,r.z));
        const float error=2.f*std::atan2(glm::length(glm::vec3(delta.x,delta.y,delta.z)),std::abs(delta.w));
        angleError=std::max(angleError,error);
        peak=std::max(peak,glm::length(b.angularVelocity));
        if (i==1) check(glm::dot(b.angularVelocity,axis)>0,"positive angular rate moved backwards");
    }
    std::printf("rotation backend=%s noncommuting_error_rad=%.6f peak_radps=%.6f\n",tag(backend),angleError,peak);
    check(angleError<.025f && peak<1.6f,"multi-axis angular discontinuity or sign inversion");
}

void turns(Physics& p,Backend backend) {
    auto cfg=scene(backend);
    p.reset(cfg);
    BodyDrive target{actor,start};
    target.maxTorque=.24f;
    const auto batch=std::span(&target,1u);
    float worst=0,peakSpeed=0,minSpeed=100.f;
    for (uint32_t i=1;i<=120;i++) {
        constexpr float omega=2.f*std::numbers::pi_v<float>;
        target.rotation=rotateZ(omega*(float(i)/120.f));
        target.angularVelocity={0,0,omega};
        p.step(command(i%3,batch));
        auto b=p.bodyState(actor).value();
        const auto& q=b.rotation;
        const auto& goal=target.rotation;
        float error=2.f*std::atan2(std::abs(q.z*goal.w-q.w*goal.z),std::abs(q.w*goal.w+q.z*goal.z));
        if (i>=30) {
            worst=std::max(worst,error);
            peakSpeed=std::max(peakSpeed,b.angularVelocity.z);
            minSpeed=std::min(minSpeed,b.angularVelocity.z);
        }
    }
    std::printf("spin backend=%s theta=360 max_error=%.6f min_omega=%.5f peak_omega=%.5f\n",
                tag(backend),worst,minSpeed,peakSpeed);
    check(worst<.015f && minSpeed>6.2f && peakSpeed<6.45f,"animated turn interrupted at 180 degrees");
}
void halfTurn(Physics& p,Backend backend,uint32_t rate) {
    auto cfg=scene(backend,rate);
    std::array<BodyDrive,3> targets;
    for (uint32_t k=0;k<3;k++) {
        auto def=cfg.bodies.front();
        def.id+=k;def.position.z+=.2f*float(k);
        if (k) cfg.bodies.push_back(def);
        targets[k]={def.id,def.position,{0,0,k==1 ? -1.f:1.f,0}};
        targets[k].maxTorque=.24f;
    }
    p.reset(cfg);
    float err=0,maxTorque=0;
    std::array<float,3> velocity{};
    for (uint32_t i=1;i<=rate;i++) {
        // The first two use opposite encodings of the same target. The
        // third uses a negative initial rate to choose the other arc.
        targets[2].angularVelocity.z=i==1 ? -1.f : 0.f;
        p.step(command(i%3,targets));
        for (uint32_t k=0;k<3;k++) {
            auto b=p.bodyState(actor+k).value();
            if (i==1) check((k==2 ? -1.f : 1.f)*b.angularVelocity.z>.01f,"half turn stalled or took wrong arc");
            const float inertia=cfg.bodies[k].mass*(size.x*size.x+size.y*size.y)/3.f;
            float freeSpin=velocity[k]*(1.f-.45f/float(rate));
            const float torque=inertia*std::abs(b.angularVelocity.z-freeSpin)*float(rate);
            maxTorque=std::max(maxTorque,torque);
            velocity[k]=b.angularVelocity.z;
            if (i==rate) err=std::max(err,2.f*std::atan2(std::abs(b.rotation.w),std::abs(b.rotation.z)));
        }
        check(std::abs(velocity[0]-velocity[1])<.001f,"q and -q chose different half-turn paths");
    }
    std::printf("half_turn backend=%s rate=%u max_torque=%.5f final_rad=%.6f\n",tag(backend),rate,maxTorque,err);
    check(maxTorque<.2401f && err<.01f,"instant half-turn did not settle within torque cap");
}

void response(Physics& p,Backend backend) {
    auto cfg=scene(backend,120,.1f);
    for (uint32_t i=1;i<4;i++) {
        auto b=cfg.bodies.front();
        b.id+=i;
        b.mass=.4f;
        b.position.z+=float(i)*.25f;
        cfg.bodies.push_back(b);
    }
    p.reset(cfg);
    std::array<BodyDrive,4> goals;
    for (uint32_t i=0;i<4;i++) {
        auto& g=goals[i];
        g.id=actor+i;g.position=cfg.bodies[i].position;
        g.position.x+=.085f;
        g.maxForce=250.f;
        g.frequencyHz=i==2 ? 8.f : 4.f;
        g.dampingRatio=i==3 ? .2f : 1.f;
    }
    float massError=0,overshoot=0,crit=0,speedup=0;
    for (uint32_t i=1;i<=72;i++) {
        p.step(command(i%3,goals));
        float x[4]{};
        for(uint32_t k=0;k<4;k++) x[k]=p.bodyState(actor+k)->position.x-goals[0].position.x;
        massError=std::max(massError,std::abs(x[0]-x[1]));
        overshoot=std::max(overshoot,x[3]);
        crit=std::max(crit,x[1]);
        if(i==8) speedup=x[2]-x[1];
    }
    std::printf("response backend=%s mass_error=%.7f underdamped=%.6f critical=%.6f speedup=%.6f\n",
        tag(backend),massError,overshoot,crit,speedup);
    check(massError<.0002f && overshoot>.015f && crit<.001f && speedup>.01f,"response coefficients ignored");
}

void guard(Physics& p,Backend backend) {
    auto cfg=scene(backend);
    cfg.enableProp=true;
    cfg.propStart={.35f,1.46f,.3f};
    cfg.bodies.push_back({.id=12,.position={0,.2f,0}});
    p.reset(cfg);
    BodyDrive a{actor,{-.13f,start.y,start.z}};
    BodyDrive b{propBody,{.12f,start.y,start.z}};
    std::array<BodyDrive,2> targets={a,b};
    auto s=p.step(command(0,targets));
    auto first=p.bodyState(actor).value();
    check(first.linearVelocity.x>0 && s.prop.linearVelocity.x<0,"two drives not applied independently");
    auto again=p.publish(1);
    check(again.tick==s.tick && glm::length(again.prop.position-s.prop.position)<1.e-6f,"drive advanced on publish");
    uint64_t rejects=0;
    const BodyLoad unexpected{actor,{-32.f,0,0},{}};
    auto reject=[&](BodyDrive bad) {
        auto rejected=targets;
        rejected[1]=bad;
        auto in=command(2,rejected);
        in.loads=std::span(&unexpected,1u);
        auto state=p.step(in);
        check(state.tick==1 && p.metrics().rejectedCommands==++rejects,"invalid drive accepted");
    };
    reject(a);
    auto bad=b;bad.id=12;reject(bad);
    bad=b;bad.id=noBody;reject(bad);
    bad=b;bad.frequencyHz=-1;reject(bad);
    bad=b;bad.dampingRatio=-.01f;reject(bad);
    bad=b;bad.rotation={0,0,0,0};reject(bad);
    bad=b;bad.maxForce=0;reject(bad);
    bad=b;bad.maxTorque=-1;reject(bad);
    bad=b;bad.linearVelocity.x=std::numeric_limits<float>::infinity();reject(bad);
    bad=b;bad.angularVelocity.y=std::numeric_limits<float>::quiet_NaN();reject(bad);
    const BodyLoad invalid{12,{1,0,0},{}};
    auto invalidBatch=command(1,targets);
    invalidBatch.loads=std::span(&invalid,1u);
    check(p.step(invalidBatch).tick==1 && p.metrics().rejectedCommands==++rejects,"invalid load changed drives");
    auto next=p.step(command(2,std::span(&b,1u)));
    check(next.tick==2 && next.prop.linearVelocity.x<s.prop.linearVelocity.x,"retained drive lost");
    check(std::abs(p.bodyState(actor)->linearVelocity.x-first.linearVelocity.x)<.002f,
          "invalid batch applied a force or omitted drive survived");
    auto one=command(0,targets);
    one.generation=s.generation;
    p.reset(cfg);
    check(p.step(one).tick==0 && p.metrics().rejectedCommands==1,"old drive reference survived reset");
    auto reset=p.step(command(1,{}));
    check(reset.tick==1 && std::abs(reset.prop.linearVelocity.x)<.00001f &&
          std::abs(p.bodyState(actor)->linearVelocity.x)<.00001f,"stale drive moved new bodies");
    // Enable one channel at a time on a live constraint. There must be no
    // leftover lock or spring when its strength is set to zero.
    b.maxForce=0;b.maxTorque=.05f;b.rotation=rotateZ(.5f);
    auto torque=p.step(command(2,std::span(&b,1u)));
    check(std::abs(torque.prop.linearVelocity.x)<.00001f && torque.prop.angularVelocity.z>0,
          "angular-only drive moved translation");
    b.maxForce=8.f;b.maxTorque=0;
    auto linear=p.step(command(0,std::span(&b,1u)));
    check(linear.prop.linearVelocity.x<0 && linear.prop.angularVelocity.z>0 &&
          linear.prop.angularVelocity.z<=torque.prop.angularVelocity.z,"disabled angular drive stayed active");
}

struct Publication {
    Physics& p;
    PublicationDraw& draw;
    FILE* perf{};
    bool profile{};
    uint32_t count{};
    uint32_t steps{};
    std::vector<glm::vec3> last;
    uint32_t round{};
    void run(Output output, bool enabled=true) {
        const char* path=!enabled ? "free" : output==Output::Interactive ? "full" :
                         output==Output::DeviceOnly ? "device" : "grouped";
        if (output==Output::Interactive) last.clear();
        auto cfg=scene(Backend::VulkanDirect);
        cfg.enableProfiling=profile;
        cfg.bodies.clear();
        std::vector<BodyDrive> drives;
        for (uint32_t i=0;i<count;i++) {
            const auto pos=glm::vec3(-.6f+float(i%8)*.17f,1.35f,-.28f+float(i/8)*.17f);
            cfg.bodies.push_back({.id=actor+i,.position=pos,.halfExtents=size,.mass=.19f});
            if (enabled) {
                auto& d=drives.emplace_back();
                d.id=actor+i;d.maxTorque=.15f;
            }
        }
        p.reset(cfg);
        auto first=p.publish(2);
        check(first.tick==0 && first.output==Output::Interactive,"missing initial state");
        std::vector<double> times;
        uint64_t hostBytes=0,submits=0,waits=0;
        auto s=first;
        for (uint32_t i=1;i<=steps;i++) {
            const float t=float(i)*cfg.fixedDt;
            for (uint32_t k=0;k<drives.size();k++) {
                auto& d=drives[k];
                const float theta=t*4.f+.21f*float(k);
                const float x=std::sin(theta),v=std::cos(theta);
                d.position=cfg.bodies[k].position+glm::vec3(0,.062f*x,0);
                d.rotation=rotateZ(.44f*x);
                d.linearVelocity={0,.248f*v,0};d.angularVelocity={0,0,1.76f*v};
            }
            auto mode=output==Output::AdvanceOnly && i%3==0 ? Output::DeviceOnly : output;
            auto in=command(((i-1)/3)%3,drives,mode);
            in.generation=first.generation;
            const auto before=Clock::now();
            s=p.step(in);
            const auto ms=std::chrono::duration<double,std::milli>(Clock::now()-before).count();
            const auto& m=p.lastPublish();
            check(s.tick==i && s.output==mode && s.gpu.slot==in.frameSlot,"wrong drive output");
            if (profile && mode!=Output::Interactive) {
                check(!s.contacts.sampled && !m.hostBytes && !m.contactBytes &&
                      m.publishSubmissions==(mode==Output::DeviceOnly ? 1u : 0u),
                      "drive forced a synchronous pose or contact request");
            }
            if (i>12) {
                times.push_back(ms);
                hostBytes+=m.hostBytes; submits+=m.publishSubmissions; waits+=m.hostWaits;
            }
            if (perf) std::fprintf(perf,"%u,%s,%u,%u,%u,%u,%u,%u,%llu,%llu,%.7f,%u\n",count,path,i,
                unsigned(profile),m.queueSubmissions,m.solveSubmissions,m.publishSubmissions,m.hostWaits,
                m.hostBytes,m.contactBytes,ms,round);
        }
        check(s.gpu.bodyCount==count && s.gpu.deviceSolved,"missing graphics transforms");
        // First consumer is the draw. No bodyState request, transfer or
        // forced queue idle before graphics observes the solver's poses.
        draw.verify(s,p.lastPublish());
        const auto words=draw.download.get(s.gpu);
        check(words.at(14)==0,"Direct pose status failed");
        for (uint32_t i=0;i<count;i++) {
            const auto offset=28+7*i+4;
            const glm::vec3 pos{std::bit_cast<float>(words.at(offset)),
                                std::bit_cast<float>(words.at(offset+1)),
                                std::bit_cast<float>(words.at(offset+2))};
            if (!enabled) continue;
            check(glm::length(pos-drives[i].position)<.012f,"animated pose unavailable at draw");
            if (output==Output::Interactive) last.push_back(pos);
            else check(glm::length(pos-last.at(i))<.0005f,"frame grouping changed driven pose");
        }
        const auto m=p.metrics();
        check(!m.rejectedCommands && !m.invalidContacts && !m.errors && !m.warnings,"drive diagnostics");
        std::printf("publish count=%u path=%s profile=%u round=%u n=%zu p50_ms=%.5f p95_ms=%.5f",
            count,path,unsigned(profile),round,times.size(),quantile(times,.5),quantile(times,.95));
        if (profile) {
            const double n=double(times.size());
            std::printf(" submit=%.3f waits=%.3f host_B=%.3f",submits/n,waits/n,hostBytes/n);
        }
        std::puts("");
    }
};
} // namespace

int main(int argc,char** argv) try {
    using namespace studio_test;
    setvbuf(stdout,nullptr,_IONBF,0);
    bool validation=false,bench=false,profile=true;
    FILE* csv=nullptr;
    FILE* perf=nullptr;
    for (int i=1;i<argc;i++) {
        if (!std::strcmp(argv[i],"--validation")) validation=true;
        else if (!std::strcmp(argv[i],"--bench")) bench=true;
        else if (!std::strcmp(argv[i],"--no-profile")) profile=false;
        else if (!std::strcmp(argv[i],"--csv") && i+1<argc) {
            check(!csv && fopen_s(&csv,argv[++i],"wb")==0,"cannot open drive CSV");
            std::fputs("backend,rate,kg,tick,time,target_x,x,vx,target_rad,rad,omega,dx,angle_error,impulse\n",csv);
        } else if (!std::strcmp(argv[i],"--perf") && i+1<argc) {
            check(!perf && fopen_s(&perf,argv[++i],"wb")==0,"cannot open drive perf CSV");
            std::fputs("count,path,tick,profile,submits,solve_submits,publish_submits,host_waits,host_B,contact_B,elapsed_ms,round\n",perf);
        } else throw std::runtime_error("usage: studio_drives_check [--validation] [--bench] [--no-profile] [--csv file] [--perf file]");
    }
    {
        TestDevice d; d.init(validation);
        Physics p(d.borrowed);
        if (!bench) {
            for (auto backend:{Backend::Cpu,Backend::VulkanDirect}) {
                guard(p,backend);
                rotation(p,backend);
                turns(p,backend);
                response(p,backend);
                for (auto rate:{60u,120u,240u}) {
                    for (auto mass:{.1f,.4f}) caps(p,backend,rate,mass);
                    diagonal(p,backend,rate);
                    halfTurn(p,backend,rate);
                    obstacle(p,backend,rate);
                    tracking(p,backend,rate,.4f,csv);
                }
            }
        }
        PublicationDraw draw(d.borrowed);
        draw.init();
        for (auto count:{1u,8u,32u}) {
            if (!bench && count!=8) continue;
            Publication view{p,draw,perf,profile,count,bench ? 192u : 72u,{}};
            if (bench) view.run(Output::DeviceOnly,false);
            constexpr Output paths[]={Output::Interactive,Output::DeviceOnly,Output::AdvanceOnly};
            for (view.round=0;view.round<(bench?3u:1u);view.round++)
                for (unsigned i=0;i<3;i++) view.run(paths[(view.round+i)%3]);
        }
        const auto m=p.metrics();
        check(!m.errors && !m.warnings,"drive SDK diagnostics");
    }
    if (csv) fclose(csv);
    if (perf) fclose(perf);
    check(!validationErrors && !validationWarnings,"validation callback diagnostics");
    std::puts("PASS animation drives");
    return 0;
} catch(const std::exception& e) {
    std::fprintf(stderr,"FAIL %s\n",e.what());
    return 1;
}
