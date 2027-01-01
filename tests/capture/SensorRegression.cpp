#include <capture/Capture.hpp>
#include <capture/EncodeWorkers.hpp>
#ifdef STUDIO_CAMERA_IR
#include <capture/SensorIR.hpp>
#include <contracts/generated/OutputsJson.hpp>
#include <contracts/Decode.hpp>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <thread>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using namespace studio;
using Clock=std::chrono::steady_clock;
namespace fs=std::filesystem;
using U16=std::uint16_t;
using U32=std::uint32_t;

void expect(bool ok,const char* message) {
    if(!ok) throw std::runtime_error(message);
}

CaptureSensor profile() {
    CaptureSensor sensor;
    sensor.response={.78f,.18f,.04f, .07f,.81f,.08f, .03f,.10f,.69f};
    sensor.iso=102400;
    sensor.exposureSeconds=1./48.;
    sensor.fNumber=2.8f;
    sensor.focalLengthMm=50.f;
    return sensor;
}

#ifdef STUDIO_CAMERA_IR
void checkIR() {
    using Json=nlohmann::json;
    auto admit=[](const Json& root,CaptureOutputs& out){
        if(!root.contains("sequence"))return;
        wire::SequenceInput plan;
        wire::detail::decodeAt("sequence",[&]{root.at("sequence").get_to(plan);});
        if(plan.sensor)applySensorIR(*plan.sensor,out);
    };
    CaptureOutputs out;
    out.seed=17;
    admit(Json::object(),out);
    expect(out.seed==17 && out.sensor==CaptureSensor{},"legacy IR changed");
    auto sensor=profile();
    sensor.fullWellElectrons=24000;
    sensor.shotNoise=true;
    Json root;
    root["sequence"]["sensor"]={{"response",sensor.response},{"fullWellElectrons",24000},
        {"shotNoise",true},{"exposureSeconds",sensor.exposureSeconds},{"iso",sensor.iso},
        {"fNumber",2.8},{"focalLengthMm",50},{"seed",4294967295u}};
    admit(root,out);
    expect(out.sensor==sensor && out.seed==4294967295u,"sensor IR not preserved");
    for(const char* bad:{"[]",R"({"junk":1})",R"({"response":[1,0,0]})",R"({"seed":-4})",
                         R"({"response":[1,0,0,1,0,0,0,0,1]})",R"({"seed":4294967296})",R"({"fNumber":1e-100})",R"({"focalLengthMm":-1e-100})",
                         R"({"iso":4.5})",R"({"iso":true})",R"({"shotNoise":"yes"})",
                         R"({"shotNoise":true})",R"({"fullWellElectrons":-1})",R"({"fNumber":-1})",
                         R"({"exposureSeconds":1e-12})",R"({"focalLengthMm":2e8})"}) {
        root["sequence"]["sensor"]=Json::parse(bad);
        bool diagnosed=false;
        try {admit(root,out);}
        catch(const std::invalid_argument& e){diagnosed=std::string(e.what()).find("sequence.sensor")!=std::string::npos;}
        expect(diagnosed && out.sensor==sensor && out.seed==4294967295u,"bad sensor IR accepted or non-atomic");
    }
    std::cout<<"camera_sensor_ir=validated\n";
}
#endif


