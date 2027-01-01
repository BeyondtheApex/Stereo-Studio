#include <capture/Capture.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
namespace fs=std::filesystem;
using namespace studio;
using Clock=std::chrono::steady_clock;
using namespace std::chrono_literals;

void expect(bool ok,const std::string& why) {
    if(!ok) throw std::runtime_error(why);
}

// All normal fixture values are integer multiples of 1/128 in [−1, 4] and exactly half-representable.
std::uint16_t half(float x) {
    const auto raw=std::bit_cast<std::uint32_t>(x);
    const auto sign=(raw>>16)&0x8000;
    if(x==0) return std::uint16_t(sign);
    return std::uint16_t(sign | (((raw&0x7fffffffu)-0x38000000u)>>13));
}

constexpr unsigned w=160,h=96,rw=w*4+8,lw=rw*h+16;
struct Fixture {
    std::vector<std::uint16_t> colors;
    std::vector<float> depth;
    CaptureFrame f;
    Fixture(): colors(2*lw,0x7e00),depth(2*w*h) {
        f.width=w; f.height=h; f.id=200; f.version=9007199254740995ull; f.timeSeconds=12.125;
        f.rowStrideBytes=rw*2; f.layerStrideBytes=lw*2;
        for(unsigned l=0;l<2;l++) for(unsigned y=0;y<h;y++) for(unsigned x=0;x<w;x++) {
            auto* dst=colors.data()+l*lw+y*rw+x*4;
            dst[0]=half((int(x)-16.f+8*l)/128.f);
            dst[1]=half((y+3.f*l)/64.f);
            dst[2]=half((x+y+l*2.f)/128.f);
            dst[3]=half((x%8+1)/8.f);
            depth[(l*h+y)*w+x]=1.f+x/64.f+y/128.f+l*.5f;
        }
        colors[0]=0x7e01; colors[1]=0xfc00; colors[2]=0x7c00; colors[3]=0x8000;
        colors[4]=0x0001; colors[5]=0xfbff; colors[6]=0x7bff;
        depth[0]=std::numeric_limits<float>::infinity();
        depth[4]=-1;
        f.rgba=colors;
        f.depthMeters=depth;
    }
};

