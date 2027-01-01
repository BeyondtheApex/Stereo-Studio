// Host event taps use the real plugin order, ECS validation, IPC receipts and
// worker queue. The monitor below is attached only by this executable.
#include "runtime/native/Runtime.hpp"
#include "runtime/control/Bus.hpp"
#include "runtime/entities/Registry.hpp"
#include "Allocations.hpp"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace studio;
using namespace studio::native;
using namespace std::string_view_literals;
using Registry=entities::Registry;
using Set=Runtime::EventSet;
using Paths=std::span<const std::filesystem::path>;
using Clock=std::chrono::steady_clock;
void expect(bool ok,const char* why){
    if(!ok)throw std::runtime_error(why);
}
template<class F>void invalid(F&& action,std::string_view why){
    try{action();}catch(const std::invalid_argument& e){
        if(std::string_view(e.what()).contains(why))return;
        throw;
    }
    throw std::runtime_error("Expected a rejected listener set");
}
constexpr std::array all{"local.b"sv,"local.fire"sv,"local.merged"sv,"local.a"sv,"local.shared"sv};
constexpr std::array one{"local.a"sv};
constexpr std::array shared{"local.shared"sv};
constexpr StudioChannel service{"host.event","u32",STUDIO_EVENT,4,4,8};
constexpr std::array local{Service{&service,STUDIO_AFTER,STUDIO_READ}};
using Observer=void(STUDIO_CALL *)(uint32_t,const StudioBatch*);
using Hook=void(STUDIO_CALL *)(Observer);
struct Probe {
    Runtime* owner{};
    Set attempted;
    bool reentered{},zero{};
    std::atomic_bool hold{},inside{},release{};
    std::atomic_uint64_t sync{},async{},errors{},retained{};
};
Probe* probe{};
void STUDIO_CALL observe(uint32_t phase,const StudioBatch* batch){
    auto& p=*probe;
    if(phase==STUDIO_BEFORE){
        auto& write=batch->ports[0].write;
        p.zero=!write.data&&!write.capacity&&!write.marks;
        if(p.attempted){
            if(p.owner->subscribe(std::move(p.attempted))||!p.owner->pulses(1).empty())++p.errors;
            try{p.owner->listen(shared);++p.errors;}catch(const std::logic_error&){}
            p.reentered=true;
        }
        return;
    }
    const auto& r=batch->ports[0].read;
    if(!r.marks||!r.data||r.count!=2){++p.errors;return;}
    if(phase==STUDIO_ASYNC){
        ++p.async;
        if(p.hold.exchange(false)){
            p.inside=true;
            const auto until=Clock::now()+std::chrono::seconds(3);
            while(!p.release&&Clock::now()<until)std::this_thread::yield();
            if(!p.release)++p.errors;
            p.retained=r.marks[0].target.world;
        }
    }else ++p.sync;
    for(unsigned i=0;i<2;++i){
        auto& mark=r.marks[i];
        if(!mark.target.world||mark.operation||mark.correlation!=31+i||
           static_cast<const uint32_t*>(r.data)[i]!=31+i)++p.errors;
    }
}
struct Fixture {
    Registry db,other;
    Runtime host;
    uint64_t epoch=1;
    explicit Fixture(Paths paths):host(paths,local){host.activate(host.stage(db,epoch,120,false));}
    Sample at(uint64_t frame)const{
        return {{host.world(),epoch,frame+1},2*frame,{frame,double(frame)/60.,true}};
    }
    void step(uint64_t frame){
        auto s=at(frame);
        for(auto id:host.before())host.invoke(id,s);
        host.dispatch(s);
    }
    void check(uint64_t frame,std::initializer_list<uint32_t> expected){
        auto a=host.pulses(frame),b=host.pulses(frame);
        expect(std::ranges::equal(a,expected)&&a.data()==b.data()&&
               std::ranges::equal(b,expected)&&host.pulses(frame+1).empty(),"Stale or reordered pulses");
    }
};
void admission(Paths paths){
    Registry db;
    Runtime r(paths,local);
    auto next=r.listen(all);
    expect(!r.subscribe(std::move(next))&&next,"Committed to an unbound world");
    r.activate(r.stage(db,1,120,false));
    expect(r.subscribe(std::move(next))&&!next,"Could not bind a prepared set");
    auto rejects=[&](std::string_view name,std::string_view why){
        invalid([&]{r.listen(std::span(&name,1));},why);
    };
    rejects("host.event","native event");
    rejects("local.orphan","no producer");
    rejects("local.heavy","budget");
    rejects("local.unknown","Unknown");
    for(auto name:{"meters.set","meters.total","meters.level"})rejects(name,"native event");
    invalid([&]{r.listen(std::array{"local.a"sv,"local.a"sv});},"Duplicate");
    Runtime::EventSet stale;
    {
        Runtime another(paths,local);
        stale=another.listen(shared);
        expect(!r.subscribe(std::move(stale))&&stale,"Accepted a foreign plan");
    }
    expect(!r.subscribe(std::move(stale))&&stale,"Accepted a destroyed plan");
    auto edit=r.listen(shared);
    bool denied=false;
    std::thread worker([&]{
        denied=!r.subscribe(std::move(edit))&&r.pulses(1).empty();
        try{r.listen(one);denied=false;}catch(const std::logic_error&){}
    });
    worker.join();
    expect(denied&&edit&&r.pulses(0).empty(),"Non-owner subscription or stale pulses");
    auto& bus=r.exchange();
    bus.prepare(0);
    expect(!r.subscribe(std::move(edit))&&edit,"Rebound during an open producer batch");
    bus.cancel(0);
    Sample s{{db.world(),1,2},2,{1,.1,true}};
    for(auto id:r.before())r.invoke(id,s);
    expect(!r.subscribe(std::move(edit))&&edit,"Rebound over undelivered events");
    r.dispatch(s);
    expect(std::ranges::equal(r.pulses(1),std::array{0u,0u,3u,2u,2u}),"Failed preparation changed the active set");
    expect(r.subscribe(std::move(edit))&&r.pulses(1).empty(),"Rebind retained old events");
    r.finish();
    expect(r.pulses(1).empty()&&!r.subscribe({}),"Listener survived shutdown");
}