void checkRecycling(const fs::path& root) {
    CaptureConfig config{.directory=root,.mode=CaptureMode::Exact,.queueDepth=1,.maxQueuedBytes=49152};
    Capture writer(config);
    std::vector<U16> color(96*64*4);
    std::vector<float> depth(64*64);
    CaptureFrame f;
    f.layers=1;
    f.eye=CaptureEye::Mono;
    f.height=64;
    f.rgba=color;
    for(U32 i=0;i<8;i++) {
        f.id=i;
        const bool hasDepth=(i/2)%2==0;
        f.width=hasDepth ? 64 : (i<4?96:77);
        std::fill(color.begin(),color.end(),U16(0x3000+i));
        std::fill(depth.begin(),depth.end(),float(i+1));
        f.depthMeters=hasDepth?std::span<const float>(depth):std::span<const float>();
        expect(writer.submit(f)==CaptureResult::Accepted,"snapshot reuse failed");
        std::fill(color.begin(),color.end(),U16(0x7c00)); // Producer owns its memory again.
        std::fill(depth.begin(),depth.end(),-2.f);
    }
    writer.finish();
    auto stats=writer.stats();
    expect(!stats.failed && stats.written==8 && !stats.nonFiniteSamples && !stats.cachedBytes &&
           stats.peakSnapshotBytes==49152 && stats.reusedSnapshots==4,"snapshot plane/budget accounting");
    std::cout<<"reuse="<<writer.directory().filename().string()<<"\n";
}

void checkVulkanDepth(const fs::path& root) {
    constexpr float n=.035f,z=125.f;
    CaptureFrame f;
    f.width=1133;f.height=465;
    const std::size_t pixels=std::size_t(f.width)*f.height*f.layers;
    std::vector<U16> color(pixels*4,0x3800);
    std::vector<float> raw(pixels),metres(pixels);
    for(std::size_t i=0;i<pixels;i++) {
        raw[i]=float(i%1024)/1023.f;
        metres[i]=n*z/(z-raw[i]*(z-n));
    }
    f.rgba=color;
    f.outputs.preview=false;
    f.outputs.sensor=profile();
    f.outputs.sensor.shotNoise=true;
    f.outputs.sensor.fullWellElectrons=20000.f;
    Capture camera({.directory=root,.mode=CaptureMode::Exact,.queueDepth=2,
                    .maxQueuedBytes=pixels*24,.warmup={f.width,f.height,2,true}});
    f.depthMeters=metres;
    expect(camera.submit(f)==CaptureResult::Accepted,"scalar projection reference");
    f.depthMeters={};
    f.vulkanDepth={raw,n,z};
    expect(camera.submit(f)==CaptureResult::Accepted,"raw Vulkan projection");
    std::fill(raw.begin(),raw.end(),.5f); // The writer must already own a copy.
    auto invalid=[&](CaptureFrame bad) {
        expect(camera.submit(bad)==CaptureResult::Invalid,"invalid projection accepted");
    };
    auto bad=f;bad.depthMeters=metres;invalid(bad);
    bad=f;bad.outputs.exr=false;invalid(bad);
    bad=f;bad.vulkanDepth.samples=bad.vulkanDepth.samples.first(pixels-1);invalid(bad);
    bad=f;bad.vulkanDepth.nearPlane=0;invalid(bad);
    bad=f;bad.vulkanDepth.nearPlane=z;invalid(bad);
    bad=f;bad.vulkanDepth.farPlane=std::numeric_limits<float>::infinity();invalid(bad);
    bad=f;bad.vulkanDepth.farPlane=1.e18f;invalid(bad);
    f.width=7;f.height=3;f.outputs.dng=false;
    f.vulkanDepth.samples=std::span<const float>(raw).first(42);
    f.vulkanDepth.second=CaptureClip{.5f,40.f};
    expect(camera.submit(f)==CaptureResult::Accepted,"separate odd-size projection ranges");
    bad=f;bad.vulkanDepth.second=CaptureClip{1.f,.125f};invalid(bad);
    f.layers=1;
    bad=f;bad.vulkanDepth.samples=bad.vulkanDepth.samples.first(21);invalid(bad);
    f.vulkanDepth.second.reset();
    raw[0]=std::numeric_limits<float>::quiet_NaN();
    raw[1]=-1.f;raw[2]=1.001f;raw[3]=std::numeric_limits<float>::infinity();
    raw[20]=-2.f;
    f.vulkanDepth.samples=std::span<const float>(raw).first(21);
    expect(camera.submit(f)==CaptureResult::Accepted,"invalid depth cleanup");
    camera.finish();
    const auto done=camera.stats();
    expect(!done.failed && done.written==4 && done.invalid==9 && done.nonFiniteSamples==2 &&
           done.peakSnapshotBytes==pixels*24 && done.reusedSnapshots>=2,"raw depth accounting");
    std::cout<<"vkdepth="<<camera.directory().filename().string()<<"\n";
}