void expectBalanced(const CaptureStats& s) {
    expect(s.pending==0 && s.pendingBytes==0 && s.manifestErrors==0,"pending data or journal failure");
    expect(s.submitted==s.accepted+s.dropped+s.invalid,"submission accounting");
    expect(s.accepted==s.written+s.failed+s.cancelled,"writer accounting");
}
void title(const char* key,const Capture& c) {
    std::cout << key << "=" << c.directory().filename().string() << '\n';
}
CaptureConfig exact(const fs::path& root) {
    CaptureConfig cfg;
    cfg.directory=root;
    cfg.mode=CaptureMode::Exact;
    return cfg;
}
void fixtureRun(const fs::path& root) {
    Fixture fx;
    Capture c(exact(root));
    auto& f=fx.f;
    auto send=[&]{
        expect(c.submit(f)==CaptureResult::Accepted,"exact fixture rejected: "+c.stats().lastError);
        ++f.id;
    };
    send();
    f.outputs.exposureEV=-1.f;
    f.outputs.bits=14; f.outputs.blackLevel=32; f.outputs.whiteLevel=11000;
    f.outputs.gain={1.f,2.f,.5f};
    f.outputs.cfa=CaptureCfa::GBRG;
    send();
    f.layers=1;
    f.eye=CaptureEye::Right;
    f.rgba=f.rgba.subspan(lw);
    f.depthMeters=f.depthMeters.subspan(w*h);
    f.outputs={};
    f.outputs.bits=10; f.outputs.blackLevel=10; f.outputs.whiteLevel=900;
    f.outputs.cfa=CaptureCfa::BGGR;
    send();
    f.eye=CaptureEye::Mono;
    f.rgba=std::span(fx.colors).first(lw);
    f.depthMeters={};
    f.outputs={};
    f.outputs.cfa=CaptureCfa::GRBG;
    f.outputs.readNoise=3.5f; f.outputs.seed=123;
    send();
    --f.id; // Duplicate user frame IDs remain distinct files. Fixed seeds reproduce.
    send();
    f.outputs.dng=false;
    f.outputs.exr=false;
    f.outputs.exposureEV=1;
    send();
    std::fill(fx.colors.begin(),fx.colors.end(),std::uint16_t(0xffff));
    std::fill(fx.depth.begin(),fx.depth.end(),0.f);
    c.finish();
    c.finish();
    auto s=c.stats();
    expectBalanced(s);
    expect(s.written==6 && s.nonFiniteSamples==17 && s.failed==0,"fixture outputs: "+s.lastError);
    expect(c.submit(f)==CaptureResult::Closed,"submitting after finish");
    title("fixture",c);
}
void checkUnicode(const fs::path& root) {
    Fixture fx;
    Capture c(exact(root/u8"摄影 输出 🎞"));
    expect(c.submit(fx.f)==CaptureResult::Accepted,"Unicode capture rejected");
    c.finish();
    expectBalanced(c.stats());
    expect(c.stats().written==1,"Unicode capture failed: "+c.stats().lastError);
    for(auto name:{"linear.exr","left.dng","right.dng","left.png","right.png","frame.json"})
        expect(fs::file_size(c.directory()/"f00000000_200"/name)>0,"missing Unicode output");
}
void checkInvalid(const fs::path& root) {
    Fixture fx;
    auto cfg=exact(root);
    cfg.maxQueuedBytes=w*h*2*12;
    Capture c(cfg);
    auto bad=[&](auto modify) {
        auto f=fx.f;
        modify(f);
        expect(c.submit(f)==CaptureResult::Invalid,"invalid input accepted");
        expect(!c.stats().lastError.empty(),"missing diagnostic");
    };
    bad([](auto& f){ f.rgba=f.rgba.first(10); });
    bad([](auto& f){ f.outputs.bits=0; });
    bad([](auto& f){ f.outputs.whiteLevel=31; });
    bad([](auto& f){ f.outputs.exposureEV=std::numeric_limits<float>::quiet_NaN(); });
    bad([](auto& f){ f.layers=3; });
    bad([](auto& f){ f.depthMeters=f.depthMeters.subspan(1); });
    bad([](auto& f){ f.timeSeconds=std::numeric_limits<double>::quiet_NaN(); });
    bad([](auto& f){ f.rowStrideBytes=std::numeric_limits<std::size_t>::max(); });
    bad([](auto& f){ f.layerStrideBytes=2; });
    bad([](auto& f){ f.width=0; });
    bad([](auto& f){ f.outputs.gain[0]=-1; });
    bad([](auto& f){ f.outputs.readNoise=-1; });
    bad([](auto& f){ f.outputs.exr=f.outputs.dng=f.outputs.preview=false; });
    c.skip(fx.f);
    c.finish();
    auto s=c.stats();
    expectBalanced(s);
    expect(s.dropped==1 && s.invalid==13 && s.written==0,"bad input accounting");
    title("invalid",c);
    cfg.maxQueuedBytes--;
    Capture tiny(cfg);
    expect(tiny.submit(fx.f)==CaptureResult::Invalid,"oversized job must not block Exact");
    tiny.finish();
    cfg.queueDepth=0;
    try { Capture invalid(cfg); } catch(const std::invalid_argument&) {return;}
    throw std::runtime_error("invalid queue depth accepted");
}
void checkSaturation(const fs::path& root) {
    Fixture fx;
    auto cfg=exact(root);
    cfg.queueDepth=3;
    cfg.maxQueuedBytes=w*h*2*12;
    cfg.bytesPerSecond=512;
    cfg.mode=CaptureMode::Realtime;
    Capture c(cfg);
    expect(c.submit(fx.f)==CaptureResult::Accepted,"first realtime submission");
    const auto start=Clock::now();
    for(unsigned i=0;i<1000;i++) {
        ++fx.f.id;
        expect(c.submit(fx.f)==CaptureResult::Dropped,"backpressure did not shed newest");
    }
    const auto elapsed=Clock::now()-start;
    expect(elapsed<2s,"realtime producer stalled");
    c.cancel(); c.finish();
    auto s=c.stats();
    expectBalanced(s);
    expect(s.dropped==1000 && s.cancelled==1 && s.written==0 && s.peakPendingBytes==cfg.maxQueuedBytes
           && s.peakPending==1,"saturation accounting");
    expect(Clock::now()-start<3s,"cancel unresponsive");
    title("realtime",c);
    std::cout << "realtime1000ms=" << std::chrono::duration<double,std::milli>(elapsed).count() << '\n';

    cfg.mode=CaptureMode::Exact;
    cfg.maxQueuedBytes*=4;
    cfg.queueDepth=1;
    Capture exactQueue(cfg);
    expect(exactQueue.submit(fx.f)==CaptureResult::Accepted,"exact queue first submission");
    std::promise<void> started;
    auto future=std::async(std::launch::async,[&] {
        started.set_value();
        return exactQueue.submit(fx.f);
    });
    started.get_future().wait();
    expect(future.wait_for(40ms)==std::future_status::timeout,"exact submission did not wait");
    exactQueue.cancel();
    expect(future.wait_for(2s)==std::future_status::ready && future.get()==CaptureResult::Closed,
           "cancellation did not release blocked Exact producer");
    exactQueue.finish();
    expectBalanced(exactQueue.stats());
    title("cancel",exactQueue);
}
void checkRecovery(const fs::path& root) {
    Fixture fx;
    Capture c(exact(root));
    const auto original=c.directory()/"f00000000_200";
    fs::create_directory(original);
    {std::ofstream note(original/"keep.txt");note<<"original";}
    expect(c.submit(fx.f)==CaptureResult::Accepted,"recovery initial");
    expect(c.submit(fx.f)==CaptureResult::Accepted,"recovery retry");
    c.finish();
    auto s=c.stats();
    expectBalanced(s);
    expect(s.written==1 && s.failed==1 && s.lastError.find("overwrite")!=std::string::npos,
           "failed output must not poison next write: "+s.lastError);
    expect(fs::file_size(original/"keep.txt")==8,"existing frame overwritten");
    title("recovery",c);
    auto first=c.directory();
    {
        Capture restart(exact(root));
        expect(restart.directory()!=first,"take reused");
        expect(restart.submit(fx.f)==CaptureResult::Accepted,"restart submission");
        title("restart",restart);
    } // destructor drains
    expect(fs::file_size(original/"keep.txt")==8,"restart changed old take");
}

