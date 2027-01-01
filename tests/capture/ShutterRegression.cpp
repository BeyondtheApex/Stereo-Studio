#include "Capture.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace studio;
using U16=std::uint16_t;
using U64=std::uint64_t;
using Rgba=std::array<U16,4>;
constexpr unsigned width=48,height=32;
constexpr U64 world=9007199254740993ull, identity=9007199254741037ull;
constexpr unsigned pixels=width*height*2;
constexpr Rgba inputA{0x3400,0x4400,0xbc00,0x3c00}; // 0.25, 4, -1, 1
constexpr Rgba inputB{0x3800,0,0,0x3800};           // 0.5, 0, 0, 0.5
constexpr Rgba inputC{0x3c00,0,0x3800,0x3c00};      // 1, 0, 0.5, 1
constexpr Rgba result{0x3880,0x3c00,0xb000,0x3a00}; // .5625, 1, -.125, .75
constexpr Rgba anchor{0x3800,0x3400,0x3000,0x3c00};

void expect(bool ok,const char* what) {
    if(!ok) throw std::runtime_error(what);
}

struct Fixture {
    std::vector<U16> rgba=std::vector<U16>(pixels*4);
    std::vector<float> depth=std::vector<float>(pixels);
    CaptureFrame frame;
    Fixture() {
        frame.width=width;frame.height=height;
        frame.rgba=rgba;frame.depthMeters=depth;
        frame.outputs.preview=false;
    }
    void set(U64 id,double seconds,U64 tick,Rgba value,float distance) {
        frame.id=id;frame.version=world+id;frame.timeSeconds=seconds;
        frame.timing.physicsTick=tick;
        frame.timing.animationSeconds=5.-seconds; // Reverse animation on forward transport.
        frame.timing.sampleSeconds=seconds;
        for(unsigned i=0;i<pixels;++i) {
            auto c=value;
            if(i>=width*height) std::swap(c[0],c[1]);
            if(i%3==0) std::swap(c[1],c[2]);
            std::copy(c.begin(),c.end(),rgba.begin()+4*i);
            depth[i]=distance+float(i)/4096.f;
        }
    }
    void integrated(U64 shift) {
        set(11+shift,2,240,result,3);
        frame.shutter=CaptureShutter{identity,-.125,.125,{
            {10+shift,world+10+shift,232,1.9375,3.0625,.25},
            {12+shift,world+12+shift,241,2.015625,2.984375,.5},
            {13+shift,world+13+shift,247,2.0625,2.9375,.25}}};
    }
    void send(Capture& out) {
        expect(out.submit(frame)==CaptureResult::Accepted,"valid exposure rejected");
        // All data may be reused as soon as submit returns.
        frame.shutter.reset();
        std::fill(rgba.begin(),rgba.end(),U16(0x7c00));
        std::fill(depth.begin(),depth.end(),-1.f);
    }
};

void reference(const fs::path& root) {
    Capture c({.directory=root,.mode=CaptureMode::Exact});
    Fixture f;
    f.frame.outputs.dng=false;
    f.set(100,1.9375,232,inputA,2);f.send(c);
    f.set(101,2.,240,anchor,3);f.send(c);
    f.set(102,2.015625,241,inputB,4);f.send(c);
    f.set(103,2.0625,247,inputC,5);f.send(c);
    c.finish();
    expect(c.stats().written==4 && !c.stats().failed,"failed to write instantaneous references");
    std::cout<<"reference="<<c.directory().filename().string()<<'\n';
}