void lifecycle(Paths paths,Probe& p){
    Fixture f(paths);
    auto& r=f.host;
    auto& bus=r.exchange();
    auto id=r.catalog().find("local.a");
    const auto bytes=bus.stats().reservedBytes;
    const auto copied=bus.stats().copiedBytes;
    auto label=std::string("local.a");
    auto edit=r.listen(std::array{std::string_view(label)});
    label.assign("local.b");
    f.step(1);
    expect(p.zero&&bus.stats().reservedBytes==bytes&&!bus.read(id).data&&!bus.latest(id).count,
           "Undeclared reader got a producer buffer");
    uint32_t value=1;
    StudioMark tag{};
    StudioRows row{&value,&tag,nullptr,1,4};
    expect(bus.post(id,row)&&bus.stats().unobserved==1,"Wrong unobserved accounting");
    f.step(2);
    expect(r.subscribe(std::move(edit)),"Initial bind");
    auto subscribed=bus.stats().reservedBytes;
    expect(subscribed>bytes,"Private writer not budgeted");
    p.owner=&r;p.attempted=r.listen(shared);
    f.step(5);f.check(5,{2});
    expect(p.reentered&&p.attempted&&!p.zero&&!p.errors,"Callback replaced an active subscription");
    expect(!bus.latest(id).count&&!bus.latest(id).data&&bus.stats().copiedBytes==copied&&
           bus.stats().unobserved==1,"Count-only event retained or copied payload");
    f.step(6);f.check(6,{0});
    expect(r.pulses(5).empty()&&bus.latest(r.catalog().find("local.shared")).count==2,"Lost telemetry");
    expect(r.subscribe(std::move(p.attempted)),"Rebind after callback");
    expect(bus.stats().reservedBytes<subscribed,"Shared reader reallocated payloads");
    f.step(7);f.check(7,{0}); // retained telemetry must not fire again
    expect(p.zero,"Removing listener kept a private writer");
    expect(r.subscribe({})&&bus.stats().reservedBytes==bytes,"Cancellation leaked budget");
    f.step(9);f.check(9,{});
    expect(r.subscribe(r.listen(all)),"Re-enable");
    f.step(13);f.check(13,{0,0,3,2,2});
    const auto peak=bus.stats().reservedBytes;
    auto bad=r.stage(f.other,2,120,false);
    expect(f.other.destroy(f.other.find("native","local.source")),"No staged registration");
    invalid([&]{r.activate(std::move(bad));},"revoked");
    f.check(13,{0,0,3,2,2});
    bad.reset();
    auto stale=f.at(14);
    f.db.revoke();
    expect(!r.subscribe({})&&r.pulses(13).empty(),"Revoked world remained observable");
    r.activate(r.stage(f.db,++f.epoch,120,false));
    expect(r.pulses(13).empty()&&r.exchange().stats().reservedBytes==peak,"Reset carried counts or dropped plan");
    f.step(13);f.check(13,{0,0,3,2,2});
    r.dispatch(stale);
    f.check(14,{});
    f.step(15);f.check(15,{0,0,0,0,0});
    r.activate(r.stage(f.other,++f.epoch,120,false));
    f.step(17);f.check(17,{0,0,3,2,2});
    expect(r.subscribe(r.listen({})),"Cancellation after world switch");
    auto stats=r.finish();
    expect(!stats.failed&&stats.bus.reservedBytes==peak&&!p.errors,"Listener accounting after replacement");
    std::cout<<"event_budget base="<<bytes<<" single="<<subscribed<<" active="<<peak<<'\n';
}

