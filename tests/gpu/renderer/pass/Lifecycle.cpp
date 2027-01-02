#include "renderer/Session.hpp"
#include "renderer/modules/Library.hpp"
#include "gpu/Device.hpp"
#include "../../QueueGate.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <windows.h>

namespace {
using namespace studio;
using namespace studio::render;
using Root=const std::filesystem::path&;
Sample at(uint64_t sequence,uint64_t epoch=1){
    return {991,epoch,sequence,(sequence-1)/90.,int64_t(sequence*11111111)};
}
void wait(Device& device,Session& s){
    STUDIO_VK(device.wait(device.submittedPoint(),10'000'000'000ull));
    s.poll();
}
template<class F>void reject(F f,std::string_view message){
    try{f();}catch(const std::exception& e){
        if(!std::string_view(e.what()).contains(message))throw;
        std::printf("rejected %s\n",e.what());
        return;
    }
    throw std::runtime_error("Unexpected admission");
}
void check(Session& s,Unit u,Receipt r,uint32_t eye,uint32_t ordinal,uint32_t green=7){
    auto id=std::string(1,char('A'+eye));
    auto read=[&](const std::string& output){
        return s.read(u,r,s.plan(u).output(output+id)).value();
    };
    auto counters=read("stats");
    ensure(counters.size()==16,"Counter size");
    uint32_t v[4];std::memcpy(v,counters.data(),sizeof(v));
    auto key=11+17*eye;
    if(v[0]!=512||v[1]!=ordinal*key||v[2]!=ordinal||v[3]!=key){
        std::fprintf(stderr,"eye=%s expected ordinal=%u got pixels=%u sum=%u ordinal=%u key=%u\n",
                     id.c_str(),ordinal,v[0],v[1],v[2],v[3]);
        throw std::runtime_error("Per-view GPU history");
    }
    auto image=read("image");
    ensure(image.size()==2048,"Image extent");
    for(uint32_t i=0;i<512;++i){
        auto p=reinterpret_cast<const uint8_t*>(image.data())+4*i;
        ensure(p[0]==i%32+key&&p[1]==i/32+green&&p[2]==(v[1]&255)&&p[3]==255,
               "Graphics state or layer mapping");
    }
}
void streams(Device& d,Root root){
    Session s(d,root/"Single.session.ir.json");
    auto u=s.unit("view");
    auto issue=[&](uint64_t i,uint64_t epoch=1){
        s.advance({at(i,epoch)});
        return s.decision(u).receipt.value();
    };
    auto edit=Session::prepare(root/"Reverse.session.ir.json");
    std::array<Receipt,3> submitted;
    {
        gpu::test::QueueGate gate(d);
        gate.hold();
        for(uint32_t i=0;i<3;++i)submitted[i]=issue(i+1);
        gate.afterSubmit();
        auto cost=s.costs(u).executor;
        ensure(cost.extensions.created==2&&cost.extensions.calls==6&&cost.submissions==3&&
               cost.extensions.historyBarriers==2&&cost.extensions.resets==2,"Temporal instance count");
        s.advance({at(4)});
        ensure(s.decision(u).state==Delivery::Busy,"Overwrote a pooled frame");
        gate.release();
        wait(d,s);
        for(uint32_t i=0;i<3;++i)for(uint32_t j=0;j<2;++j)check(s,u,submitted[i],j,i+1);
    }
    {
        gpu::test::QueueGate gate(d);
        gate.hold();
        for(uint32_t i=5;i<=7;++i)issue(i);
        gate.afterSubmit();
        s.replace(edit);u=s.unit("view");
        ensure(s.costs(u).executor.extensions.retained==2,"Layer reversal recreated eyes");
        s.advance({at(8)});
        ensure(s.decision(u).state==Delivery::Busy&&!s.costs(u).executor.extensions.calls,
               "Inherited busy descriptor slot reused");
        gate.release();wait(d,s);
    }
    auto frame=[&](uint64_t i,uint32_t a,uint32_t b,uint64_t epoch=1){
        auto r=issue(i,epoch);wait(d,s);
        check(s,u,r,0,a);if(b)check(s,u,r,1,b);
    };
    frame(9,7,7);
    reject([&]{s.resetHistory(u,"color0","Z");},"Unknown external view");
    s.resetHistory(u,"color0","B");
    frame(10,8,1);
    s.replace(root/"Mono.session.ir.json");u=s.unit("view");
    ensure(s.costs(u).executor.extensions.retained==1,"Removed eye disturbed the survivor");
    frame(11,9,0);
    s.replace(root/"Single.session.ir.json");u=s.unit("view");
    ensure(s.costs(u).executor.extensions.created==1,"Returned eye history was resurrected");
    frame(12,10,1);
    s.invalidate(u);frame(13,1,1);frame(14,2,2);
    frame(15,1,1,2);
    std::puts("single views=2 inFlight=3 instances=2 gated=2 reordered=1 mono=1 returned=1 invalidated=1 epoch=2");
}
void regroup(Device& d,Root root){
    Session s(d,root/"Pair.session.ir.json");
    auto u=s.unit("view");
    auto frame=[&](uint64_t seq,uint32_t a,uint32_t b,uint32_t eyes=2){
        s.advance({at(seq)});wait(d,s);
        auto r=s.decision(u).receipt.value();
        check(s,u,r,0,a);check(s,u,r,1,b);
        for(uint32_t i=2;i<eyes;++i)check(s,u,r,i,1);
    };
    frame(1,1,1);
    ensure(s.costs(u).executor.extensions.calls==1&&s.costs(u).executor.extensions.dispatches==2,"Stereo batch invocation");
    s.replace(root/"PairReverse.session.ir.json");u=s.unit("view");
    frame(2,2,2);
    auto split=Session::prepare(root/"Split.session.ir.json");
    ensure(!s.stage(split,[](const Connections&){return std::optional<Pulse>{};}),"Aborted install");
    frame(3,3,3);
    {
        gpu::test::QueueGate gate(d);
        gate.hold();s.advance({at(4)});
        s.replace(split);u=s.unit("view");
        s.advance({at(5)});gate.afterSubmit();gate.release();wait(d,s);
        auto r=s.decision(u).receipt.value();
        check(s,u,r,0,5);check(s,u,r,1,5);
        auto c=s.costs(u).executor;
        ensure(c.submissions==1&&c.extensions.calls==2&&c.extensions.remapped==2&&c.extensions.dispatches==2,"Regrouped histories");
    }
    s.resetHistory(u,"color0","A");frame(6,1,6);
    s.replace(root/"Pair.session.ir.json");u=s.unit("view");frame(7,2,7);
    s.replace(root/"Four.session.ir.json");u=s.unit("view");frame(8,3,8,4);
    ensure(s.costs(u).executor.extensions.calls==2,"Expected two batches");
    std::puts("batch stereo=1 split=2 regrouped=2 pending=1 cancelledStage=1 views=4 maxBatch=2 calls=2");
}
void cancellation(Device& d,Root root){
    Session s(d,root/"Cut.session.ir.json");
    auto u=s.unit("view");
    s.advance({at(1)});wait(d,s);
    auto previous=s.decision(u).receipt.value();
    reject([&]{s.advance({at(2)});},"B / record failed");
    auto c=s.costs(u).executor;
    ensure(c.submissions==1&&c.extensions.submitted==2&&c.extensions.cancelled==2&&
           !s.decision(u).receipt,"Failed stereo frame was published");
    check(s,u,previous,0,1);check(s,u,previous,1,1);
    s.advance({at(3)});wait(d,s);
    for(uint32_t i=0;i<2;++i)check(s,u,*s.decision(u).receipt,i,1);
    s.advance({at(4)});wait(d,s);
    for(uint32_t i=0;i<2;++i)check(s,u,*s.decision(u).receipt,i,2);
    std::puts("cancelled=2 partialSubmission=0 previousPair=1 retryReset=2");
}
void clocks(Device& d,Root path,bool queue){
    Session s(d,path);
    auto camera=s.unit("camera"),stereo=s.unit("stereo"),shared=s.unit("shared"),four=s.unit("four");
    auto first=s.unit("monitor"),second=s.unit("second");
    uint64_t displayed{},repeated{},last{};
    for(uint32_t seq=1;seq<=90;++seq){
        Signal signal{s.event(seq==31?"inspect":"picture"),seq==61?2ull:1ull};
        bool trigger=seq==31||seq==11||seq==12||seq==61;
        s.advance({at(seq),{},std::span(&signal,trigger?1:0)});
        wait(d,s);
        if(seq<11)ensure(!s.costs(stereo).executor.extensions.calls&&!s.costs(shared).executor.extensions.calls,
                         "Idle events made calls");
        if(auto r=s.decision(camera).receipt){
            auto n=uint32_t(s.costs(camera).accepted);
            check(s,camera,*r,0,n);check(s,camera,*r,1,n);
        }
        if(seq==11||seq==61)for(uint32_t eye=0;eye<2;++eye)
            check(s,stereo,*s.decision(stereo).receipt,eye,seq==11?1:2);
        if(seq==31)for(uint32_t eye=0;eye<4;++eye)check(s,four,*s.decision(four).receipt,eye,1);
        if(seq==1)continue;
        auto& a=s.decision(first);
        auto& b=s.decision(second);
        ensure(a.receipt&&b.receipt&&a.inputs.size()==2&&b.inputs.size()==2&&
               a.inputs[0].sequence==b.inputs[0].sequence&&a.inputs[1].sequence==a.inputs[0].sequence,
               "Mismatched camera versions");
        ensure(a.inputs[1].sequence==b.inputs[1].sequence,"Second consumer selected a stale statistics buffer");
        ensure(std::ranges::equal(s.read(first,*a.receipt,0).value(),s.read(second,*b.receipt,0).value()),
               "Consumer pixels differ");
        ++displayed;repeated+=last==a.inputs[0].sequence;
        last=a.inputs[0].sequence;
    }
    auto calls=[&](Unit u){return s.costs(u).executor.extensions.calls;};
    ensure(s.costs(camera).accepted==15&&calls(camera)==30&&calls(stereo)==2&&calls(shared)==2&&
           calls(four)==2&&repeated>=70&&s.costs(stereo).rejected==1,"Repeated display advanced a history");
    const auto& c=s.costs(camera).executor.extensions;
    ensure(c.instances==2&&c.created==2&&c.hostPrefixes==(queue?15:0)&&
           c.queueSubmissions==(queue?30:0)&&c.gpuWaits==c.queueSubmissions&&
           !c.recoverySubmissions&&!c.copyBytes,"Unexpected producer work");
    std::printf("plan=%s prefixes=%llu waits=%llu ",path.filename().string().c_str(),c.hostPrefixes,c.gpuWaits);
    std::printf("clockHz=15 displayHz=90 camera=15 consumers=2 shown=%llu repeat=%llu idle=0 duplicate=1 stereo=2 shared=2 four=2\n",
                displayed,repeated);
}
void replacement(Device& d,Root root){
    const auto graph=root/"Single.session.ir.json";
    auto package=root/"filters"/"pigment";
    auto change=[&](const std::filesystem::path& source){
        for(auto file:{"pigment.dll","pass.json"})
            std::filesystem::copy_file(source/file,package/file,std::filesystem::copy_options::overwrite_existing);
    };
    std::filesystem::create_directories(root/"saved");
    for(auto file:{"pigment.dll","pass.json"})
        std::filesystem::copy_file(package/file,root/"saved"/file,std::filesystem::copy_options::overwrite_existing);
    struct Restore {
        decltype(change)& action;
        std::filesystem::path original;
        ~Restore(){action(original);}
    } restore{change,root/"saved"};
    ensure(!GetModuleHandleW(L"pigment.dll"),"Unexpected persistent library reference");
    auto frozen=Session::prepare(graph);
    Session s(d,frozen);
    wchar_t original[32768]{};
    auto old=GetModuleHandleW(L"pigment.dll");
    ensure(old&&GetModuleFileNameW(old,original,32768)>0,"Need old generation");
    change(root/"new");
    reject([&]{Session stale(d,frozen);},"manifest changed");
    auto next=Session::prepare(graph);
    {
        gpu::test::QueueGate gate(d);
        gate.hold();
        s.advance({at(1)});
        gate.afterSubmit();
        s.replace(next);
        ensure(GetModuleHandleW(original)==old&&s.costs(s.unit("view")).executor.extensions.created==2,
               "Lost a live implementation");
        gate.release();
        wait(d,s);
    }
    ensure(!GetModuleHandleW(original),"Retired implementation stayed loaded");
    auto u=s.unit("view");
    s.advance({at(2)});wait(d,s);
    for(uint32_t i=0;i<2;++i)check(s,u,*s.decision(u).receipt,i,1,8);
    s.replace(root/"Control.session.ir.json");
    ensure(!GetModuleHandleW(L"pigment.dll"),"Unused implementation stayed loaded");
    std::puts("fixedPlan=1 generations=2 pending=1 oldUnloaded=1 newUnloaded=1 compatible=1");
}
}
void lifecycle(studio::Device& d,const std::filesystem::path& root){
    streams(d,root);
    regroup(d,root);
    cancellation(d,root);
    clocks(d,root/"Clock.ir.json",false);
    replacement(d,root);
}
void queueClocks(studio::Device& d,const std::filesystem::path& plan){
    clocks(d,plan,true);
}

void namedPasses(studio::Device& d,const std::filesystem::path& root){
    constexpr auto path="filters/suite/pass.json";
    auto mapped=[](const auto& code){
        HMODULE image{};
        ensure(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(code->entry),&image),"Missing suite DLL");
        return image;
    };
    auto a=modules::load(root,path,17,2,"pigment");
    auto b=modules::load(root,path,18,3,"duet");
    auto c=modules::load(root,path,17,2,"relay");
    ensure(mapped(a)==mapped(b)&&mapped(b)==mapped(c)&&a->identity!=b->identity&&a->identity!=c->identity,
           "Pass selection split the image or shared its state identity");
    {
        Session s(d,root/"pigment.session.ir.json");
        const auto image=mapped(a);
        a.reset();b.reset();c.reset();
        auto frame=[&](uint32_t seq,uint32_t ordinal,uint32_t green){
            s.advance({at(seq)});wait(d,s);
            auto u=s.unit("view");
            for(uint32_t eye=0;eye<2;++eye)check(s,u,*s.decision(u).receipt,eye,ordinal,green);
        };
        frame(1,1,7);frame(2,2,7);
        // A second manifest with a different list of unused siblings still
        // describes exactly the same binary and the same selected pass.
        s.replace(root/"subset.session.ir.json");
        ensure(s.costs(s.unit("view")).executor.extensions.retained==2,
               "Unrelated declarations invalidated the active stream");
        frame(3,3,7);
        // Same instance ID, views, configuration, contract and query symbol.
        // Only the selected member changes. Neither adoption path is valid.
        s.replace(root/"glaze.session.ir.json");
        const auto& costs=s.costs(s.unit("view")).executor.extensions;
        ensure(costs.created==2&&!costs.retained&&!costs.remapped&&GetModuleHandleW(L"suite.dll")==image,
               "Sibling retained a context or history, or reloaded the DLL");
        frame(4,1,8);frame(5,2,8);
        s.replace(root/"pigment.session.ir.json");
        frame(6,1,7);
    }
    ensure(!GetModuleHandleW(L"suite.dll"),"Last named pass retained the DLL");
    std::puts("One image, independent named histories, last lease retired");
}