void exposures(const fs::path& root) {
    constexpr U64 imageBytes=pixels*12;
    Capture c({.directory=root,.mode=CaptureMode::Exact,.queueDepth=1,.maxQueuedBytes=imageBytes});
    Fixture f;
    f.frame.outputs.sensor.fullWellElectrons=1200;
    f.frame.outputs.sensor.shotNoise=true;
    f.frame.outputs.sensor.exposureSeconds=.005;
    f.frame.outputs.seed=935;
    f.frame.outputs.readNoise=1.1f;
    f.integrated(0);f.send(c);
    f.integrated(100);f.send(c);
    f.integrated(200);f.frame.shutter->exposureIndex+=1ull<<32;f.send(c);
    f.set(identity,2,240,result,3);f.send(c); // Same noise key on the legacy path.
    f.integrated(300);
    f.frame.shutter=CaptureShutter{identity,-.1,-.05,{{311,world+311,240,2,3,1}}};
    f.send(c); // Entire authored interval clamped to the recording boundary.
    f.integrated(400);
    auto& taps=f.frame.shutter->taps;
    taps.clear();
    for(unsigned i=0;i<128;++i) {
        const auto t=2.+double(i)/16384.;
        taps.push_back({411+i,world+411+i,240,t,5.-t,1./128});
    }
    f.send(c);
    f.integrated(500);++f.rgba[4*31];f.send(c);      // One half step, acceptable by default.
    f.integrated(600);f.rgba[4*31]+=2;f.send(c);      // Two half steps, reject.
    f.integrated(700);f.depth[7]=std::nextafter(f.depth[7],4.f);f.send(c);
    f.integrated(800);f.frame.depthMeters={};f.send(c);
    c.finish();
    auto stats=c.stats();
    expect(stats.written==10 && stats.accepted==10 && !stats.failed && !stats.invalid
           && !stats.nonFiniteSamples && !stats.manifestErrors && stats.peakSnapshotBytes==imageBytes,
           "invalid exposure output or memory accounting");
    std::cout<<"exposures="<<c.directory().filename().string()<<'\n';
}

void reject(const fs::path& root) {
    Capture c({.directory=root,.mode=CaptureMode::Exact});
    Fixture f;
    const auto nan=std::numeric_limits<double>::quiet_NaN();
    const auto inf=std::numeric_limits<double>::infinity();
    U64 count=0;
    auto bad=[&](auto mutate) {
        f.integrated(++count*100);
        mutate(*f.frame.shutter);
        expect(c.submit(f.frame)==CaptureResult::Invalid,"invalid shutter accepted");
        expect(c.stats().lastError.find("shutter")!=std::string::npos,"missing shutter diagnostic");
    };
    bad([](auto& s){s.taps.clear();});
    bad([](auto& s){s.taps.resize(129);});
    bad([](auto& s){s.closeSeconds=s.openSeconds;});
    bad([](auto& s){s.closeSeconds=-1.;});
    bad([&](auto& s){s.openSeconds=inf;});
    bad([&](auto& s){s.closeSeconds=nan;});
    bad([&](auto& s){s.taps[0].weight=nan;});
    bad([&](auto& s){s.taps[0].seconds=inf;});
    bad([&](auto& s){s.taps[0].animationSeconds=nan;});
    bad([](auto& s){s.taps[0].weight=0.;});
    bad([](auto& s){s.taps[0].weight=-.25;s.taps[1].weight=1.;});
    bad([](auto& s){s.taps[0].weight=.24;});
    bad([](auto& s){s.taps[0].seconds=s.taps[1].seconds;});
    bad([](auto& s){s.taps[0].frame=s.taps[1].frame;});
    bad([](auto& s){s.taps[1].tick=231;});
    f.integrated(0);c.skip(f.frame);
    f.send(c);
    c.finish();
    auto stats=c.stats();
    expect(stats.invalid==count && stats.dropped==1 && stats.written==1 && !stats.manifestErrors,
           "bad shutter did not recover");
    std::cout<<"rejections="<<c.directory().filename().string()<<'\n';
}
} // namespace

int main(int argc,char** argv) try {
    if(argc!=2) throw std::runtime_error("expected output root");
    const fs::path root=argv[1];
    reference(root);exposures(root);reject(root);
    return 0;
} catch(const std::exception& e) {
    std::cerr<<"ShutterRegression: "<<e.what()<<'\n';
    return 1;
}
