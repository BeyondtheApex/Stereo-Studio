#include <capture/Sequence.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace studio;
using U8 = std::uint8_t;
using U32 = std::uint32_t;
using Clock = std::chrono::steady_clock;

void check(bool ok,const char* message) {
    if(!ok) throw std::runtime_error(message);
}

template<class F>
void invalid(F&& fn) {
    try { fn(); } catch(const std::invalid_argument&) { return; }
    throw std::runtime_error("SequenceWriter accepted a bad configuration or input");
}

void submit(SequenceWriter& writer,const fs::path& dir,U32 id) {
    const U32 w=id==1?1u:129u+id*7u;
    const U32 h=id==1?1u:51u+id;
    const U32 layers=id%3==0?1u:2u;
    std::vector<U8> data(w*h*layers*4);
    for(U32 layer=0;layer<layers;++layer) for(U32 y=0;y<h;++y) for(U32 x=0;x<w;++x) {
        auto* pixel=data.data()+4*((layer*h+y)*w+x);
        pixel[0]=U8(x*3+id);
        pixel[1]=U8(y*7+layer*41);
        pixel[2]=U8(x+y*2+31*layer);
        pixel[3]=U8(x*5+y*9+layer*17);
    }
    check(writer.submit(dir/("f"+std::to_string(id)+".png"),w,h,data,layers),"lost exact frame");
    std::ranges::fill(data,U8{0});
}

void exact(const fs::path& dir) {
    SequenceConfig config;
    config.queueDepth=3;
    config.maxQueuedBytes=200'000;
    SequenceWriter writer(config);
    writer.flush();
    auto producer=[&](U32 start) {
        for(U32 i=start;i<=16;i+=2) submit(writer,dir,i);
    };
    auto first=std::async(std::launch::async,producer,1u);
    producer(2u);
    first.get();
    writer.flush();
    const auto stats=writer.stats();
    check(stats.accepted==16 && stats.written==16 && !stats.dropped && !stats.failed,"exact accounting");
    check(!stats.pending && stats.peakPending<=config.queueDepth && stats.peakPendingBytes<=config.maxQueuedBytes,
          "queue depth or capacity exceeded");
    check(stats.bytesWritten>1000,"missing encoded byte counter");

    const auto kept=fs::file_size(dir/"f1.png");
    submit(writer,dir,1);
    bool error=false;
    try {writer.flush();}
    catch(const std::runtime_error& e) {error=std::string(e.what()).find("f1.png")!=std::string::npos;}
    check(error && fs::file_size(dir/"f1.png")==kept,"old image overwritten or missing async diagnostic");
    writer.flush();
    std::ofstream(dir/"f17-right.png",std::ios::binary) << "old";
    submit(writer,dir,17);
    try {writer.flush();} catch(const std::runtime_error&) {}
    check(!fs::exists(dir/"f17.png") && fs::file_size(dir/"f17-right.png")==3,"orphan left eye or clobbered right eye");
    submit(writer,dir/"f3.png",1);
    try {writer.flush();} catch(const std::runtime_error&) {}
    check(writer.stats().failed==3,"expected three explicit failures");
    submit(writer,dir,18);
    writer.flush();
    check(writer.stats().written==17 && writer.stats().pending==0,"writer could not recover");
    for(const auto& entry:fs::directory_iterator(dir))
        check(!entry.is_directory(),"leaked sequence staging directory");
}

void unicodePaths(const fs::path& dir) {
    const fs::path folder=dir/u8"逐帧 输出 🎞";
    const fs::path file=folder/u8"双 眼.png";
    const std::array<U8,8> pair{11,22,33,255,44,55,66,255};
    SequenceWriter writer;
    check(writer.submit(file,1,1,pair),"Unicode sequence rejected");
    writer.flush();
    check(fs::file_size(file)>0 && fs::file_size(folder/u8"双 眼-right.png")>0,"Unicode sequence missing");
    check(writer.submit(file,1,1,pair),"Unicode overwrite submission");
    bool reported=false;
    try {writer.flush();}
    catch(const std::runtime_error& e) {
        const auto bytes=file.generic_u8string();
        reported=std::string(e.what()).find(std::string(reinterpret_cast<const char*>(bytes.data()),bytes.size()))
                 !=std::string::npos;
    }
    check(reported,"expected full UTF-8 path in overwrite error");
}

