// This file is also built unmodified against the frozen pre-extension tree.
#include "gpu/Device.hpp"
#include "renderer/Plan.hpp"
#ifndef STUDIO_COST_PLAIN
#include "Direct.hpp"
#endif
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#endif

namespace {
using namespace studio;
using namespace studio::render;
using Clock=std::chrono::steady_clock;
using Time=Clock::time_point;
uint64_t ns(Time start,Time end=Clock::now()){
    return std::chrono::duration_cast<std::chrono::nanoseconds>(end-start).count();
}
struct Options {
    bool direct,queue,off,validate,timing;
    uint32_t count,warm,frames,periodUs{};
};
struct Row {
    uint64_t active{},wait{},wall{},latency{};
    double gpu{},external{};
};
struct Result {
    uint64_t planNs{},prepareNs{},firstNs{},drainNs{},releaseNs{},verifiedBytes{};
    std::vector<Row> rows;
    Costs base{},final{};
};
constexpr uint32_t depth=3;
struct Pending {Receipt receipt;Time start;uint32_t sequence;};

struct Host {
    Device& device;
    const Options& options;
    std::unique_ptr<Executor> run;
#ifndef STUDIO_COST_PLAIN
    std::unique_ptr<fixture::Direct> direct;
#endif
    Host(Device& d,const Options& o,const Plan& p):device(d),options(o){
#ifndef STUDIO_COST_PLAIN
        if(o.direct){
            direct=std::make_unique<fixture::Direct>(d,p,o.queue,o.count);
            if(o.timing)direct->enableTiming();
            return;
        }
#endif
        run=std::make_unique<Executor>(d,p,depth);
        if(o.timing)run->enableTiming();
    }
    Receipt submit(uint32_t slot,uint32_t sequence){
        const auto copies=options.validate?HostCopies::Requested:HostCopies::Omit;
#ifndef STUDIO_COST_PLAIN
        Sample sample{41,3,sequence,double(sequence)/90.,int64_t(sequence)*11111111};
        if(direct)return direct->run(slot,options.validate,sample);
        return run->execute(slot,{},{},copies,options.off?nullptr:&sample).value();
#else
        return run->execute(slot,{},{},copies).value();
#endif
    }
    bool ready(Receipt r){
#ifndef STUDIO_COST_PLAIN
        if(direct)return direct->ready(r);
#endif
        return run->ready(r);
    }
    Costs costs()const{
#ifndef STUDIO_COST_PLAIN
        if(direct)return direct->costs();
#endif
        return run->costs();
    }
    std::span<const std::byte> read(Receipt r,uint32_t index){
#ifndef STUDIO_COST_PLAIN
        if(direct)return direct->read(r,index);
#endif
        return run->read(r,index).value();
    }
    void gpu(Receipt r,Row& row){
#ifndef STUDIO_COST_PLAIN
        if(options.queue)row.external=direct?direct->queueGpu(r):run->externalMilliseconds(r).value();
        if(direct){row.gpu=direct->gpu(r);return;}
#endif
        row.gpu=run->gpuMilliseconds(r).value();
    }
};

// An arithmetic oracle also guards against matching stale reads on both sides.
uint64_t verify(Host& host,const Plan& plan,Receipt r,uint32_t sequence){
    const auto& ir=plan.description();
    uint64_t bytes=0;
    const auto ordinal=host.options.off?1u:sequence;
    for(uint32_t eye=0;eye<host.options.count;++eye){
        std::string id(1,char('A'+eye));
        auto image=host.read(r,plan.output("image"+id));
        auto counters=host.read(r,plan.output("stats"+id));
        auto base=eye*4u;
        const auto& src=ir.resources.at(base).initial.value();
        auto key=ir.resources.at(base+1).initial.value().front();
        uint32_t expected[]{uint32_t(src.size()),key*ordinal,ordinal,key};
        ensure(counters.size()==sizeof(expected)&&!std::memcmp(counters.data(),expected,sizeof(expected)),
               "Filter history or guide mismatch");
        ensure(image.size()==src.size()*4,"Filter output size mismatch");
        for(size_t i=0;i<src.size();++i){
            const uint32_t c=src[i];
            const uint32_t pixel=((c+key)&255)|(((c>>8)+7)&255)<<8|(((c>>16)+ordinal)&255)<<16|0xff000000u;
            ensure(!std::memcmp(image.data()+i*4,&pixel,4),"Filter pixel mismatch");
        }
        bytes+=image.size()+counters.size();
    }
    return bytes;
}

#ifndef STUDIO_COST_PLAIN
void failures(Device& d,const std::filesystem::path& root){
    for(uint32_t fault=1;fault<=3;++fault){
        auto plan=Plan::load(root/("Cancel"+std::to_string(fault)+".ir.json"));
        Options options{false,true,false,true,false,20,6,9};
        Host host(d,options,plan);
        auto issue=[&](uint32_t slot,uint32_t n){
            auto receipt=host.submit(slot,n);
            STUDIO_VK(d.wait(receipt.point,10'000'000'000ull));
            ensure(host.ready(receipt),"Split receipt did not retire");
            return receipt;
        };
        auto first=issue(0,1);
        verify(host,plan,first,1);
        bool failed=false;
        try{(void)issue(1,2);}
        catch(const std::runtime_error& e){
            auto cause=fault==1?"not queued":fault==2?"cancelled after enqueue":"generation isolated";
            failed=std::string_view(e.what()).find(cause)!=std::string_view::npos;
        }
        ensure(failed,"Expected a failing middle adapter");
        STUDIO_VK(d.wait(d.submittedPoint(),10'000'000'000ull));
        verify(host,plan,first,1);
        auto costs=host.costs();
        auto& a=costs.extensions;
        ensure(costs.submissions==1&&a.hostPrefixes==2&&a.cancelled==9&&a.submitted==20&&
               a.quarantines==(fault==3?20:0)&&a.recoverySubmissions==uint32_t(fault!=3)&&
               a.gpuWaits==(fault==3?20:fault==1?28:29),"Incorrect coalesced return accounting");
        if(fault==3){
            for(int i=0;i<250&&!host.run->queueIdle();++i)std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ensure(host.run->queueIdle(),"Orphaned queue receipt");
        }else{
            auto retry=issue(1,3);verify(host,plan,retry,1);
            auto after=issue(2,4);verify(host,plan,after,2);
        }
    }
}
#endif

void sampleBlock(Device& device,const Options& o,const Plan& plan,Host& host,Result& result,uint32_t offset){
    result.rows.resize(o.frames);
    std::array<Pending,depth> ring{};
    auto retire=[&](Pending& p,Time done){
        auto& r=p.receipt;
        ensure(host.ready(r),"Receipt missing after wait");
        if(o.validate)result.verifiedBytes+=verify(host,plan,r,offset+p.sequence);
        if(p.sequence>o.warm){
            auto& row=result.rows[p.sequence-o.warm-1];
            row.latency=ns(p.start,done);
            if(o.timing)host.gpu(r,row);
        }
    };
    auto wait=[&](const Pending& p){
        STUDIO_VK(device.wait(p.receipt.point,10'000'000'000ull));
    };
    auto next=Clock::now();
    for(uint32_t i=0;i<o.warm+o.frames;++i){
        // Optional fixed launch cadence for calibration. Pacing is outside
        // the measured interval. Slot waits and all submission work stay in it.
        if(o.periodUs){
            while(Clock::now()<next){
#ifdef _WIN32
                YieldProcessor();
#endif
            }
            next=Clock::now()+std::chrono::microseconds(o.periodUs);
        }
        if(i==o.warm)result.base=host.costs();
        auto k=i%depth;
        auto& prior=ring[k];
        auto t0=Clock::now();
        if(prior.sequence)wait(prior);
        auto t1=Clock::now();
        if(prior.sequence)retire(prior,t1);
        prior={host.submit(k,offset+i+1),t0,i+1};
        auto t2=Clock::now();
        if(i==0)result.firstNs=ns(t1,t2);
        if(i>=o.warm){
            auto& row=result.rows[i-o.warm];
            row.wait=ns(t0,t1);row.active=ns(t1,t2);row.wall=ns(t0,t2);
        }
    }
    const auto start=Clock::now();
    for(uint32_t i=0;i<depth;++i){
        auto& pending=ring[(o.warm+o.frames+i)%depth];
        wait(pending);retire(pending,Clock::now());
    }
    result.drainNs=ns(start);
    result.final=host.costs();
}

Result measure(Device& device,const Options& o,const std::filesystem::path& doc){
    Result result;
    auto start=Clock::now();
    auto plan=Plan::load(doc);
    result.planNs=ns(start);
    start=Clock::now();
    auto host=std::make_unique<Host>(device,o,plan);
    result.prepareNs=ns(start);
    sampleBlock(device,o,plan,*host,result,0);
    start=Clock::now();host.reset();result.releaseNs=ns(start);
    return result;
}

#ifndef STUDIO_COST_PLAIN
// Keep both contexts alive. Drain only their three in-flight slots before
// switching. Each lane advances its own history through warmup and measurement.
void interleave(Device& device,const Options& first,const std::filesystem::path& doc,
                uint32_t groups,std::vector<Result>& runs){
    auto second=first;
    second.direct=!first.direct;
    auto plan=Plan::load(doc);
    Host a(device,first,plan),b(device,second,plan);
    uint32_t offsets[2]{};
    runs.reserve(groups*4);
    for(uint32_t group=0;group<groups;++group){
        for(uint32_t pos=0;pos<4;++pos){
            // ABBA then BAAB balances both order and the two repeated halves.
            const bool lane=(pos==1||pos==2)!=bool(group%2);
            auto& host=lane?b:a;
            auto& row=runs.emplace_back();
            sampleBlock(device,host.options,plan,host,row,offsets[lane]);
            offsets[lane]+=first.warm+first.frames;
        }
    }
}
#endif

void dump(std::ostream& out,const Result& r){
    const auto& b=r.base;
    const auto& c=r.final;
    out<<"{\"prepareNs\":"<<r.prepareNs;
#define VALUE(key,x) out<<",\"" #key "\":"<<(x)
#define FIELD(x) VALUE(x,r.x)
#define DELTA(x) VALUE(x,c.x-b.x)
#define TOTAL(x) VALUE(x,c.x)
    FIELD(planNs);FIELD(firstNs);FIELD(drainNs);FIELD(releaseNs);FIELD(verifiedBytes);
    DELTA(submissions);DELTA(dispatches);DELTA(draws);DELTA(copies);
    DELTA(resources.copiedBytes);DELTA(resources.readbackBytes);DELTA(resources.uploadBytes);
    DELTA(resources.views);DELTA(resources.allocations);
    TOTAL(resources.peakBytes);TOTAL(graph.tasks);TOTAL(graph.resources);TOTAL(graph.batches);
    TOTAL(graph.imageBarriers);TOTAL(graph.bufferBarriers);TOTAL(graph.coalesced);
    VALUE(initialUpload,b.resources.uploadBytes);
#ifndef STUDIO_NO_EXTENSIONS
    TOTAL(extensions.loadNs);TOTAL(extensions.createNs);TOTAL(extensions.libraries);
    TOTAL(extensions.created);TOTAL(extensions.instances);TOTAL(extensions.importedHandles);
    TOTAL(extensions.importedBytes);TOTAL(extensions.persistentBytes);TOTAL(extensions.workspaceBytes);
    DELTA(extensions.calls);DELTA(extensions.submitted);DELTA(extensions.resets);
    DELTA(extensions.dispatches);DELTA(extensions.internalBarriers);
    DELTA(extensions.copyBytes);DELTA(extensions.historyBarriers);
    DELTA(extensions.ownershipBarriers);DELTA(extensions.queueSubmissions);
    DELTA(extensions.hostPrefixes);DELTA(extensions.recoverySubmissions);DELTA(extensions.gpuWaits);
#endif
#undef TOTAL
#undef DELTA
#undef FIELD
#undef VALUE
    out<<",\"samples\":[";
    bool comma=false;
    for(auto& row:r.rows){
        if(comma)out<<",\n";
        comma=true;
        out<<'['<<row.active<<','<<row.wait<<','<<row.wall<<','<<row.latency<<','<<row.gpu<<','<<row.external<<']';
    }
    out<<"]}";
}
}

int main(int argc,char** argv)try{
#ifndef STUDIO_COST_PLAIN
    if(argc==3&&std::string_view(argv[1])=="--cancel"){
        Device d;
        d.init({},true,UINT32_MAX,14);
        failures(d,argv[2]);
        d.destroy();
        ensure(!d.validationErrors&&!d.validationWarnings,"Cancellation validation diagnostics");
        return 0;
    }
#endif
    const bool paired=argc==13&&std::string_view(argv[12])=="--interleave";
    ensure(argc==10||argc==12||paired,"Expected route, count, document pair, mode, warmup, frames, replacements, output");
    const std::string_view route=argv[1],mode=argv[5];
    const bool off=route=="off";
    ensure(off||route=="static"||route=="dll"||route=="cross"||route=="plugin","Unknown route");
    ensure(mode=="validate"||mode=="measure"||mode=="gpu","Unknown phase");
#ifdef STUDIO_COST_PLAIN
    ensure(off&&!paired,"The frozen renderer only runs ordinary plans");
#endif
    const auto count=uint32_t(std::stoul(argv[2])),changes=uint32_t(std::stoul(argv[8]));
    Options o{route=="static"||route=="cross",route=="cross"||route=="plugin",off,
        mode=="validate",mode=="gpu",count,uint32_t(std::stoul(argv[6])),uint32_t(std::stoul(argv[7]))};
    ensure((count==1||count==2||count==20)&&o.warm>=depth&&o.warm<=100000&&
           o.frames>=depth&&o.frames<=100000&&changes<=100,"Invalid measurement size");
    if(paired)ensure(!off&&!o.timing&&changes>0&&changes%2==0&&(o.warm+o.frames)%depth==0&&
                     uint64_t(changes)*4*(o.warm+o.frames)<=250000&&std::string_view(argv[3])==argv[4],
                     "Interleaving requires even groups on one plan and whole slot cycles");
    Device d;
    d.init({},o.validate,UINT32_MAX,14);
    const int cpu=argc>=12?std::stoi(argv[10]):-1;
    o.periodUs=argc>=12?uint32_t(std::stoul(argv[11])):0;
    ensure(cpu>=-1&&cpu<64&&o.periodUs<=12000,"Invalid timing controls");
#ifdef _WIN32
    if(cpu>=0)ensure(SetThreadAffinityMask(GetCurrentThread(),DWORD_PTR(1)<<cpu)!=0,"Cannot pin timing thread");
#else
    ensure(cpu<0,"Thread selection requires Win32");
#endif
    const auto& p=d.props;
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&id};
    vkGetPhysicalDeviceProperties2(d.gpu,&info);
    uint64_t luid{};
    if(id.deviceLUIDValid)std::memcpy(&luid,id.deviceLUID,sizeof(luid));
    std::vector<Result> attempts;
#ifndef STUDIO_COST_PLAIN
    if(paired)interleave(d,o,argv[3],changes,attempts);
    else
#endif
    {
        attempts.reserve(1+changes);
        for(uint32_t i=0;i<=changes;++i)attempts.emplace_back(measure(d,o,argv[3+i%2]));
    }
    std::ofstream out(argv[9],std::ios::binary);
    out<<"{\"device\":\""<<p.deviceName<<"\",\"luid\":"<<luid<<",\"driver\":"<<p.driverVersion
       <<",\"api\":"<<p.apiVersion<<",\"route\":\""<<route<<"\",\"phase\":\""<<mode
       <<"\",\"slots\":"<<depth<<",\"views\":"<<count<<",\"warm\":"<<o.warm
       <<",\"cpuIndex\":"<<cpu<<",\"periodUs\":"<<o.periodUs
       <<",\"frames\":"<<o.frames;
    if(paired)out<<",\"interleavedGroups\":"<<changes;
    out<<",\"runs\":[";
    for(size_t i=0;i<attempts.size();++i){
        if(i)out<<",\n";
        dump(out,attempts[i]);
    }
    out<<"]}\n";out.close();
    ensure(out.good(),"Could not write samples");
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Measurement validation diagnostics");
    return 0;
}catch(const std::exception& e){
    std::cerr<<"Measurement: "<<e.what()<<'\n';
    return 1;
}
