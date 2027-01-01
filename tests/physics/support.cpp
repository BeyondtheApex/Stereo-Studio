#include "physics/BodySupport.hpp"
#include <glm/geometric.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numbers>
#include <stdexcept>

namespace {
using namespace studio;
using glm::vec3;
void check(bool ok,const char* label) {
    if (!ok) throw std::runtime_error(label);
}

SupportInput standing() {
    SupportInput in;
    in.left.position={.105f,0,.01f};
    in.right.position={-.105f,0,-.01f};
    return in;
}

struct Response {
    float peakDisplacement{},peakRotation{},stepDistance{},stepLift{},recovered{};
    float margin{};
    unsigned steps{};
    SupportOutput at100ms{};
};

Response push(const char* label,SupportInput in,SupportLoad load,FILE* csv,unsigned hz=120) {
    Response r;
    BodySupport control;
    bool stepping=false;
    for (unsigned i=0;i<4*hz;i++) {
        in.loads=i==0 ? std::span<const SupportLoad>(&load,1) : std::span<const SupportLoad>{};
        const auto s=control.step(1.f/hz,in);
        if (i==0) r.margin=s.balanceMargin;
        if (i+1==hz/10) r.at100ms=s;
        r.peakDisplacement=std::max(r.peakDisplacement,glm::length(s.pelvisOffset));
        r.peakRotation=std::max(r.peakRotation,glm::length(s.torsoRotation));
        if (s.stepping && !stepping) ++r.steps;
        stepping=s.stepping;
        auto foot=s.leftFootOffset+s.rightFootOffset;
        r.stepDistance=std::max(r.stepDistance,std::hypot(foot.x,foot.z));
        r.stepLift=std::max(r.stepLift,foot.y);
        check(!s.stepping || glm::length(s.leftFootOffset)*glm::length(s.rightFootOffset)==0.f,
              "controller took both feet simultaneously");
        if (!control.active() && !r.recovered) r.recovered=(i+1.f)/hz;
        if (csv) std::fprintf(csv,"%s,%u,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%u,%u,%u\n",
            label,hz,(i+1.f)/hz,s.pelvisOffset.x,s.pelvisOffset.y,s.pelvisOffset.z,
            s.torsoRotation.x,s.torsoRotation.y,s.torsoRotation.z,foot.x,foot.y,foot.z,
            unsigned(s.stepping),unsigned(s.active),unsigned(s.unsupported));
    }
    std::printf("response=%s hz=%u max_translation=%.6f max_angle=%.6f initial_margin=%.6f step_count=%u travel=%.6f lift=%.6f settled_s=%.4f\n",
                label,hz,r.peakDisplacement,r.peakRotation,r.margin,r.steps,r.stepDistance,r.stepLift,r.recovered);
    check(!control.active(),"response did not settle in four seconds");
    return r;
}

void exercise(FILE* csv) {
    auto cfg=standing();
    SupportLoad small{{0,1.39f,.2f},{},{0,0,8.f}};
    auto light=push("small",cfg,small,csv);
    check(light.steps==0 && light.at100ms.pelvisOffset.z>.004f && light.at100ms.torsoRotation.x>.010f,
          "ordinary push response has wrong axis or starts an unnecessary step");
    for (auto hz:{60u,90u,240u}) {
        auto other=push("rate",cfg,small,csv,hz);
        check(glm::length(other.at100ms.pelvisOffset-light.at100ms.pelvisOffset)<.00002f &&
              glm::length(other.at100ms.torsoRotation-light.at100ms.torsoRotation)<.00002f,
              "fixed step rate substantially changed the elastic response");
    }

    auto heavy=cfg;
    heavy.mass*=2;
    const auto doubled=push("double_mass",heavy,small,csv);
    check(std::abs(doubled.peakDisplacement/light.peakDisplacement-.5f)<.01f &&
          std::abs(doubled.peakRotation/light.peakRotation-.5f)<.01f,"mass did not scale response");
    auto inertia=cfg;
    inertia.inertia={40,20,40};
    const auto stiff=push("inertia",inertia,small,csv);
    check(stiff.peakRotation<light.peakRotation*.3f &&
          std::abs(stiff.peakDisplacement-light.peakDisplacement)<.0001f,"principal inertia affected translation");
    auto side=cfg;
    side.yaw=std::numbers::pi_v<float>*.5f;
    const auto rotated=push("facing",side,{{.2f,1.39f,0},{},{8.f,0,0}},csv);
    check(rotated.at100ms.pelvisOffset.z>.004f && rotated.at100ms.torsoRotation.x>.010f,
          "world loads were not mapped to the facing frame");
    auto blend=cfg;
    blend.weight=.35f;
    auto reduced=push("blend",blend,small,csv);
    check(std::abs(reduced.peakDisplacement/light.peakDisplacement-.35f)<.01f,"authored weight ignored");
    blend.weight=0;
    check(push("disabled",blend,small,csv).peakDisplacement==0,"disabled response still affected motion");

    auto strong=small;
    strong.impulse.z=48.f;
    auto recovery=push("step",cfg,strong,csv);
    check(recovery.margin<0 && recovery.steps==1 && recovery.stepDistance>.10f && recovery.stepLift>.03f,
          "outside capture point did not cause exactly one recovery step");
    auto unsupported=cfg;
    unsupported.left.weight=0;
    check(!push("swing",unsupported,strong,csv).steps,"swinging foot was taken over");
    unsupported.right.weight=0;
    auto floating=push("floating",unsupported,strong,csv);
    check(floating.at100ms.unsupported && !floating.steps,"airborne pose acquired a support");
    auto seated=unsupported;
    seated.seat.position={0,.45f,0};
    seated.seat.weight=1.f;
    seated.centerOfMass.y=.73f;
    auto seat=push("seated",seated,strong,csv);
    check(!seat.steps && !seat.at100ms.unsupported && seat.margin>0 &&
           seat.peakDisplacement<recovery.peakDisplacement,"seat did not provide independent support");
    auto locked=cfg;
    locked.allowStep=false;
    check(!push("locked",locked,strong,csv).steps,"clip step lock ignored");
    auto authored=cfg;
    authored.velocity={0,0,1.4f};
    auto noKick=push("locomotion",authored,{{0,1,0},{},{0,1,0}},csv);
    check(!noKick.steps,"authored velocity alone triggered a step");

    BodySupport control;
    auto hold=cfg;
    const SupportLoad loads[]={{{.35f,1.15f,.24f},{},{},{},4.f},{{0,1.1f,0},{},{},{0,1.3f,0}}};
    hold.loads=loads;
    SupportOutput held;
    for (int i=0;i<240;i++) held=control.step(1.f/120.f,hold);
    const auto equilibrium=-4*9.81f/(hold.mass+4)/std::pow(2.f*std::numbers::pi_v<float>*hold.recoveryHz,2);
    std::printf("carried=4.0 sink=%.6f expected=%.6f roll=%.6f yaw=%.6f\n",
                held.pelvisOffset.y,equilibrium,held.torsoRotation.z,held.torsoRotation.y);
    check(std::abs(held.pelvisOffset.y-equilibrium)<1.e-4f &&
          held.torsoRotation.z<-.01f && held.torsoRotation.y>.001f,
          "carried mass equilibrium or offset torque sign incorrect");
    hold.loads={};
    for (int i=0;i<360;i++) control.step(1.f/120.f,hold);
    check(!control.active(),"dropping a carried load left stale correction");
    control.step(.01f,SupportInput{.loads=loads});
    control.reset();
    check(!control.active(),"reset retained motion");

    constexpr unsigned iterations=200000;
    unsigned active=0;
    auto before=std::chrono::steady_clock::now();
    for (unsigned i=0;i<iterations;i++) active+=control.step(.008f,cfg).active;
    auto idle=std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-before).count()/iterations;
    hold.loads=loads;
    before=std::chrono::steady_clock::now();
    for (unsigned i=0;i<iterations;i++) active+=control.step(.008f,hold).active;
    auto applied=std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-before).count()/iterations;
    check(active==iterations,"idle and loaded controller paths indistinguishable");
    std::printf("cpu_ns_per_step idle=%.2f loaded=%.2f\n",idle,applied);
}
} // namespace
int main(int argc,char** argv) {
    FILE* csv=nullptr;
    try {
        if (argc==3 && !std::strcmp(argv[1],"--csv")) {
            check(fopen_s(&csv,argv[2],"wb")==0,"cannot open response CSV");
            std::fprintf(csv,"case,hz,time,pelvis_x,pelvis_y,pelvis_z,pitch,yaw,roll,foot_x,foot_y,foot_z,step,active,unsupported\n");
        }
        exercise(csv);
        if (csv) fclose(csv);
        return 0;
    } catch(const std::exception& e) {
        if (csv) fclose(csv);
        std::fprintf(stderr,"FAIL: %s\n",e.what());
        return 1;
    }
}