void ipc(Paths paths){
    using control::Result;
    Fixture f(paths);
    auto& r=f.host;
    control::Bus bus(r);
    const auto fire=r.catalog().find("local.fire");
    uint32_t port{};
    for(auto& p:bus.ports()){
        if(std::string_view(p.name.data())=="local.fire")port=p.port;
        expect(std::string_view(p.name.data())!="local.b","Listening exposed a private topic");
    }
    expect(port,"Missing IPC route");
    auto actor=f.db.create("fixture","actor");
    auto send=[&](uint32_t value,Result wanted){
        control::Command c{.op=control::Op::Send};
        c.epoch=control::Time(f.epoch);c.port=port;c.ttlMs=10;
        c.value.emplace().words[0]=value;
        c.value->entity=std::array{uint32_t(actor.key),uint32_t(actor.key>>32)};
        control::Reply reply{};
        reply.clockUs=100;reply.epoch=control::Time(f.epoch);
        expect(bus.request({c,100,1},reply,false)==wanted,"Invalid IPC admission");
        return reply.receipt?reply.receipt->ticket:0;
    };
    auto receipt=[&](uint64_t epoch,control::Time ticket,Result expected){
        std::optional<wire::RuntimeReceipt> ack;
        expect(bus.receipt(1,epoch,ticket,ack)==expected&&ack,"Missed final IPC receipt");
        return *ack;
    };
    for(unsigned i=0;i<8;++i)expect(send(10+i,Result::Queued)==i+1,"Wrong ticket order");
    send(99,Result::Busy);
    expect(r.subscribe(r.listen(all)),"Queued IPC blocked same-world binding");
    bus.begin(1,1,101);f.step(1);bus.complete(1,2);f.check(1,{8,8,3,2,2});
    auto telemetry=r.exchange().latest(fire);
    expect(telemetry.count==8&&telemetry.marks&&r.exchange().stats().copiedBytes==8*(4+sizeof(StudioMark)),
           "Tapped event changed IPC payload or added copies");
    for(unsigned i=0;i<8;++i){
        auto ack=receipt(1,i+1,Result::Applied);
        expect(ack.sequence==i+1&&ack.frame==1&&ack.tick==2&&telemetry.marks[i].target==actor&&
               telemetry.marks[i].correlation==i+1,"Rebound input lost mark, ticket or target");
    }
    f.step(2);f.check(2,{0,0,0,0,0});
    expect(r.exchange().latest(fire).count==8,"Lost latched IPC telemetry");
    auto old=send(12,Result::Queued);
    expect(f.db.destroy(actor),"Missing target");
    bus.begin(1,1,101);f.step(3);bus.complete(3,6);f.check(3,{0,0,0,0,0});
    receipt(1,old,Result::Stale);
    old=send(22,Result::Queued);
    r.activate(r.stage(f.other,++f.epoch,120,false));
    bus.begin(1,2,101);f.step(4);bus.complete(4,8);f.check(4,{0,0,0,0,0});
    receipt(1,old,Result::Stale);
    expect(r.subscribe({}),"IPC unsubscribe");
    actor=f.other.create("fixture","new");
    auto next=send(33,Result::Queued);
    bus.begin(1,2,101);f.step(5);bus.complete(5,10);f.check(5,{});
    expect(receipt(2,next,Result::Applied).sequence==1,"Removing pulse broke IPC owner");
}