void checkReadback(const fs::path& root) {
    constexpr std::size_t pixels=16*12*2,bytes=pixels*12;
    struct Owner final: CaptureReadback {
        std::vector<std::uint16_t> rgb;
        std::vector<float> z;
        std::atomic<unsigned>& returned;
        Capture& camera;
        Owner(std::atomic<unsigned>& done,Capture& writer):rgb(pixels*4,0x3800),z(pixels,.25f),
            returned(done),camera(writer) {
            rgb[0]=0x7e01;rgb[4]=0xfc00;
            z[0]=-.1f;z[4]=std::numeric_limits<float>::quiet_NaN();
            rgba=rgb;depth=z;
        }
        ~Owner() override {
            (void)camera.stats(); // Release must not hold the camera queue mutex.
            ++returned;
        }
    };
    auto cfg=exact(root);
    cfg.queueDepth=1;
    cfg.maxQueuedBytes=bytes;
    cfg.warmup={16,12,2,true,1};
    std::atomic<unsigned> returned{};
    Capture c(cfg);
    auto slot=[&]{return std::make_unique<Owner>(returned,c);};
    CaptureFrame meta{};
    meta.width=16;meta.height=12;meta.id=9;meta.vulkanDepth={{},.25f,64.f};
    expect(c.readbackGate(bytes+1)==ReadbackGate::Oversized,"unbounded readback");
    expect(c.readbackGate(bytes)==ReadbackGate::Exact,"wrong exact readback gate");
    auto malformed=slot();
    malformed->rgba=malformed->rgba.first(1);
    expect(c.submitReadback(meta,std::move(malformed))==CaptureResult::Invalid,"invalid mapping admitted");
    auto padded=meta;padded.rowStrideBytes=16*8;
    expect(c.submitReadback(padded,slot())==CaptureResult::Invalid,"readback strides accepted");
    expect(returned==2,"rejected readback owner not returned");
    expect(c.submitReadback(meta,slot())==CaptureResult::Accepted,"readback rejected");
    auto reference=slot();
    auto copy=meta;
    copy.rgba=reference->rgba;copy.vulkanDepth.samples=reference->depth;
    expect(c.submit(copy)==CaptureResult::Accepted,"copy path blocked behind mapped slot");
    reference.reset();
    c.finish();
    auto s=c.stats();
    expectBalanced(s);
    expect(returned==4 && s.written==2 && s.invalid==2 && s.nonFiniteSamples==6 &&
           s.readbackHandoffs==1 && s.readbackBytes==bytes && s.peakSnapshotBytes==bytes,
           "readback accounting or release failure");
    auto fileBytes=[](const fs::path& file){
        std::ifstream f(file,std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(f),{});
    };
    for(auto name:{"linear.exr","left.dng","right.dng","left.png","right.png"}) {
        const auto mapped=fileBytes(c.directory()/"f00000002_9"/name);
        expect(!mapped.empty() && mapped==fileBytes(c.directory()/"f00000003_9"/name),
               "readback and CPU copy differ");
    }
    cfg.mode=CaptureMode::Realtime;
    cfg.bytesPerSecond=16;
    Capture slow(cfg);
    auto more=[&]{return std::make_unique<Owner>(returned,slow);};
    expect(slow.readbackGate(bytes)==ReadbackGate::Realtime,"wrong realtime gate");
    expect(slow.submitReadback(meta,more())==CaptureResult::Accepted,"slow frame rejected");
    expect(slow.readbackGate(bytes)==ReadbackGate::Saturated,"missed readback backpressure");
    slow.skip(meta);
    expect(slow.submitReadback(meta,more())==CaptureResult::Dropped,"stale preflight bypassed queue bound");
    slow.cancel();slow.finish();
    expect(slow.readbackGate(bytes)==ReadbackGate::Closed,"readback after cancel");
    expect(slow.submitReadback(meta,more())==CaptureResult::Closed,"closed readback accepted");
    s=slow.stats();
    expectBalanced(s);
    expect(returned==7 && s.skippedReadbacks==1 && s.cancelled==1 && s.dropped==2 &&
           s.readbackHandoffs==1,"slow readback cancel or release failed");
}

