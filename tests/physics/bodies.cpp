#include "Download.hpp"
#include "physics/BodySupport.hpp"
#include <array>
#include <bit>
#include <glm/geometric.hpp>

namespace {
using namespace studio_test;
constexpr float pi=3.14159265f;
glm::vec4 yaw(float theta) {return {0.f,std::sin(theta*.5f),0.f,std::cos(theta*.5f)};}
void verifyPose(const std::vector<uint32_t>& raw,size_t offset,const RigidState& body) {
    const std::array<float,7> expected{body.rotation.x,body.rotation.y,body.rotation.z,body.rotation.w,
                                       body.position.x,body.position.y,body.position.z};
    for (size_t i=0;i<expected.size();i++) {
        const float got=std::bit_cast<float>(raw.at(offset/4+i));
        check(std::abs(got-expected[i])<1.e-6f,"published transform differs from solved body");
    }
}

struct SceneCase {
    Physics& p;
    Download& copy;
    PhysicsConfig cfg{};
    glm::vec3 previous{};
    FILE* csv{};
    const char* backend{};
    unsigned phase{};
    bool verbose=false;
    std::vector<double> steps,solve,read;
    glm::vec3 peak{};
    uint32_t touched=noBody;
    BodySupport response;
    SupportOutput torso;
    RigidState body(uint32_t id) const {
        const auto b=p.bodyState(id);
        check(b.has_value(),"missing authored body");
        return *b;
    }
    void checkGpu(const PhysicsState& s) {
        auto words=copy.get(s.gpu);
        check(words.at(56/4)==0,"bad Direct status");
        verifyPose(words,0,s.hand);
        verifyPose(words,28,s.prop);
        uint32_t count=0;
        for (const auto& b:cfg.bodies) {
            if (b.mass==0) continue;
            verifyPose(words,112+28*count,body(b.id));
            ++count;
        }
        check(count==s.gpu.bodyCount,"dynamic array size mismatch");
    }
    PhysicsState move(glm::vec3 target,int n,bool grip=false) {
        ++phase;
        peak={};
        touched=noBody;
        for (int j=1;j<=n;j++) {
            float a=float(j)/n;
            a=a*a*(3.f-2.f*a);
            const auto slot=uint32_t((p.state().tick+1)%cfg.frameSlots);
            auto s=p.step({previous+a*(target-previous),grip,slot});
            const auto& c=s.contacts;
            check(c.valid,"unexpected unknown sample");
            SupportInput posture;
            posture.left.position={.11f,0,0};
            posture.right.position={-.11f,0,0};
            SupportLoad contact{s.hand.position,{},c.handImpulse};
            if (glm::length(c.handImpulse)>0) posture.loads=std::span(&contact,1u);
            torso=response.step(cfg.fixedDt,posture);
            auto metrics=p.metrics();
            if (s.tick>32) {
                steps.push_back(metrics.lastStepMs);
                solve.push_back(metrics.lastSolveMs);
                read.push_back(metrics.lastReadMs);
            }
            const auto box=body(26);
            const auto sphere=body(81);
            if (glm::length(c.handImpulse)>glm::length(peak)) {
                peak=c.handImpulse;
                touched=c.bodyId;
            }
            if (csv) std::fprintf(csv,"%s,%u,%llu,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%u,%u,%.6f,%.6f,%.6f,%.6f,%.6f\n",
                backend,phase,s.tick,s.hand.position.x,s.hand.position.y,s.hand.position.z,
                box.position.x,box.position.y,box.position.z,sphere.position.x,sphere.position.y,sphere.position.z,
                s.grabbedId,c.bodyId,c.handImpulse.x,c.handImpulse.y,c.handImpulse.z,metrics.lastSolveMs,metrics.lastReadMs);
            if (j==n) {
                checkGpu(s);
                const auto same=p.publish((s.gpu.slot+1)%cfg.frameSlots);
                check(same.tick==s.tick,"snapshot advanced simulation");
                checkGpu(same);
                if (verbose) std::printf("%s step=%llu stage=%u h=(%.3f,%.3f,%.3f) box=(%.3f,%.3f,%.3f) sphere=(%.3f,%.3f,%.3f) grasp=%u peak=(%.3f %.3f %.3f) hit=%u\n",
                    backend,s.tick,phase,s.hand.position.x,s.hand.position.y,s.hand.position.z,
                    box.position.x,box.position.y,box.position.z,sphere.position.x,sphere.position.y,sphere.position.z,
                    s.grabbedId,peak.x,peak.y,peak.z,touched);
            }
        }
        previous=target;
        return p.state();
    }