void rejection(Paths paths){
    Fixture f(paths);
    auto& r=f.host;
    expect(r.subscribe(r.listen(all)),"Initial listeners");
    auto& bus=r.exchange();
    auto id=r.catalog().find("local.a");
    std::array<uint32_t,4> values{1,2,3,4};
    std::array<StudioMark,4> marks{};
    StudioRows row{values.data(),marks.data(),nullptr,2,4};
    marks[0].target=f.other.create("foreign","holder");
    expect(!bus.post(id,row),"Foreign entity");
    marks[0].target={};marks[0].reserved=10;
    expect(!bus.post(id,row),"Reserved mark accepted");
    marks[0].reserved=0;marks[0].operation=STUDIO_REMOVE;
    expect(!bus.post(id,row),"Invalid event operation");
    marks[0]={};
    auto* writes=bus.prepare(0);
    writes[0].write.count=3;
    writes[1].write.count=2;writes[1].write.marks[0].correlation=55;
    bus.cancel(0);
    f.step(0);f.check(0,{0,0,0,0,0});
    writes=bus.prepare(0);
    writes[0].write.count=2;writes[0].write.marks[1].reserved=1;
    writes[1].write.count=1;writes[1].write.marks[0].correlation=99;
    expect(!bus.commit(0),"Invalid event committed");
    // Failure of the first output may not leak dirty marks into a second
    // output shared by another system in this or the next world.
    writes=bus.prepare(2);
    expect(!writes[0].write.marks[0].correlation,"Rejected batch leaked a trailing mark");
    bus.cancel(2);
    f.step(1);f.check(1,{0,0,3,2,2});
    auto combined=r.catalog().find("local.merged");
    expect(bus.post(combined,row),"Manual contribution");
    expect(!bus.read(combined).count&&!bus.latest(combined).count,"Leaked a count with no readable payload");
    expect(!r.subscribe({}),"Rebind interrupted a private writer");
    f.step(5);f.check(5,{0,0,3,2,2});
    f.step(6);f.check(6,{0,0,0,0,0});
    f.step(9);f.check(9,{0,0,1,2,2});
    auto stats=r.finish();
    expect(stats.failed==1&&stats.bus.overflow==1&&stats.bus.rejected==5,"Wrong saturation accounting");
}
void pressure(Paths paths,Probe& p){
    Fixture f(paths);
    auto& r=f.host;
    expect(r.subscribe(r.listen(all)),"Listener setup");
    const auto old=r.world();
    const auto sync=p.sync.load();
    p.hold=true;
    f.step(1);f.check(1,{0,0,3,2,2});
    const auto deadline=Clock::now()+std::chrono::seconds(2);
    while(!p.inside&&Clock::now()<deadline)std::this_thread::yield();
    expect(p.inside,"No blocked observer");
    for(uint64_t i=1;i<10;++i){
        f.step(4*i+1);
        f.check(4*i+1,{0,0,3,2,2});
    }
    expect(p.sync==sync+10,"A slow background reader blocked native delivery");
    r.activate(r.stage(f.other,++f.epoch,120,false));
    f.step(40);f.check(40,{0,0,0,0,0});
    p.release=true;
    auto stats=r.finish();
    expect(stats.queued==4&&stats.overflow==6&&stats.lostEvents==12&&
           stats.cancelled==3&&stats.delivered==1&&stats.copiedBytes==8*(sizeof(StudioMark)+4)&&
           p.retained==old&&!p.errors,"Async saturation damaged event counts, marks or retirement");
    std::cout<<"event_async queued="<<stats.queued<<" overflow="<<stats.overflow<<" lost="<<stats.lostEvents
             <<" copied="<<stats.copiedBytes<<" retired="<<stats.retired<<'\n';
}