void benchmark(const fs::path& root,unsigned width,unsigned height,unsigned count,const std::string& mode,bool serial) {
    auto cfg=exact(root);
    cfg.maxQueuedBytes=512ull<<20;
    cfg.parallelOutputs=!serial;
    Capture c(cfg);
    std::vector<std::uint16_t> rgba(std::size_t(width)*height*8);
    for(std::size_t i=0;i<rgba.size();i++) rgba[i]=half(float((i*33u)%257)/128.f);
    CaptureFrame f;
    f.width=width; f.height=height;
    f.rgba=rgba;
    f.outputs.exr=(mode=="exr" || mode=="all");
    f.outputs.dng=(mode=="dng" || mode=="all");
    f.outputs.preview=(mode=="png" || mode=="all");
    const auto start=Clock::now();
    for(unsigned i=0;i<count;i++) {
        f.id=i;
        f.timeSeconds=i/24.;
        expect(c.submit(f)==CaptureResult::Accepted,"benchmark submission");
    }
    c.finish();
    auto seconds=std::chrono::duration<double>(Clock::now()-start).count();
    auto s=c.stats();
    expectBalanced(s);
    expect(s.written==count,"benchmark output count");
    title("benchmark",c);
    std::cout << width << "x" << height << "x2 frames=" << count << " mode=" << mode
              << " seconds=" << seconds << " fps=" << count/seconds << " MBps=" << s.bytesWritten*1e-6/seconds
              << " lastWriteMs=" << s.lastWriteMs << " lastLatencyMs=" << s.lastLatencyMs
              << " peakBytes=" << s.peakPendingBytes << " plans=" << s.encodePlans
              << " dispatches=" << s.encodeDispatches << " tasks=" << s.encodeTasks
              << " workers=" << s.encodeWorkers << '\n';
}
}

int main(int argc,char** argv) {
    try {
        fs::path root=argc>=2?fs::path(argv[1]):"test-runs";
        const bool serial=argc==7&&std::string_view(argv[6])=="--serial";
        if(argc==6||serial) {
            benchmark(root,unsigned(std::stoul(argv[2])),unsigned(std::stoul(argv[3])),
                      unsigned(std::stoul(argv[4])),argv[5],serial);
        } else {
            fixtureRun(root);
            checkUnicode(root);
            checkInvalid(root);
            checkSaturation(root);
            checkRecovery(root);
            checkReadback(root);
            std::cout << "capture regression passed\n";
        }
        return 0;
    } catch(const std::exception& e) {
        std::cerr << "capture regression failed: " << e.what() << '\n';
        return 1;
    }
}
