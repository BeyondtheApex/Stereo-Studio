#include "bridge/Records.hpp"
#include "gpu/Device.hpp"
#include "../../gpu/QueueGate.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

namespace {
using namespace studio;
using namespace studio::render;
using Path=std::filesystem::path;
using Clock=std::chrono::steady_clock;
using Row=std::array<uint32_t,4>;
using Inputs=std::array<Input,3>;
constexpr uint32_t slots=3;
double elapsed(Clock::time_point a,Clock::time_point b){
    return std::chrono::duration<double,std::milli>(b-a).count();
}
template<class F> void reject(F&& f){
    try{f();}catch(const std::exception&){return;}
    throw std::runtime_error("Expected a rejected publication");
}
auto bytes(const Row& r){return std::as_bytes(std::span(r));}
struct Snapshot {
    std::vector<Row> rows;
    Row settings;
};
struct Grid {
    Device& device;
    runtime::Host& host;
    const uint32_t capacity,width,height,pitchX,pitchY;
    uint32_t live;
    Plan plan;
    Executor renderer;
    bridge::Records source;
    Table settings;
    std::vector<entities::Handle> owners;
    std::vector<Row> data;
    Row style{};
    Grid(Device& d,runtime::Host& h,const Path& path,bool small)
        :device(d),host(h),capacity(small?67:4097),width(small?128:1920),height(small?64:1080),
         pitchX(small?14:24),pitchY(small?6:16),live(capacity),plan(Plan::load(path)),
         renderer(d,plan,slots),source(d,plan,"tiles",h,"tiles","sensor-v1",16,slots,"tiles.length"),
         settings(d,plan,"settings",16,slots),data(capacity){
        auto initial=host.records(source.column());
        auto parts=host.owners(source.column());
        ensure(initial.data.size()==data.size()*sizeof(Row)&&parts.size()==data.size(),"Incomplete grid");
        owners.assign(parts.begin(),parts.end());
        std::memcpy(data.data(),initial.data.data(),initial.data.size());
        for(uint32_t i=0;i<capacity;++i){
            const auto cols=small?8u:65u;
            ensure(data[i]==Row{i%cols,i/cols,i+1,0},"Incorrect world seed");
        }
        source.reserve(slots);
        settings.reserve(slots);
    }
    void resize(uint32_t n){
        ensure(n<=capacity,"Excess ECS rows");
        while(live>n)ensure(host.remove(source.column(),owners[--live]),"Missing row");
        while(live<n){
            host.put(source.column(),owners[live],bytes(data[live]));
            ++live;
        }
    }
    // 120 Hz logic and one publication per 90 Hz presentation sample.
    // No pacing or sleep in the independent throughput experiment.
    void step(uint32_t i,bool invalid=false,uint32_t limit=UINT32_MAX){
        for(uint32_t tick=i*4/3;tick<(i+1)*4/3;++tick){
            auto t=host.step();
            ensure(t.version.sequence==tick+1&&t.seconds==double(tick+1)/120.,"Clock drift");
            if(live){
                auto at=(tick*97)%live;
                data[at][3]=tick+1;
                host.put(source.column(),owners[at],bytes(data[at]));
            }
        }
        style={i+1,uint32_t(invalid),limit,0};
    }
    Inputs bind(uint32_t i,bool verify){
        auto table=source.sample(host).value();
        ensure(table.count==live,"Wrong live row count");
        auto pair=table.counted();
        auto constants=settings.write({1,i+1},bytes(style)).value();
        if(verify){
            reject([&]{constants.counted();});
            auto broken=table;
            ++broken.length->producer.version;
            reject([&]{broken.counted();});
            broken=table;
            broken.length=constants.records;
            reject([&]{broken.counted();});
            auto repeat=source.sample(host).value();
            ensure(repeat.records.lease==pair[0].lease&&repeat.length->lease==pair[1].lease,
                   "Repeated ECS acquisition copied source data");
        }
        return {pair[0],pair[1],constants.records};
    }
    void retire(Receipt frame){
        STUDIO_VK(device.wait(frame.point,10'000'000'000ull));
        ensure(renderer.ready(frame),"Late flow receipt");
    }
    Snapshot snapshot()const{return {{data.begin(),data.begin()+live},style};}
    void compare(Receipt frame,const Snapshot& snapshot,const Path& folder={}){
        retire(frame);
        auto read=[&](const char* name){return renderer.read(frame,plan.output(name)).value();};
        auto equal=[&](const char* name,const auto& values){
            auto got=read(name);
            auto expected=std::as_bytes(std::span(values));
            ensure(std::ranges::equal(got,expected),std::string("Incorrect ECS output ")+name);
        };
        const auto& config=snapshot.settings;
        const bool rejected=config[1]!=0;
        const uint32_t count=rejected?0:std::min(uint32_t(snapshot.rows.size()),config[2]);
        equal("status",std::array{count,uint32_t(rejected)});
        std::vector<Row> transformed(capacity);
        std::vector<uint32_t> pixels(size_t(width)*height*2);
        for(uint32_t i=0;i<count;++i){
            auto& p=transformed[i]=snapshot.rows[i];
            p[3]=((p[2]^(p[3]+config[0]))&2047)+1;
            for(uint32_t eye=0;eye<2;++eye){
                const uint32_t id=p[2]|(p[3]<<16)|((eye+1)<<29);
                auto x=p[0]*pitchX+1+2*eye,y=p[1]*pitchY+1;
                ensure(x+pitchX-4<=width&&y+pitchY-2<=height,"CPU limits");
                for(uint32_t row=0;row<pitchY-2;++row)
                    std::fill_n(pixels.begin()+((eye*height+y+row)*width+x),pitchX-4,id);
            }
        }
        equal("rows",transformed);
        equal("image",pixels);
        if(!folder.empty()){
            auto image=read("image");
            std::ofstream f(folder/"pixels.bin",std::ios::binary);
            f.write(reinterpret_cast<const char*>(image.data()),image.size());
            ensure(f.good(),"Cannot save image");
        }
    }
};
void verify(Grid& g,const Path& out){
    const auto n=g.capacity;
    const std::array counts{0u,1u,63u,64u,65u,n-1,n,n,n,65u,1u,n};
    std::array<Receipt,slots> receipts{};
    std::array<Snapshot,slots> expected;
    reject([&]{g.resize(n+1);});
    for(uint32_t first=0;first<counts.size();first+=slots){
        gpu::test::QueueGate delayed(g.device);
        delayed.hold();
        for(uint32_t j=0;j<slots;++j){
            auto i=first+j;
            g.resize(counts[i]);
            g.step(i,i==7,i==8?5:UINT32_MAX);
            auto args=g.bind(i,true);
            if(!i){
                auto invalid=args;invalid[1]=args[0];
                reject([&]{g.renderer.execute(j,invalid);});
                invalid=args;
                invalid[1].view.bytes=8;
                reject([&]{g.renderer.execute(j,invalid);});
            }
            receipts[j]=g.renderer.execute(j,args).value();
            expected[j]=g.snapshot();
        }
        for(auto r:receipts)ensure(!g.renderer.ready(r),"Slot retired through a blocked queue");
        ensure(!g.settings.write({1,first+slots+1},bytes(g.style)),"In-flight settings overwritten");
        delayed.afterSubmit();
        delayed.release();
        for(uint32_t j=0;j<slots;++j)
            g.compare(receipts[j],expected[j],first+j+1==counts.size()?out:Path{});
    }
    ensure(g.source.costs().hits==counts.size()&&g.settings.costs().busy==4,"Unverified slot lifetime");
    std::cout<<"verified images=12 delayed=12 rejected=1 clips=1 zero=1 tails=3\n";
}
void reinstall(Device& d,const Path& root){
    runtime::Host host;
    host.load(root/"SmallWorld.ir.json");
    Grid old(d,host,root/"SmallExternal.ir.json",true);
    old.resize(65);
    old.step(0);
    auto args=old.bind(0,true);
    auto state=old.snapshot();
    gpu::test::QueueGate delayed(d);
    delayed.hold();
    auto submitted=old.renderer.execute(0,args).value();
    args={};
    reject([&]{host.load(root/"BadWorld.ir.json");});
    ensure(old.source.sample(host)->count==65,"Failed install lost the current ECS");
    host.load(root/"LargeWorld.ir.json");
    reject([&]{old.source.sample(host);});
    reject([&]{bridge::Records wrong(d,old.plan,"tiles",host,"tiles","sensor-v1",16,slots,"tiles.length");});
    Grid next(d,host,root/"Large.ir.json",false);
    next.step(0);
    auto large=next.bind(0,true);
    reject([&]{old.renderer.execute(1,large);});
    auto updated=next.renderer.execute(0,large).value();
    ensure(!old.renderer.ready(submitted)&&!next.renderer.ready(updated),"Early reinstall retirement");
    delayed.afterSubmit();delayed.release();
    host.close();
    old.compare(submitted,state);
    next.compare(updated,next.snapshot());
    std::cout<<"reinstall small=67 large=4097 failed=1 retained=2\n";
}
struct Time {double frame{},wait{},logic{},bind{},record{},gpu{};};
uint64_t ownerCycles(){
#ifdef _WIN32
    ULONG64 cycles{};
    ensure(QueryThreadCycleTime(GetCurrentThread(),&cycles)!=0,"No owner cycle counter");
    return cycles;
#else
    throw std::runtime_error("Clock cost needs a Windows thread counter");
#endif
}
void sample(Grid& g,const Path& out,uint32_t warm,uint32_t count,bool ticks,bool meter){
    if(ticks){
        g.renderer.enableTiming();
        g.renderer.enableTiming();
    }
    std::vector<Time> rows(warm+count);
    std::array<Receipt,slots> receipts{};
    auto finish=[&](uint32_t i){
        const auto r=receipts[i%slots];
        g.retire(r);
        if(ticks)rows[i].gpu=g.renderer.gpuMilliseconds(r).value();
    };
    Costs initial;
    uint64_t first{};
    Clock::time_point start{};
    auto previous=Clock::now();
    for(uint32_t i=0;i<rows.size();++i){
        if(i==warm){
            initial=g.renderer.costs();
            if(meter){first=ownerCycles();start=Clock::now();}
        }
        auto begin=Clock::now();
        if(i>=slots)finish(i-slots);
        auto ready=Clock::now();
        g.step(i);
        auto stepped=Clock::now();
        auto args=g.bind(i,false);
        auto bound=Clock::now();
        receipts[i%slots]=g.renderer.execute(i%slots,args,{},HostCopies::Omit).value();
        auto end=Clock::now();
        rows[i]={elapsed(previous,end),elapsed(begin,ready),elapsed(ready,stepped),elapsed(stepped,bound),elapsed(bound,end)};
        previous=end;
    }
    if(meter){
        // The measured interval retires one receipt per submitted frame.
        // Exclude final draining, CSV formatting and device destruction.
        const auto wall=elapsed(start,Clock::now());
        const auto last=ownerCycles();
        ensure(last>first&&wall>0,"Clock interval did not advance");
        std::cout<<"timestamp_samples="<<count<<" owner_cycles="<<(last-first)<<" wall_ms="<<wall<<'\n';
    }
    for(uint32_t i=uint32_t(rows.size())-slots;i<rows.size();++i)finish(i);
    auto c=g.renderer.costs();
    ensure(!c.resources.uploadBytes&&!c.resources.readbackBytes&&!c.resources.copiedBytes&&
           c.resources.allocations==initial.resources.allocations&&c.guardBuilds==initial.guardBuilds&&
           c.pipelineBuilds==initial.pipelineBuilds&&c.descriptorWrites==initial.descriptorWrites,
           "Unexpected transfer, allocation or rebind");
    std::ofstream f(out/"samples.csv");
    f<<"index,frame_ms,wait_ms,logic_ms,bind_ms,record_ms,gpu_ms\n";f.precision(10);
    for(uint32_t i=warm;i<rows.size();++i){
        auto& t=rows[i];
        f<<i<<','<<t.frame<<','<<t.wait<<','<<t.logic<<','<<t.bind<<','<<t.record<<','<<t.gpu<<'\n';
    }
    ensure(f.good(),"Cannot save flow samples");
}
void run(Device& device,const Path& root,std::string_view phase,bool direct,std::string_view kind,const Path& out,
         uint32_t warm,uint32_t frames){
    if(kind=="reinstall"){reinstall(device,root);return;}
    runtime::Host host;
    const bool small=phase=="small";
    std::string name=small?"Small":"Large";
    host.load(root/(name+"World.ir.json"));
    Grid g(device,host,root/(name+(direct?"Direct.ir.json":".ir.json")),small);
    if(phase=="sparse")g.resize(65);
    if(kind=="verify")verify(g,out);
    else sample(g,out,warm,frames,kind=="ticks"||kind=="diagnostic"||kind=="cost",kind=="cost");
    auto c=g.renderer.costs();auto a=g.source.costs();auto b=g.settings.costs();
    auto n=kind=="verify"?12:warm+frames;
    ensure(c.draws==n&&c.dispatches==3*n&&c.submissions==n&&c.guardDispatches==(direct?0:2*n)&&
           a.pages==slots&&b.pages==slots&&a.publications==n&&b.publications==n,"Incorrect command or source counts");
    std::cout<<"flow frames="<<n<<" steps="<<host.version().sequence<<" capacity="<<g.capacity<<" active="<<g.live
             <<" draws="<<c.draws<<" dispatches="<<c.dispatches<<" guards="<<c.guardDispatches
             <<" submits="<<c.submissions<<" descriptors="<<c.descriptorWrites<<" barriers="<<c.graph.batches
             <<" pages="<<a.pages+b.pages<<" rowsBytes="<<a.uploadedBytes<<" settingsBytes="<<b.uploadedBytes
             <<" ranges="<<a.ranges+b.ranges<<" comparedBytes="<<a.comparedBytes+b.comparedBytes
             <<" peakBytes="<<c.resources.peakBytes<<" reads="<<c.resources.readbackBytes<<'\n';
}
}
int main(int argc,char** argv)try{
    ensure(argc==8,"Expected input folder, population, route, mode, output, warmup, frames");
    std::string_view phase=argv[2],route=argv[3],kind=argv[4];
    auto warm=std::stoul(argv[6]),count=std::stoul(argv[7]);
    ensure((phase=="small"||phase=="sparse"||phase=="dense")&&(route=="direct"||route=="indirect")&&
           (kind=="time"||kind=="verify"||kind=="api"||kind=="ticks"||kind=="reinstall"||kind=="diagnostic"||kind=="cost")&&
           warm>=slots&&warm<=65535&&count&&count<=65535,"Unexpected workload");
    Device device;
    device.init({},kind=="verify"||kind=="reinstall"||kind=="diagnostic",UINT32_MAX,14);
    run(device,argv[1],phase,route=="direct",kind,argv[5],warm,count);
    device.destroy();
    ensure(!device.validationErrors&&!device.validationWarnings,"Flow validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::cerr<<"Flow: "<<e.what()<<'\n';
    return 1;
}