constexpr uint32_t window=32,maximum=16384;
struct Cost {
    uint64_t ns{},events{},copies{},reserved{},alloc{},checksum{};
    std::array<uint64_t,maximum/window> blocks{};
};
Cost measure(Paths paths,uint32_t n,char mode,uint32_t loops){
    Fixture f(paths);
    auto& r=f.host;
    auto& bus=r.exchange();
    bool observed=mode=='B'||mode=='C';
    bool retained=mode=='C';
    auto name=retained?"local.retained"sv:"local.burst"sv;
    auto id=r.catalog().find(name);
    if(observed)expect(r.subscribe(r.listen(std::span(&name,1))),"Cost admission");
    std::vector<uint32_t> values(n,5);
    std::vector<StudioMark> marks(n);
    auto target=f.db.create("sensor","active");
    for(uint32_t i=0;i<n;++i){
        marks[i].correlation=i+1;
        if(!(i%8))marks[i].target=target;
    }
    StudioRows batch{values.data(),marks.data(),nullptr,n,4};
    uint64_t frame=0;
    auto run=[&](unsigned count){
        uint64_t total=0;
        for(unsigned i=0;i<count;++i){
            expect(bus.post(id,batch),"Benchmark batch rejected");
            f.step(frame);
            auto result=r.pulses(frame);
            expect(result.size()==unsigned(observed),"Wrong pulse span");
            if(observed)total+=result[0];
            frame+=4; // local.a remains inactive on every arm
        }
        return total;
    };
    run(16);
    auto before=bus.stats();
    Cost out;
    allocations=&out.alloc;
    for(unsigned i=0;i<loops/window;++i){
        const auto start=Clock::now();
        out.checksum+=run(window);
        auto elapsed=Clock::now()-start;
        out.blocks[i]=uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
        out.ns+=out.blocks[i];
    }
    allocations=nullptr;
    const auto& after=bus.stats();
    out.events=after.events-before.events;
    out.copies=after.copiedBytes-before.copiedBytes;
    out.reserved=after.reservedBytes;
    auto rows=uint64_t(n)*loops;
    expect(!out.alloc&&out.events==rows&&out.checksum==(observed?rows:0)&&
           out.copies==(retained?rows*(4+sizeof(StudioMark)):0)&&
           after.unobserved-before.unobserved==(observed?0:rows)&&
           bus.latest(id).count==(retained?n:0),"Wrong payload, listener cost or copies");
    return out;
}
void study(Paths paths,const std::filesystem::path* folder){
    std::ofstream out;
    if(folder){
        expect(std::filesystem::create_directories(*folder),"Expected a fresh output folder");
        out.open(*folder/"samples.csv");
        out<<"rows,round,arm,steps,warmup,ns,events,copied,reserved,allocations,checksum,window_ns\n";
    }
    constexpr std::array order{"AaBC"sv,"CBaA"sv,"BCaA"sv,"AaCB"sv};
    for(auto n:{0u,1u,64u,4096u}){
        const auto loops=folder?std::clamp(4000000u/std::max(n,1u),128u,maximum)/window*window:window;
        for(unsigned k=0;k<(folder?16u:1u);++k)
            for(char arm:order[k%order.size()]){
                auto result=measure(paths,n,arm,loops);
                if(!folder)continue;
                out<<n<<','<<k<<','<<arm<<','<<loops<<",16,"<<result.ns<<','<<result.events
                   <<','<<result.copies<<','<<result.reserved<<','<<result.alloc<<','<<result.checksum<<',';
                for(auto elapsed:std::span(result.blocks).first(loops/window))out<<elapsed<<' ';
                out<<'\n';
            }
    }
    if(folder){out.close();expect(!out.fail(),"Cannot write cost results");}
}
} // namespace

int wmain(int argc,wchar_t** argv)try{
    expect(argc==4||argc==5,"Expected event source, relay, aggregate and optional cost directory");
    std::array files{std::filesystem::path(argv[1]),std::filesystem::path(argv[2]),std::filesystem::path(argv[3])};
    auto path=Paths(files).first(1);
    auto plugin=LoadLibraryW(files[0].c_str());
    expect(plugin,"Cannot open observer module");
    auto hook=std::bit_cast<Hook>(GetProcAddress(plugin,"studio_events_observe"));
    expect(hook,"Missing observer hook");
    if(argc==4){
        Probe info;
        probe=&info;hook(observe);
        admission(files);
        lifecycle(path,info);
        ipc(path);
        rejection(path);
        pressure(path,info);
        hook(nullptr);probe=nullptr;
        expect(!info.errors,"Observer saw an invalid batch");
        study(path,nullptr);
    }else{
        const auto folder=std::filesystem::path(argv[4]);
        study(path,&folder);
    }
    FreeLibrary(plugin);
    expect(!GetModuleHandleW(files[0].c_str()),"Event listeners retained a module");
    std::cout<<"Verified event activation, pulses and bounded copies\n";
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