void checkWarmup(const fs::path& root) {
    constexpr std::uint64_t bytes=64u*32u*2u*12u;
    CaptureConfig cfg{.directory=root,.mode=CaptureMode::Exact,.queueDepth=3,
                      .maxQueuedBytes=bytes*2,.warmup={64,32,2,true,9}};
    {
        Capture bounded(cfg);
        const auto before=bounded.stats();
        expect(before.cachedBytes==bytes*2 && before.peakSnapshotBytes==bytes*2 && !before.pending,
               "preparation exceeded the byte budget");
        bounded.finish();
        expect(!bounded.stats().cachedBytes,"prepared buffers leaked on an empty take");
    }
    cfg.queueDepth=1;
    cfg.warmup={64,32,2,true};
    Capture camera(cfg);
    expect(camera.stats().cachedBytes==bytes,"preparation exceeded queueDepth");
    std::vector<U16> colors(96u*32u*2u*4u,0x3800);
    std::vector<float> depth(64u*32u*2u,1.f);
    CaptureFrame f;
    f.width=64;f.height=32;f.rgba=colors;f.depthMeters=depth;
    expect(camera.submit(f)==CaptureResult::Accepted,"first preheated submit");
    f.width=96;f.depthMeters={};   // Same payload bytes, but color needs all the space.
    expect(camera.submit(f)==CaptureResult::Accepted,"changed size and plane layout");
    expect(camera.submit(f)==CaptureResult::Accepted,"reuse after shape change");
    camera.finish();
    auto done=camera.stats();
    expect(done.written==3 && done.reusedSnapshots==2 && done.peakSnapshotBytes==bytes && !done.failed,
           "mismatched warmup reuse or snapshot memory");
    cfg.queueDepth=3;
    cfg.warmup.slots=1;
    {
        Capture single(cfg);
        expect(single.stats().cachedBytes==bytes,"single exposure reservation");
    }
    cfg.warmup.slots=0;
    {
        Capture lazy(cfg);
        expect(!lazy.stats().cachedBytes,"zero warmup slots allocated a snapshot");
    }
    for(const auto& shape:std::array<CaptureWarmup,4>{
            {{0,32,2,true},{32,32,0,true},{32,32,3,false},{64,128,2,true}}}) {
        cfg.warmup=shape;
        bool invalid=false;
        try {Capture wrong(cfg);}
        catch(const std::invalid_argument&) {invalid=true;}
        expect(invalid,"invalid warmup shape or budget accepted");
    }
}