    void run(bool profile) {
        cfg.backend=p.state().gpu.deviceSolved ? PhysicsBackend::VulkanDirect : PhysicsBackend::Cpu;
        cfg.enableProfiling=profile;
        cfg.enableProp=cfg.enableTable=cfg.enableHand=false;
        p.reset(cfg);
        check(!p.bodyState(propBody) && !p.bodyState(noBody),"disabled body was discoverable");
        auto empty=p.step({{0,.5f,0},true,1});
        check(!empty.grabbed && !empty.contacts.pairCount && empty.contacts.valid,"inactive scene still interacting");
        checkGpu(empty);
        cfg.bodies={
            {17,BodyShape::Box,{.02f,.552f,.37f},yaw(.13f),{.35f,.025f,.23f}},
            {26,BodyShape::Box,{-.11f,.623f,.29f},yaw(-.43f),{.045f,.045f,.032f},.05f,.3f},
            {92,BodyShape::Box,{.268f,.701f,.39f},yaw(.1f),{.0125f,.126f,.21f}},
            {81,BodyShape::Sphere,{.01f,.628f,.49f},yaw(pi*.125f),{},.05f,.2f,false}
        };
        // A force and torque apply for one tick only. Two script sources
        // target the same body; PhysX receives one accumulated command.
        cfg.bodies.back().position.y=1.45f;
        p.reset(cfg);
        const auto before=p.state();
        const auto saved=copy.get(before.gpu);
        const BodyLoad inputs[]={{81,{2,0,0},{0,.012f,0}},{81,{4,0,0},{0,.012f,0}}};
        auto applied=p.step({cfg.handStart,false,1,UINT32_MAX,before.generation,inputs});
        const auto a=body(81);
        auto next=p.step({cfg.handStart,false,2});
        const auto b=body(81);
        if (verbose) std::printf("%s loads vx=%.6f next=%.6f wy=%.6f next=%.6f\n",
                               backend,a.linearVelocity.x,b.linearVelocity.x,a.angularVelocity.y,b.angularVelocity.y);
        check(a.linearVelocity.x>.22f && a.linearVelocity.x<.27f &&
              a.angularVelocity.y>.85f && a.angularVelocity.y<1.1f,"force or torque integration failed");
        check(std::abs(b.linearVelocity.x-a.linearVelocity.x)<.01f &&
              std::abs(b.angularVelocity.y-a.angularVelocity.y)<.02f,"load persisted beyond one step");
        check(copy.get(before.gpu)==saved,"old pose slot was overwritten");
        checkGpu(next);
        const BodyLoad bad[]={{81,{2,0,0},{}},{17,{4,0,0},{}}};
        auto rejected=p.step({cfg.handStart,false,1,UINT32_MAX,0,bad});
        check(p.metrics().rejectedCommands==1 && rejected.tick==next.tick,"invalid force applied partially");
        p.step({cfg.handStart,false,1});
        check(std::abs(body(81).linearVelocity.x-b.linearVelocity.x)<.01f,"late partial application of rejected load");
        configChecks();
        cfg.enableHand=true;
        cfg.bodies.back().position.y=.628f;
        cfg.handStart={-.11f,.85f,.29f};
        p.reset(cfg);
        checkGpu(p.state());
        previous=cfg.handStart;
        move(previous,48);
        const auto rest=body(26);
        check(rest.position.y>.61f && rest.position.y<.63f && std::abs(rest.rotation.y)>.15f,
              "box did not keep its orientation on the authored platform");
        auto grabbed=move({-.11f,.706f,.29f},40,true);
        check(grabbed.grabbed && grabbed.grabbedId==26,"rotated box pickup failed");
        move({-.11f,.94f,.29f},44,true);
        check(body(26).position.y>.81f,"gripped body did not follow");
        auto released=move({-.11f,.96f,.29f},1);
        check(released.justReleased && released.grabbedId==noBody,"custom body release failed");
        move({-.14f,.88f,.49f},42);
        move({-.14f,.626f,.49f},44);
        auto pushed=move({.105f,.626f,.49f},56,true);
        check(!pushed.grabbed && body(81).position.x>.12f && touched==81 && peak.x<-.002f,
              "sphere did not push back or non-grabbable object latched");
        move({.105f,.779f,.33f},44);
        auto wall=move({.31f,.76f,.33f},48);
        check(wall.hand.position.x<.226f && peak.x<-.01f && touched==92,"rotated wall did not block hand");
        const auto wallResponse=torso.pelvisOffset.x;
        check(wallResponse<-.001f,"solver reaction was not transferred to the torso");
        move({.08f,.76f,.24f},48);
        auto tray=move({.08f,.51f,.24f},46);
        check(tray.hand.position.y>.61f && peak.y>.01f && touched==17 && !tray.contacts.handTable,
              "platform reaction axis, ID or default table mask incorrect");
        std::printf("support=%s wall_dx=%.6f tray_dy=%.6f\n",backend,wallResponse,torso.pelvisOffset.y);
        check(torso.pelvisOffset.y>.001f,"upward contact did not alter body support");
        auto unknown=p.step({previous,false,1,0});
        check(!unknown.contacts.valid && unknown.contacts.bodyId==noBody && glm::length(unknown.contacts.handImpulse)==0,
              "failed contact stream leaked a reaction");
        auto m=p.metrics();
        std::printf("timing=%s bodies=4 samples=%zu solve_p50_ms=%.4f read_p50_ms=%.4f total_p50_ms=%.4f total_p95_ms=%.4f total_p99_ms=%.4f sdk_submits=%llu gpu_us=%llu wait_us=%llu\n",
            backend,steps.size(),quantile(solve,.5),quantile(read,.5),quantile(steps,.5),quantile(steps,.95),
            quantile(steps,.99),m.sdkSubmissions,m.sdkGpuNanoseconds/1000,m.sdkWaitNanoseconds/1000);
        check(!m.errors && !m.warnings,"unexpected SDK diagnostics");
        std::printf("PASS %s disabled rig, rotated shapes, force, torque, grip, push, reaction, slots, reset\n",backend);
    }
    void configChecks() {
        const auto tick=p.state().tick;
        const auto gen=p.state().generation;
        for (unsigned i=0;i<4;i++) {
            auto bad=cfg;
            if (i==0) bad.bodies[0].id=bad.bodies[1].id;
            if (i==1) bad.bodies[1].rotation={};
            if (i==2) bad.bodies[1].id=propBody;
            if (i==3) bad.bodies[0].halfExtents.x=-.01f;
            bool rejected=false;
            try {p.reset(bad);} catch(const std::exception&) {rejected=true;}
            check(rejected && p.state().tick==tick && p.state().generation==gen,
                  "invalid config damaged the live scene");
        }
    }
};
void crowded(Physics& p,Download& copy) {
    PhysicsConfig cfg;
    for (int i=0;i<128;i++) {
        SceneBody b;
        b.id=i+1; b.mass=.12f;
        b.shape=i%2 ? BodyShape::Sphere : BodyShape::Box;
        b.halfExtents={.023f,.027f,.021f};
        b.radius=.027f;
        b.position={1.4f+.09f*(i%16),.027f,.12f+.09f*(i/16)};
        cfg.bodies.push_back(b);
    }
    p.reset(cfg);
    auto target=cfg.handStart;
    target.y=cfg.tableTop-.04f;
    for (unsigned i=0;i<36;i++) {
        auto s=p.step({target,false,i%3});
        check(s.contacts.valid && s.contacts.decodedPairs==s.contacts.pairCount,"contact reduction lost a pair");
    }
    auto final=p.state();
    const auto& c=final.contacts;
    std::printf("parallel_summary pairs=%u decoded=%u reaction_y=%.5f bytes=%u\n",
        c.pairCount,c.decodedPairs,c.handImpulse.y,c.requiredBytes);
    check(c.pairCount>100 && c.handTable && c.propTable && c.handImpulse.y>.01f,
          "large contact stream lost a hand/table contact");
    auto x=p.publish(0);
    auto y=p.publish(1);
    check(copy.get(x.gpu)==copy.get(y.gpu),"large mirrored slots differ");
    auto bad=p.step({target,false,2,8});
    check(!bad.contacts.valid && !bad.contacts.decodedPairs && !bad.contacts.entered && !bad.contacts.exited,
          "large rejected stream fabricated contacts");
    check(!p.metrics().errors && !p.metrics().warnings,"diagnostic in crowded scene");
}
void testReach(Physics& p,PhysicsBackend backend) {
    const char* engine=backend==PhysicsBackend::Cpu ? "cpu" : "vulkan-direct";
    unsigned violations=0;
    for (int variant=0;variant<3;variant++) for (bool blocked:{true,false}) {
        PhysicsConfig cfg;
        cfg.backend=backend;
        cfg.enableTable=false;
        const char* label=variant==0 ? "shelf" : variant==1 ? "yaw_wall" : "movable_wall";
        if (!variant) {
            // A 4 mm tray separates the palm from a supported ball below it.
            // Centre distance 111 mm is inside the old 117 mm acquisition gate.
            cfg.handStart={.21f,.844f,.35f};
            cfg.propStart={.21f,.733f,.35f};
            cfg.bodies.push_back({17,BodyShape::Box,{.21f,.65f,.35f},yaw(0),{.18f,.018f,.18f}});
            if (blocked) cfg.bodies.push_back({18,BodyShape::Box,{.21f,.8f,.35f},yaw(0),{.18f,.002f,.18f}});
        } else {
            const glm::vec3 middle(0,.065f,.3f);
            const float angle=.47f;
            const glm::vec3 normal(std::cos(angle),0,-std::sin(angle));
            cfg.handStart=middle-normal*.044f;
            cfg.propStart=middle+normal*.069f;
            cfg.enableProp=variant==1;
            if (!cfg.enableProp) cfg.bodies.push_back(
                {29,BodyShape::Box,middle+normal*.049f,yaw(angle),{.045f,.065f,.04f},.04f,.18f});
            if (blocked) cfg.bodies.push_back(
                {18,BodyShape::Box,middle,yaw(angle),{.002f,.065f,.19f},.05f,variant==2?.4f:0.f,false});
        }
        p.reset(cfg);
        const auto expected=cfg.enableProp ? propBody : 29u;
        bool grasp=false;
        for (uint32_t i=0;i<14;i++) {
            auto result=p.step({cfg.handStart,true,i%cfg.frameSlots});
            check(result.contacts.valid,"invalid contact sample in reach test");
            grasp|=result.grabbed;
            if (result.grabbed) check(result.grabbedId==expected,"unexpected body in gripper");
        }
        std::printf("reach=%s type=%s blocked=%u grabbed=%u\n",engine,label,unsigned(blocked),unsigned(grasp));
        violations+=blocked==grasp;
    }
    check(!violations,"acquisition ignored a barrier or rejected an unobstructed target");
    check(!p.metrics().errors && !p.metrics().warnings,"SDK diagnostics in reach test");
}
} // namespace

