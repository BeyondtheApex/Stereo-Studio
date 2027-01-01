// Offline replay only. No headset, OpenXR loader, Vulkan instance, or OS device enumeration.
#include <runtime/devices/Controller.hpp>

#include <array>
#include <bit>
#include <chrono>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace studio;
void require(bool value,const char* message) {
    if(!value) throw std::runtime_error(message);
}
ControllerReading reading(float pressure,std::uint64_t source=100) {
    ControllerReading input;
    input.position={-.3f,1.1f,.4f};
    input.orientation={2,0,0,0};
    input.focused=input.poseValid=input.tracked=input.gripActive=true;
    input.gripValue=pressure;
    input.source=source;
    return input;
}

void transitions() {
    ControllerState hand(ControllerSide::Left);
    auto step=[&](ControllerReading value){return hand.update(value);};
    auto a=step(reading(1));
    require(a.side==ControllerSide::Left && a.sequence==1 && !a.armed && !a.grip,"initial held button");
    require(a.orientation.w==1 && a.position.x==-.3f && a.tracked,"normalized grip pose");
    require(!step(reading(.39f)).armed && step(reading(.38f)).armed,"release threshold");
    require(!step(reading(.62f)).grip,"press threshold must be crossed");
    auto b=step(reading(.621f));
    require(b.pressed && b.grip && !b.released,"missing press");
    auto c=step(reading(.4f));
    require(c.grip && !c.pressed && !c.released && c.revision==b.revision,"unstable continuous hold");
    auto d=step(reading(.9f,200));
    require(d.released && d.cancelled && !d.grip && d.revision==c.revision+1 && d.gripActive,"source handover");
    require(!step(reading(.9f,200)).released,"release was duplicated");
    require(step(reading(0,200)).armed && step(reading(.8f,200)).pressed,"no rearm after source change");

    auto inferred=reading(.9f,200);
    inferred.tracked=false;
    auto e=step(inferred);
    require(e.released && e.cancelled && !e.tracked && e.poseValid && e.gripValue==.9f,"inferred pose captured an object");
    auto f=step(reading(.9f,200));
    require(f.tracked && !f.grip && !f.armed && !f.pressed,"held after recovery");
    require(step(reading(.3f,200)).armed && step(reading(.7f,200)).grip,"recovered hand cannot grab");
    auto bad=reading(.8f,200);
    bad.position.x=std::numeric_limits<float>::infinity();
    auto g=step(bad);
    require(!g.poseValid && !g.tracked && g.released && g.position.x==0 && g.orientation.w==1,"invalid position");
    bad=reading(.9f);
    bad.orientation={0,0,0,0};
    require(!step(bad).poseValid,"zero-length rotation");
    bad=reading(std::numeric_limits<float>::quiet_NaN());
    bad.gripChanged=true;
    bad.gripChangeNs=12345678;
    bad.syncSeconds=std::numeric_limits<double>::infinity();
    auto h=step(bad);
    require(!h.gripActive && !h.gripChanged && !h.gripChangeNs && h.syncSeconds==0.,"invalid analog data leaked");
    require(!step(reading(-1)).gripActive && !step(reading(2)).gripActive,"invalid pressure armed grab");
    auto held=reading(1);
    held.focused=false;
    require(!step(held).tracked && !step(reading(1)).grip,"focus recovery acquired without a neutral reading");
}

void replay() {
    constexpr auto count=64;
    std::array<ControllerSample,count> history{};
    ControllerState recording;
    for(unsigned i=0;i<count;++i) {
        auto input=reading(float(i%9)/8.f,i<22?20:90);
        input.position.x+=float(i)*.01f;
        input.syncSeconds=14.125+double(i)/144.;
        input.predictedDisplayNs=9007199254740997ll+11'111'111ll*i;
        input.gripChangeNs=input.predictedDisplayNs-19'777'333;
        input.gripChanged=i!=0;
        if(i==17) input.tracked=false;
        if(i==30) input.focused=false;
        if(i==49) input.gripActive=false;
        history[i]=recording.update(input);
    }
    ControllerState replay;
    unsigned presses=0,releases=0;
    for(auto recorded:history) {
        const auto x=replay.update(recorded);
        require(x.grip==recorded.grip && x.armed==recorded.armed && x.pressed==recorded.pressed &&
                x.released==recorded.released && x.cancelled==recorded.cancelled && x.revision==recorded.revision &&
                x.sequence==recorded.sequence && x.gripChangeNs==recorded.gripChangeNs &&
                x.predictedDisplayNs==recorded.predictedDisplayNs && x.syncSeconds==recorded.syncSeconds &&
                x.source==recorded.source && x.position.x==recorded.position.x,"replay changed an event");
        presses+=x.pressed;
        releases+=x.released;
    }
    require(presses>=4 && presses==releases,"offline edge balance");
    std::cout<<"offline_samples="<<count<<" presses="<<presses<<" releases="<<releases<<"\n";

    ControllerState left(ControllerSide::Left),right(ControllerSide::Right);
    constexpr unsigned pairs=1'000'000;
    std::uint64_t checksum=0;
    const auto start=std::chrono::steady_clock::now();
    for(unsigned i=0;i<pairs;++i) {
        const auto a=left.update(history[i%count]);
        const auto b=right.update(history[(i+7)%count]);
        checksum+=a.pressed+3*b.released+5*a.grip+7*b.tracked+a.revision+(b.sequence&15);
        checksum+=std::bit_cast<std::uint32_t>(a.orientation.w)^std::bit_cast<std::uint32_t>(b.position.x);
        checksum+=std::bit_cast<std::uint32_t>(b.orientation.y)^std::bit_cast<std::uint32_t>(a.position.x);
    }
    const auto ns=std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-start).count();
    require(checksum && left.sample().sequence==pairs && right.sample().sequence==pairs,"offline stress");
    std::cout<<"offline_pairs="<<pairs<<" mean_ns_per_pair="<<ns/pairs<<" checksum="<<checksum<<"\n";
}
} // namespace

int main() {
    try {transitions();replay();return 0;}
    catch(const std::exception& problem) {std::cerr<<problem.what()<<"\n";return 1;}
}