void checkHelpers() {
    using Team=photo::EncodeWorkers;
    constexpr U32 count=2*Team::batchLimit+7;
    for(U32 workers:{0u,1u,3u}){
        Team team(workers);
        const auto owner=std::this_thread::get_id();
        for(U32 fail=0;fail<4;fail++) {
            std::array<int,4> visits{};
            bool caught=false;
            try {
                team.outputs(4,[&](U32 lane){
                    visits[lane]++;
                    if(lane==3)expect(std::this_thread::get_id()==owner,"lost writer affinity");
                    if(lane==fail)throw std::runtime_error("simulated encoding failure");
                });
            }catch(const std::runtime_error& e){
                caught=std::string_view(e.what())=="simulated encoding failure";
            }
            expect(caught&&visits==std::array<int,4>{1,1,1,1},"failed encode left an unjoined job");
        }
        const auto exercise=[&](U32 fail,bool writing){
            std::array<std::atomic<U32>,Team::scratchSlots> scratch{};
            std::atomic<U32> cursor{},side{};
            bool caught=false;
            try{
                team.ordered(count,[&](U32 i){
                    if(i==fail&&!writing)throw std::runtime_error("fill failed");
                    expect(!scratch[i%scratch.size()].exchange(i+1),"scratch slot reused too early");
                },[&](U32 i){
                    if(i==fail&&writing)throw std::runtime_error("write failed");
                    expect(scratch[i%scratch.size()].exchange(0)==i+1,"wrong row data");
                    expect(cursor++==i,"rows out of order");
                },[&](U32 i){
                    expect(!i&&std::this_thread::get_id()==owner,"side branch affinity");
                    ++side;
                });
            }catch(const std::runtime_error& e){
                caught=std::string_view(e.what())==(writing?"write failed":"fill failed");
                if(!caught)throw;
            }
            expect(cursor==fail&&caught==(fail<count)&&side==1,"lost failure, leaked write or duplicate side output");
        };
        for(auto fail:{0u,2u,Team::batchLimit-1,Team::batchLimit,Team::batchLimit+1,count-1}){
            exercise(fail,false);
            exercise(fail,true);
            exercise(count,false);
        }
        expect(team.stats().workers==workers&&team.stats().tasks>count*2,"wrong encoding budget");
    }
}

void checkBurst(const fs::path& root) {
    CaptureFrame f;
    f.id=37;
    f.width=1133; f.height=465; // >2^20 samples, odd Bayer edges and a partial final block.
    std::vector<U16> color(std::size_t(f.width)*f.height*8);
    for(std::size_t i=0;i<color.size();++i) color[i]=U16(0x2000+((i*71)%8192));
    f.rgba=color;
    f.outputs.exr=f.outputs.preview=false;
    f.outputs.sensor=profile();
    f.outputs.sensor.shotNoise=true;
    f.outputs.sensor.fullWellElectrons=23000;
    f.outputs.readNoise=8.f;
    f.outputs.seed=0xc01u;
    auto record=[&](bool parallel) {
        CaptureConfig config{.directory=root,.mode=CaptureMode::Exact,.parallelOutputs=parallel};
        Capture writer(config);
        expect(writer.submit(f)==CaptureResult::Accepted,"burst rejected");
        auto full=f;
        full.outputs.exr=full.outputs.preview=true;
        expect(writer.submit(full)==CaptureResult::Accepted,"full output rejected");
        expect(writer.submit(f)==CaptureResult::Accepted,"second burst rejected");
        writer.finish();
        const auto stats=writer.stats();
        expect(stats.written==3&&!stats.manifestErrors&&!stats.pendingBytes,"burst publication");
        if(parallel)expect(stats.encodeTasks>=3*2&&stats.encodeDispatches==3&&stats.encodeWorkers<=3,
                           "missing scheduled output");
        else expect(!stats.encodePlans&&!stats.encodeTasks&&!stats.encodeWorkers,"serial spawned workers");
        return writer.directory();
    };
    auto read=[](const fs::path& path) {
        std::vector<char> bytes(static_cast<std::size_t>(fs::file_size(path)));
        std::ifstream input(path,std::ios::binary);
        input.read(bytes.data(),std::streamsize(bytes.size()));
        expect(bool(input),"read burst fixture");
        return bytes;
    };
    const auto serial=record(false);
    const auto burst=record(true);
    for(const auto* eye:{"left.dng","right.dng"}) {
        const auto file=fs::path("f00000000_37")/eye;
        expect(read(serial/file)==read(burst/file),"burst order changed Bayer or noise values");
    }
    for(const auto* name:{"left.dng","right.dng","linear.exr","left.png","right.png"}) {
        const auto file=fs::path("f00000001_37")/name;
        expect(read(serial/file)==read(burst/file),"parallel branches did not match serial output");
    }
    std::cout<<"serial="<<serial.filename().string()<<"\n";
    std::cout<<"burst="<<burst.filename().string()<<"\n";
    // Stop during a full queue. An in-progress bundle may already be published.
    f.outputs.exr=f.outputs.preview=true;
    Capture cancel({.directory=root,.mode=CaptureMode::Exact});
    for(int i=0;i<3;++i)
        expect(cancel.submit(f)==CaptureResult::Accepted,"cancel fixture rejected");
    cancel.cancel();
    cancel.finish();
    const auto done=cancel.stats();
    expect(!done.failed && done.written+done.cancelled==3 && !done.pending && !done.manifestErrors,
           "burst cancellation lost a frame");
}

