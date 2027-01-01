#include "renderer/Session.hpp"
#include "gpu/Device.hpp"
#include "gpu/graph/Commands.hpp"
#include "gpu/graph/Resources.hpp"
#include "core/Digest.hpp"
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <wrl/client.h>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <thread>
#include <future>

namespace {
using namespace studio;
using namespace studio::render;
using Root=const std::filesystem::path&;
Sample at(uint64_t seq){return {41,3,seq,double(seq)/90.,int64_t(seq*11111111)};}
void wait(Device& d,gpu::TimelinePoint point){STUDIO_VK(d.wait(point,10'000'000'000ull));}
void check(const std::span<const std::byte> data,uint32_t eye,uint32_t n,bool pixels){
    auto key=11+eye*17;
    if(!pixels){
        const uint32_t expected[]{512,key*n,n,key};
        ensure(data.size()==sizeof(expected)&&!std::memcmp(data.data(),expected,sizeof(expected)),"Cross-API statistics");
    }else{
        ensure(data.size()==2048,"Cross-API pixels");
        const auto* p=reinterpret_cast<const unsigned char*>(data.data());
        for(uint32_t i=0;i<512;++i,p+=4)
            ensure(p[0]==i%32+key&&p[1]==i/32+7&&p[2]==(key*n)%256&&p[3]==255,"Cross-API image or history");
    }
}
void inspect(Executor& e,Receipt r,uint32_t eyes,uint32_t n,uint32_t other=0){
    for(uint32_t eye=0;eye<eyes;++eye)for(uint32_t j=0;j<2;++j)
        check(e.read(r,eye*2+j).value(),eye,eye&&other?other:n,!j);
}
template<class F>void reject(F test,std::string_view expected){
    try{test();}catch(const std::exception& e){
        if(!std::string_view(e.what()).contains(expected))throw;
        std::printf("rejected %s\n",e.what());
        return;
    }
    throw std::runtime_error("Admitted invalid interop operation");
}
void roundTrip(Device& d,Root root,uint32_t eyes,bool timing,bool opaque=false){
    auto path=root/(eyes==1?(opaque?"RelayMono.ir.json":"Mono.ir.json"):
                            (opaque?"Relay.ir.json":"Prism.ir.json"));
    auto plan=Plan::load(path);
    Executor q(d,plan);
    if(timing)q.enableTiming(true);
    const auto initial=q.costs().extensions;
    const auto refs=(eyes*2+2)*3+2;
    ensure(initial.instances==1&&initial.importedHandles==refs&&initial.importedBytes>0,"Queue interop imports");
    double elapsed{},external{};
    for(uint32_t round=0;round<3;++round){
        std::array<Receipt,3> flight;
        for(uint32_t k=0;k<3;++k){
            auto s=at(round*3+k+1);
            auto& r=flight[k];
            r=q.execute(k,{},{},HostCopies::Requested,&s).value();
            ensure(d.issued(r.point)&&r.slot==k,"Cross-API receipt");
            if(k)ensure(r.point.value==flight[k-1].point.value+2,"Unexpected Vulkan queue split");
        }
        wait(d,flight.back().point);
        for(uint32_t k=0;k<3;++k){
            auto r=flight[k];
            ensure(q.ready(r),"Cross-API completion");
            inspect(q,r,eyes,3*round+k+1);
            if(timing){
                auto all=q.gpuMilliseconds(r);
                auto adapter=q.externalMilliseconds(r);
                std::vector<double> segments(q.timedStepCount());
                ensure(all&&adapter&&*all>0&&*adapter>=0&&q.stepMilliseconds(r,segments)&&
                       segments.size()==size_t(eyes+2),"Per-segment retired timing");
                elapsed+=*all;external+=*adapter;
            }
        }
    }
    auto state=q.costs();
    auto a=state.extensions;
    ensure(state.submissions==9&&a.submitted==9&&a.hostPrefixes==9&&a.queueSubmissions==9&&a.gpuWaits==9&&
           a.calls==9&&a.dispatches==eyes*9&&a.importedHandles==refs&&a.created==1&&!a.copyBytes&&
           !state.resources.copiedBytes&&state.resources.uploadBytes==3*eyes*4&&
           state.resources.readbackBytes==9*eyes*(2048+16),"Interop repeated allocation, copy or submission");
    if(eyes==2){
        q.resetHistory("color0","B");
        auto sample=at(10);
        auto r=q.execute(0,{},{},HostCopies::Requested,&sample).value();wait(d,r.point);
        inspect(q,r,2,10,1);
    }
    if(timing)ensure(external>0,"Missing external GPU timestamps");
    if(opaque)std::puts("transport=OPAQUE_WIN32");
    std::printf("interop eyes=%u slots=3 frames=9 vulkan=18 external=9 gpuWaits=9 transfers=%llu "
                "handles=%llu imports=%llu private=%llu copied=0 hostUploads=%llu wholeMs=%.6f adapterMs=%.6f\n",
                eyes,a.ownershipBarriers,a.importedHandles,a.importedBytes,a.persistentBytes,
                state.resources.uploadBytes,elapsed,external);
}

void regroup(Device& d,Root root,bool opaque){
    auto path=[&](const char* name){
        if(std::string_view(name)=="Stereo")return root/(opaque?"Relay.ir.json":"Prism.ir.json");
        return root/(std::string(opaque?"Relay":"")+name+".ir.json");
    };
    Session session(d,path("Stereo"));
    auto u=session.unit("main");
    uint32_t seq=0;
    auto next=[&]{
        session.advance({at(++seq)});
        return session.decision(u).receipt.value();
    };
    auto verify=[&](std::initializer_list<uint32_t> samples){
        const auto r=next();
        wait(d,r.point);
        session.poll();
        uint32_t eye=0;
        for(auto ordinal:samples){
            for(uint32_t k=0;k<2;++k)
                check(session.read(u,r,eye*2+k).value(),eye,ordinal,!k);
            ++eye;
        }
    };
    auto edit=[&](const char* name,uint32_t views,uint32_t batches){
        session.replace(path(name));
        u=session.unit("main");
        const auto& cost=session.costs(u).executor.extensions;
        ensure(cost.remapped==views&&cost.created==batches,"External queue history not remapped");
    };
    verify({1,1});
    const auto installed=session.installation();
    ensure(!session.stage(Session::prepare(path("Swapped")),[](const Connections&){
        return std::optional<Pulse>{};
    })&&session.installation()==installed,"Declined review disturbed the active queue");
    session.resetHistory(u,"color0","B");
    next();next();next(); // Replace while three slots can still be in flight.
    edit("Swapped",2,1);
    verify({5,4});
    ensure(session.costs(u).executor.extensions.copyBytes==(opaque?0:8),"Wrong history transfer size");
    edit("Separate",2,2);
    edit("Stereo",2,1); // Edit twice without a submission between installations.
    edit("Separate",2,2);
    verify({6,5});
    edit("Quad",2,2);
    verify({7,6,1,1});
    session.resetHistory(u,"color0","C");
    verify({8,7,1,2});
    edit("Mono",1,1);
    verify({9});
    edit("Stereo",1,1);
    verify({10,1});
    std::printf("queueHistory transport=%s layers=2 split=2 regroup=4 removed=3 restored=1 reset=2\n",
                opaque?"OPAQUE_WIN32":"D3D12");
}

void failures(Device& d,Root root,bool opaque){
    const std::string prefix=opaque?"RelayFault":"Fault";
    for(uint32_t scenario=1;scenario<=3;++scenario){
        Executor q(d,Plan::load(root/(prefix+std::to_string(scenario)+".ir.json")));
        auto issue=[&](uint32_t seq){
            auto sample=at(seq);
            return q.execute((seq-1)%3,{},{},HostCopies::Requested,&sample).value();
        };
        auto old=issue(1);wait(d,old.point);inspect(q,old,2,1);
        reject([&]{issue(2);},scenario==1?"not queued":scenario==2?"cancelled after enqueue":"generation isolated");
        wait(d,d.submittedPoint());
        auto c=q.costs();auto a=c.extensions;
        ensure(c.submissions==1&&a.cancelled==1&&a.hostPrefixes==2&&a.submitted==1&&
               a.gpuWaits==(scenario==2?2u:1u)&&a.recoverySubmissions==uint32_t(scenario!=3)&&
               a.quarantines==uint32_t(scenario==3),"Wrong failed queue accounting");
        inspect(q,old,2,1);
        if(scenario==3){
            reject([&]{issue(3);},"generation isolated");
            // A malformed receipt cannot authorize a Vulkan wait. A
            // separate retirement proof is required before unloading.
            for(int poll=0;poll<200&&!q.queueIdle();++poll)std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ensure(q.queueIdle(),"External adapter still owns an isolated generation");
        }else{
            auto retry=issue(3);wait(d,retry.point);inspect(q,retry,2,1);
            auto next=issue(4);wait(d,next.point);inspect(q,next,2,2);
            auto recovered=issue(5);wait(d,recovered.point);inspect(q,recovered,2,3);
        }
        std::printf("transport=%s scenario=%u wait=%llu recovery=%llu isolated=%llu priorReadable=1\n",
                    opaque?"OPAQUE_WIN32":"D3D12",scenario,a.gpuWaits,a.recoverySubmissions,a.quarantines);
    }
    if(!opaque)reject([&]{Executor wrong(d,Plan::load(root/"Fault5.ir.json"));},"foreign adapter");
}

// Test-only private fence. A watchdog turns an accidental drain into a
// deterministic test failure without leaving a queue hung.
struct Delay {
    using Release=void(*)();
    Release release{};
    std::promise<void> done;
    std::jthread watchdog;
    bool timeout{};
    Delay(){
        auto module=GetModuleHandleW(L"prism.dll");
        ensure(module,"Missing selected DLL");
        release=reinterpret_cast<Release>(GetProcAddress(module,"studioReleaseGate"));
        ensure(release,"No external gate");
        watchdog=std::jthread([this]{
            timeout=done.get_future().wait_for(std::chrono::seconds(5))==std::future_status::timeout;
            release();
        });
    }
    void open(){
        if(!watchdog.joinable())return;
        done.set_value();watchdog.join();
    }
    ~Delay(){open();}
};
void independent(Device& d){
    auto peer=d.computeQueue();
    ensure(peer.handle&&peer.handle!=d.queue,"Need independent queue to test progress");
    gpu::Commands work(d,peer,1);
    gpu::Resources pool(d,1,peer);
    auto index=pool.buffer(256,VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    ensure(work.begin(0),"Independent slot");
    pool.begin(work.graph(),0);
    auto id=pool.bind(index);
    pool.fill(id,0x76543210);
    auto ticket=pool.readback(id);
    auto point=work.commit("independent");
    pool.submitted(point);
    STUDIO_VK(d.wait(point,1'000'000'000ull));
    ensure(pool.retire(0)&&work.retire(0),"Unrelated queue blocked behind external reader");
    auto result=pool.read(ticket);
    uint32_t word{};std::memcpy(&word,result.data(),4);
    ensure(word==0x76543210,"Independent queue data");
}
void retained(Device& d,Root root,bool opaque){
    auto name=opaque?L"relay.dll":L"prism.dll";
    auto plan=Plan::load(root/(opaque?"RelayExpose.ir.json":"Expose.ir.json"));
    Input image{},stats{};
    {
        Executor q(d,plan);
        auto r=q.execute(0).value();
        wait(d,r.point);
        image=q.publish(r,plan.output("intermediate"),1);
        stats=q.publish(r,plan.output("sum"),2);
        ensure(!q.execute(0)&&q.execute(1).has_value(),"Pinned allocation blocked another slot or was overwritten");
        image={};
        ensure(!q.execute(0),"Outstanding buffer reader lost its allocation");
    }
    ensure(GetModuleHandleW(name)&&stats.lease,"Reader did not pin the queue generation");
    stats={};
    ensure(!GetModuleHandleW(name),"Last reader did not retire exported storage");
    std::printf("transport=%s readers=2 independentSlot=1 retained=1 lastReaderUnloaded=1\n",
                opaque?"OPAQUE_WIN32":"D3D12");
}
void delayed(Device& d,Root root){
    auto fallback=Session::prepare(root/"Control.ir.json");
    Session s(d,root/"Fault4.ir.json");
    auto u=s.unit("main");
    Delay gate;
    std::array<Receipt,3> frames;
    for(uint32_t i=0;i<3;++i){
        s.advance({at(i+1)});
        frames[i]=s.decision(u).receipt.value();
    }
    s.advance({at(4)});
    ensure(s.decision(u).state==Delivery::Busy&&!s.ready(u,frames[0]),"Slot reused before return");
    independent(d);
    ensure(!s.ready(u,frames[0]),"External wait leaked across queue domains");
    s.replace(fallback);
    ensure(GetModuleHandleW(L"prism.dll")!=nullptr,"In-flight adapter unloaded");
    gate.open();
    ensure(!gate.timeout,"Host blocked on external queue");
    wait(d,frames.back().point);
    s.poll();
    ensure(!GetModuleHandleW(L"prism.dll"),"Completed adapter leaked");
    s.advance({at(5)});
    wait(d,d.submittedPoint());s.poll();
    ensure(s.decision(s.unit("main")).receipt.has_value(),"Fallback did not render");
    std::puts("externalGate slots=3 blockedReuse=1 independentReadback=1 pendingReplacement=1 unloaded=1");
}
}
int main(int argc,char** argv)try{
    ensure(argc>=2,"Expected an interop project");
    const bool validation=argc>=3&&std::string_view(argv[2])=="--validate";
    Microsoft::WRL::ComPtr<ID3D12Debug> debug;
    if(validation&&SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))debug->EnableDebugLayer();
    Device d;
    DeviceBootstrap boot{};
    boot.computeQueue=DeviceBootstrap::ComputeQueue::Dedicated;
    d.init(boot,validation,UINT32_MAX,14);
    try{
        for(const bool opaque:{false,true}){
            roundTrip(d,argv[1],1,validation,opaque);
            roundTrip(d,argv[1],2,validation,opaque);
            regroup(d,argv[1],opaque);
            failures(d,argv[1],opaque);
            retained(d,argv[1],opaque);
        }
        delayed(d,argv[1]);
    }catch(...){d.destroy();throw;}
    d.destroy();
    ensure(!d.validationErrors&&!d.validationWarnings,"Cross-API validation diagnostics");
    std::printf("validation=%u dxDebug=%u\n",uint32_t(validation),uint32_t(debug!=nullptr));
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Interop: %s\n",e.what());return 1;
}