int main(int argc,char** argv) {
    setvbuf(stdout,nullptr,_IONBF,0);
    bool validation=false,profile=false,verbose=false,cpu=true,gpu=true,reach=false;
    uint32_t api=VK_API_VERSION_1_4;
    FILE* csv=nullptr;
    try {
        for (int i=1;i<argc;i++) {
            if (!std::strcmp(argv[i],"--validation")) validation=true;
            else if (!std::strcmp(argv[i],"--profile")) profile=true;
            else if (!std::strcmp(argv[i],"--reach")) reach=true;
            else if (!std::strcmp(argv[i],"--verbose")) verbose=true;
            else if (!std::strcmp(argv[i],"--cpu")) gpu=false;
            else if (!std::strcmp(argv[i],"--gpu")) cpu=false;
            else if (!std::strcmp(argv[i],"--api=1.2")) api=VK_API_VERSION_1_2;
            else if (!std::strcmp(argv[i],"--api=1.3")) api=VK_API_VERSION_1_3;
            else if (!std::strcmp(argv[i],"--api=1.4")) api=VK_API_VERSION_1_4;
            else if (!std::strcmp(argv[i],"--csv") && i+1<argc) {
                check(fopen_s(&csv,argv[++i],"wb")==0,"cannot open CSV");
                std::fprintf(csv,"backend,stage,tick,hx,hy,hz,bx,by,bz,sx,sy,sz,grasp,hit,ix,iy,iz,solve_ms,read_ms\n");
            } else throw std::runtime_error("unknown option");
        }
        check(cpu||gpu,"choose one backend or both");
        {
            TestDevice device;
            device.init(validation,api);
            Download copy(device.borrowed);
            copy.init();
            for (auto mode:{PhysicsBackend::Cpu,PhysicsBackend::VulkanDirect}) {
                bool direct=mode==PhysicsBackend::VulkanDirect;
                if (!(direct ? gpu : cpu)) continue;
                PhysicsConfig cfg;
                cfg.backend=mode;
                Physics physics(device.borrowed,cfg);
                SceneCase test{physics,copy};
                test.csv=csv; test.backend=direct ? "vulkan-direct" : "cpu";
                test.verbose=verbose;
                if (!reach) test.run(profile);
                testReach(physics,mode);
                if (direct && !reach) crowded(physics,copy);
            }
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