void fixture(const fs::path& root) {
    checkHelpers();
    checkWarmup(root);
    checkVulkanDepth(root);
    checkBurst(root);
    checkRecycling(root);
#ifdef STUDIO_CAMERA_IR
    checkIR();
#endif
    constexpr U32 w=512,h=256;
    Capture writer({.directory=root,.mode=CaptureMode::Exact});
    std::vector<U16> pixels(w*h*8);
    auto fill=[&](std::array<U16,3> rgb) {
        for(std::size_t i=0;i<pixels.size();i+=4) {
            for(unsigned c=0;c<3;c++) pixels[i+c]=rgb[c];
            pixels[i+3]=0x3c00;
        }
    };
    CaptureFrame f;
    f.width=w; f.height=h; f.rgba=pixels; f.id=902; f.version=9007199254740997ull;
    f.timeSeconds=3.25;
    f.timing={.inputSeconds=15.52,.animationSeconds=.125,.simulationSeconds=3.25,
              .physicsTick=9007199254740993ull,.displaySeconds=16.34,
              .predictedDisplayNs=31760239852968453ll,.sampleSeconds=3.254};
    auto& output=f.outputs;
    output.bits=14;
    output.blackLevel=256;
    output.whiteLevel=16128;
    output.gain={1.25f,.625f,1.5f};
    output.seed=4108;
    auto accepted=[&] { expect(writer.submit(f)==CaptureResult::Accepted,"capture rejected"); };
    auto rejected=[&] { expect(writer.submit(f)==CaptureResult::Invalid,"invalid capture was accepted"); };

    fill({0x3000,0x3600,0x3400}); // 1/8, 3/8, 1/4 in exact binary16
    accepted();                              // 0. Old sensor
    output.sensor=profile();
    accepted();                              // 1. Matrix, ordinary Exif
    output.sensor.fullWellElectrons=4096;
    output.sensor.shotNoise=true;
    output.readNoise=2;
    accepted();                              // 2. Photon plus read noise
    accepted();                              // 3. Same scene/sample and seed
    ++output.seed;
    accepted();                              // 4. Same scene and different seed

    output.cfa=CaptureCfa::GBRG;
    output.readNoise=0;
    output.gain={1,1,1};
    output.sensor={};
    output.sensor.fullWellElectrons=1024;
    output.sensor.shotNoise=true;
    fill({0x1400,0x1800,0x1a00});            // mean 1/2/3 electrons
    accepted();                              // 5. Low light
    fill({0,0,0});
    accepted();                              // 6. Dark
    output.readNoise=3;
    accepted();                              // 7. Dark with readout
    output.gain={.5f,.5f,.5f};
    output.readNoise=0;
    fill({0x7bff,0x7bff,0x4000});
    accepted();                              // 8. Saturation before gain

    output.sensor=profile();
    output.sensor.iso=125;
    output.sensor.exposureSeconds=1.e-8;
    output.sensor.focalLengthMm=18.25f;
    output.cfa=CaptureCfa::BGGR;
    output.exposureEV=1.f;
    fill({0xb400,0x3800,0x3400});             // -1/4, 1/2, 1/4
    accepted();                              // 9. Negative linear data
    output.sensor.exposureSeconds=86400.;
    output.sensor.fNumber=.1f;
    output.sensor.response={1,0,0,0,1,0,0,0,1};
    f.timing={};
    accepted();                              // 10. Metadata only, legacy sample-time fallback

    f.timing.inputSeconds=std::numeric_limits<double>::quiet_NaN();
    rejected();
    f.timing={};
    output.sensor.response[1]=std::numeric_limits<float>::infinity();
    rejected();
    output.sensor={}; output.sensor.shotNoise=true;
    rejected();
    writer.finish();
    const auto stats=writer.stats();
    expect(!stats.failed && stats.written==11 && stats.invalid==3 && !stats.pending && !stats.manifestErrors,
           "sensor fixture or invalid input accounting");
    std::cout<<"sensor="<<writer.directory().filename().string()<<"\n";
}