void realtime(const fs::path& dir) {
    SequenceConfig config;
    config.mode=CaptureMode::Realtime;
    config.queueDepth=1;
    config.workers=1;
    constexpr U32 w=1280,h=720;
    config.maxQueuedBytes=w*h*8;
    std::vector<U8> pixels(w*h*8,127);
    SequenceWriter writer(config);
    U32 lost{};
    for(U32 i=0;i<24;i++)
        lost+=!writer.submit(dir/("f"+std::to_string(i)+".png"),w,h,pixels);
    writer.flush();
    const auto stats=writer.stats();
    check(lost && lost<24 && stats.submitted==24 && stats.written+lost==24 && stats.dropped==lost,
          "realtime accounting or overload handling");
    check(stats.peakPending==1 && stats.peakPendingBytes==pixels.size(),"realtime queue bound");
    check(!stats.pending && !stats.failed,"realtime drain");
    std::cout<<"realtime_packets=24 dropped="<<stats.dropped<<" written="<<stats.written<<"\n";
}

void errors(const fs::path& dir) {
    invalid([]{SequenceWriter bad({.workers=0});});
    SequenceWriter writer({.maxQueuedBytes=16});
    const std::array<U8,24> payload{};
    invalid([&]{writer.submit(dir/"a.png",3,1,payload);});
    invalid([&]{writer.submit(dir/"b.png",1,1,payload,6);});
    invalid([&]{writer.submit(dir/"c.png",1,1,payload);});
    invalid([&]{writer.submit(dir/"d.jpg",1,1,std::span(payload).first(4),1);});
    check(writer.stats().submitted==0,"invalid jobs should never enter the queue");
}

void benchmark(const fs::path& dir,const fs::path& raw,U32 w,U32 h,U32 count,U32 threads) {
    const auto stride=std::size_t(w)*h*8;
    auto bytes=fs::file_size(raw);
    check(stride && bytes>=stride && bytes%stride==0 && bytes<=(1ull<<30),"expected raw RGBA8 layer pairs");
    std::vector<U8> frames(bytes);
    std::ifstream in(raw,std::ios::binary);
    in.read(reinterpret_cast<char*>(frames.data()),std::streamsize(bytes));
    check(bool(in) && count && count<=100000,"benchmark arguments");
    SequenceWriter writer({.workers=threads});
    std::vector<double> submitMs;
    const auto start=Clock::now();
    for(U32 i=0;i<count;++i) {
        auto before=Clock::now();
        const auto index=i%(bytes/stride);
        writer.submit(dir/("f"+std::to_string(i)+".png"),w,h,std::span(frames).subspan(index*stride,stride));
        submitMs.push_back(std::chrono::duration<double,std::milli>(Clock::now()-before).count());
    }
    writer.flush();
    double elapsed=std::chrono::duration<double>(Clock::now()-start).count();
    const auto stats=writer.stats();
    check(stats.written==count && !stats.failed,"benchmark did not finish");
    std::ranges::sort(submitMs);
    std::cout<<"width="<<w<<" height="<<h<<" workers="<<threads<<" pairs="<<count<<" fps="<<count/elapsed
             <<" wall_seconds="<<elapsed<<" worker_ms_per_pair="<<stats.workerMs/count<<" source_bytes="<<stride*count
             <<" png_bytes="<<stats.bytesWritten<<" peak_pending="<<stats.peakPending
             <<" peak_pending_bytes="<<stats.peakPendingBytes<<" submit_p50_ms="<<submitMs[count/2]
             <<" submit_p95_ms="<<submitMs[count*95/100]<<"\n";
}
} // namespace

int main(int argc,char** argv) {
    try {
        check(argc==2 || argc==7,"expected output root [source.rgba width height frameCount workerCount]");
        const auto dir=fs::path(argv[1])/("seq-"+std::to_string(Clock::now().time_since_epoch().count()));
        check(fs::create_directories(dir),"temporary folder exists");
        if(argc==7) {
            benchmark(dir,argv[2],U32(std::stoul(argv[3])),U32(std::stoul(argv[4])),
                      U32(std::stoul(argv[5])),U32(std::stoul(argv[6])));
        } else {
            errors(dir);
            exact(dir/"exact");
            unicodePaths(dir);
            realtime(dir/"realtime");
            {SequenceWriter draining;submit(draining,dir/"shutdown",2);}
            check(fs::exists(dir/"shutdown/f2-right.png"),"destructor did not drain");
        }
        std::cout<<"run="<<dir.filename().string()<<"\n";
        return 0;
    } catch(const std::exception& e) {
        std::cerr<<"Sequence regression failed: "<<e.what()<<"\n";
        return 1;
    }
}