void bench(const fs::path& root,U32 w,U32 h,U32 n,const char* raw,bool serial) {
    expect(w && h && n && w<=4096 && h<=4096 && n<=500,"bench size");
    std::vector<U16> pixels(std::size_t(w)*h*8);
    if(raw) {
        expect(fs::file_size(raw)==pixels.size()*2,"input file must be two stacked raw RGBA16F layers");
        std::ifstream input(raw,std::ios::binary);
        input.read(reinterpret_cast<char*>(pixels.data()),std::streamsize(pixels.size()*2));
        expect(bool(input),"source read failed");
    } else {
        for(std::size_t i=0;i<pixels.size();i+=4) {
            for(unsigned c=0;c<3;++c)
                pixels[i+c]=U16(0x2400+((i*13+311*c)%6144));
            pixels[i+3]=0x3c00;
        }
    }
    for(const char* mode:{"legacy","matrix","photon"}) {
        CaptureFrame f;
        f.width=w;f.height=h;f.rgba=pixels;
        f.outputs.exr=f.outputs.preview=false;
        if(mode[0]!='l') f.outputs.sensor=profile();
        if(mode[0]=='p') {
            f.outputs.sensor.fullWellElectrons=30000;
            f.outputs.sensor.shotNoise=true;
            f.outputs.readNoise=1.5f;
        }
        Capture writer({.directory=root,.mode=CaptureMode::Exact,.parallelOutputs=!serial});
        const auto start=Clock::now();
        for(unsigned i=0;i<n;++i) {
            f.id=i;f.timeSeconds=i/24.;
            expect(writer.submit(f)==CaptureResult::Accepted,"benchmark capture failed");
        }
        writer.finish();
        const double seconds=std::chrono::duration<double>(Clock::now()-start).count();
        auto stats=writer.stats();
        expect(!stats.failed && stats.written==n,"benchmark drain failed");
        std::cout<<"mode="<<mode<<" dims="<<w<<"x"<<h<<" pairs="<<n<<" per_pair_ms="<<1000.*seconds/n
                 <<" fps="<<n/seconds<<" peak_bytes="<<stats.peakPendingBytes
                 <<" plans="<<stats.encodePlans<<" dispatches="<<stats.encodeDispatches
                 <<" tasks="<<stats.encodeTasks<<" workers="<<stats.encodeWorkers
                 <<" take="<<writer.directory().filename().string()<<"\n";
    }
}

void recording(const fs::path& root,const fs::path& file,U32 w,U32 h,U32 pairs,U32 hz,std::uint64_t byteRate) {
    expect(w && h && w<=4096 && h<=4096 && pairs && pairs<=10000 && hz<=480,"recording arguments");
    const std::size_t samples=std::size_t(w)*h*2;
    expect(fs::file_size(file)==samples*12,"expected stacked stereo RGBA16F followed by stereo float32 Z");
    std::vector<U16> color(samples*4);
    std::vector<float> depth(samples);
    std::ifstream input(file,std::ios::binary);
    input.read(reinterpret_cast<char*>(color.data()),std::streamsize(samples*8));
    input.read(reinterpret_cast<char*>(depth.data()),std::streamsize(samples*4));
    expect(bool(input),"incomplete recording fixture");

    CaptureConfig config;
    config.directory=root;
    config.mode=hz?CaptureMode::Realtime:CaptureMode::Exact;
    config.bytesPerSecond=byteRate;
    Capture writer(config);
    CaptureFrame f;
    f.width=w;f.height=h;f.rgba=color;f.depthMeters=depth;
    f.version=1; // The same scene snapshot is sampled at multiple camera times.
    f.outputs.seed=81;
    auto& sensor=f.outputs.sensor;
    sensor.response={.8f,.16f,.04f,.09f,.84f,.07f,.04f,.16f,.8f};
    sensor.iso=200;
    sensor.exposureSeconds=1./48.;
    sensor.fNumber=3.2f;
    sensor.focalLengthMm=42.f;
    sensor.fullWellElectrons=32000;
    sensor.shotNoise=true;
    std::vector<double> cost;
    cost.reserve(pairs);
    const auto start=Clock::now();
    for(U32 i=0;i<pairs;++i) {
        const double seconds=double(i)/(hz?hz:24);
        if(hz) std::this_thread::sleep_until(start+std::chrono::duration<double>(seconds));
        f.id=i;
        f.timeSeconds=seconds;
        f.timing.sampleSeconds=seconds;
        const auto before=Clock::now();
        const auto status=writer.submit(f);
        const auto elapsed=std::chrono::duration<double,std::milli>(Clock::now()-before).count();
        if(status==CaptureResult::Accepted) cost.push_back(elapsed);
        else expect(hz && status==CaptureResult::Dropped,"unexpected capture rejection");
    }
    writer.finish();
    const double elapsed=std::chrono::duration<double>(Clock::now()-start).count();
    const auto stats=writer.stats();
    expect(stats.written && stats.written==cost.size() && stats.written+stats.dropped==pairs &&
           !stats.failed && !stats.invalid && !stats.pending && !stats.manifestErrors &&
           stats.peakPending<=config.queueDepth && stats.peakPendingBytes<=config.maxQueuedBytes,
           "continuous recording accounting failed");
    std::sort(cost.begin(),cost.end());
    auto percentile=[&](unsigned p) {return cost[(p*cost.size()+99)/100-1];};
    std::cout<<"recording="<<writer.directory().filename().string()
             <<" written="<<stats.written<<" dropped="<<stats.dropped
             <<" peak_bytes="<<stats.peakPendingBytes
             <<" peak_snapshot_bytes="<<stats.peakSnapshotBytes<<" reused="<<stats.reusedSnapshots
             <<" submit_p50_ms="<<percentile(50)<<" submit_p95_ms="<<percentile(95)
             <<" submit_p99_ms="<<percentile(99)<<" submit_max_ms="<<cost.back()
             <<" elapsed_s="<<elapsed<<" fps="<<stats.written/elapsed
             <<" image_bytes="<<stats.bytesWritten<<"\n";
}

} // namespace

int main(int argc,char** argv) {
    try {
        const bool serial=argc>=6&&std::string_view(argv[argc-1])=="--serial";
        if(serial)--argc;
        if(argc==2) fixture(argv[1]);
        else if((argc==8||argc==9) && std::string_view(argv[2])=="--record")
            recording(argv[1],argv[3],U32(std::stoul(argv[4])),U32(std::stoul(argv[5])),
                      U32(std::stoul(argv[6])),U32(std::stoul(argv[7])),argc==9?std::stoull(argv[8]):0);
        else if(argc==5 || argc==6) bench(argv[1],U32(std::stoul(argv[2])),U32(std::stoul(argv[3])),
                                         U32(std::stoul(argv[4])),argc==6?argv[5]:nullptr,serial);
        else throw std::invalid_argument("expected root [width height count [rgba16f] [--serial]]");
        return 0;
    } catch(const std::exception& e) {
        std::cerr<<"Sensor regression failed: "<<e.what()<<"\n";
        return 1;
    }
}
