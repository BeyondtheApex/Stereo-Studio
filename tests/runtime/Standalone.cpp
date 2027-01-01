// No scene, device, renderer, physics SDK, global time source or Node process.
#include "runtime/Host.hpp"
#include "../native/Channels.h"
#include "../native/Allocations.hpp"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <thread>

namespace {
using namespace studio;
using namespace studio::runtime;
using Plan=wire::RuntimeIR;
using Bindings=std::span<const Module>;

void expect(bool ok,const char* reason){if(!ok)throw std::runtime_error(reason);}
template<class F> void reject(F&& f,std::string_view why){
    try{f();}
    catch(const std::exception& ex){
        if(std::string_view(ex.what()).contains(why))return;
        throw;
    }
    throw std::runtime_error("Expected rejection for "+std::string(why));
}
void check(const Step& step,uint64_t tick,uint32_t count,uint32_t fire){
    const bool pulse=tick%4==1;
    const std::array expected{count,fire,pulse?2u:0u,pulse?3u:0u,fire};
    expect(step.version.sequence==tick&&step.seconds==double(tick)/120,"Incorrect step clock");
    expect(std::ranges::equal(step.events,expected),"Wrong event delivery or stale event");
}
void unloaded(Bindings bindings){
    for(const auto& module:bindings)
        expect(!GetModuleHandleW(module.library.c_str()),"Retained a native module after shutdown");
}
void invalidPlans(Host& host,const Plan& plan,Bindings bindings){
    auto invalid=[&](auto change,std::string_view reason){
        auto bad=plan;
        change(bad);
        reject([&]{host.install(bad,bindings);},reason);
    };
    invalid([](Plan& p){p.format="stereo-studio";},"Unsupported Runtime");
    invalid([](Plan& p){p.version=2;},"Unsupported Runtime");
    invalid([](Plan& p){p.fixedHz=0;},"fixedHz");
    invalid([](Plan& p){p.fixedHz=481;},"fixedHz");
    invalid([](Plan& p){p.modules.push_back("../untrusted");},"identifier");
    invalid([](Plan& p){p.modules.push_back("missing");},"Unbound");
    invalid([](Plan& p){p.modules.push_back("noFile");},"Invalid library");
    invalid([](Plan& p){p.modules.push_back("relay");},"Duplicate Runtime module");
    // Three providers have already opened when clock.live rejects a world
    // without app.meter. The old world has two commands and an event waiting.
    invalid([](Plan& p){p.modules.push_back("clock");p.entities.clear();},"activation rejected by clock.live");
    expect(!GetModuleHandleW(bindings[3].library.c_str()),"Rejected module stayed resident");
    invalid([](Plan& p){p.modules.resize(257);},"count");
    invalid([](Plan& p){p.entities.push_back({"app","meter"});},"Duplicate Runtime entity");
    invalid([](Plan& p){p.entities.push_back({"native","clock.live"});},"Reserved");
    invalid([](Plan& p){p.entities.push_back({"meter","primary"});},"registration collision");
    invalid([](Plan& p){p.entities.resize(65537);},"count");
    invalid([](Plan& p){p.events.push_back("local.a");},"Duplicate Runtime event");
    invalid([](Plan& p){p.events.push_back("no.event");},"Unknown event");
    invalid([](Plan& p){p.events.push_back("meters.total");},"Expected a native event");
    invalid([](Plan& p){p.events.push_back(std::string("bad\0name",8));},"identifier");
    invalid([](Plan& p){p.events.emplace_back(65,'a');},"identifier");
    invalid([](Plan& p){p.events.resize(4097);},"count");
    const std::array repeated{bindings[0],bindings[0]};
    reject([&]{host.install(plan,repeated);},"Duplicate host");
}
void exercise(Bindings bindings,const std::filesystem::path& program){
    Plan plan;
    plan.fixedHz=120;
    plan.entities={{"app","meter"}};
    plan.modules={"relay","sum","events"};
    plan.events={"meters.changed","local.fire","local.a","local.merged","local.b"};
    Host host;
    reject([&]{host.step();},"No active");
    unloaded(bindings);
    if(!program.empty())host.load(program,bindings);
    else host.install(plan,bindings);
    for(const auto& module:bindings.first(3))
        expect(GetModuleHandleW(module.library.c_str()),"Missing active module");
    expect(!GetModuleHandleW(bindings[3].library.c_str()),"Activated an unselected provider");
    const auto entity=host.entity("app","meter");
    expect(entity.world&&host.entity("native","meter.relay")&&!host.entity("missing","x"),"Entity registration");
    const auto levelPort=host.input("meters.set","level.change",sizeof(LevelChange));
    const auto firePort=host.input("local.fire","u32",4);
    reject([&]{host.input("local.fire","u64",8);},"Incompatible");
    reject([&]{host.input("local.fire","u32",8);},"Incompatible");
    reject([&]{host.input("meters.total","totals.u32x4",16);},"Incompatible");
    reject([&]{host.input("absent","u32",4);},"Unknown");
    expect(host.sources().size()==1&&host.sources()[0].name=="meters.total","Publication missing");
    const std::array changes{LevelChange{20,0},LevelChange{35,0}};
    const auto bytes=std::as_bytes(std::span(changes));
    std::array<StudioMark,2> marks{{{entity,1},{entity,2}}};
    expect(!host.post({},bytes,marks,1),"Accepted unresolved input");
    expect(!host.post(levelPort,bytes.first(12),marks,1),"Accepted partial row");
    expect(!host.post(levelPort,bytes,marks,-1),"Accepted negative timestamp");
    marks[1].reserved=1;
    expect(!host.post(levelPort,bytes,marks,1),"Accepted invalid batch suffix");
    marks[1].reserved=0;
    expect(host.post(levelPort,bytes,marks,500),"Batch rejected");
    expect(host.post(firePort,bytes.first(8),marks,500),"Event rejected");
    invalidPlans(host,plan,bindings);
    expect(host.entity("app","meter")==entity,"Failed install replaced live world");
    auto first=host.step();
    check(first,1,2,2);
    expect(first.version.generation==1&&first.version.world==entity.world,"Failed install advanced generation");
    constexpr std::array selection{0u};
    auto rows=host.capture(first.version,selection);
    auto out=rows.views.front();
    expect(rows.display==1&&out.timestampNs==500&&out.data.size()==sizeof(Totals),"Publication layout");
    Totals result{};
    std::memcpy(&result,out.data.data(),sizeof(result));
    expect(result.count==1&&result.sum==35&&result.updates==1&&result.notifications==2,
           "Command, component or event lost");
    check(host.step(),2,0,0);
    reject([&]{host.capture(first.version,selection);},"Stale");
    bool ownerRejected=false;
    std::thread outsider([&]{
        try{host.step();}catch(const std::logic_error&){ownerRejected=true;}
    });
    outsider.join();
    expect(ownerRejected,"Foreign owner stepped the host");
    check(host.step(),3,0,0);

    // Freeze the same input trace for deterministic, repeated replay.
    const std::array<uint32_t,8> burst{};
    const std::array<StudioMark,8> tags{};
    const auto payload=std::as_bytes(std::span(burst));
    for(bool replay:{false,true}){
        host.install(plan,bindings,replay);
        expect(!host.post(firePort,payload,tags,0),"Accepted input from a retired host");
        const auto fire=host.input("local.fire","u32",4);
        expect(!host.post(fire,bytes.first(8),marks,1),"Accepted stale target");
        expect(host.post(fire,payload,tags,2),"Rejected valid capacity");
        expect(!host.post(fire,payload,tags,2),"Accepted capacity overflow");
        check(host.step(),1,0,8);
        size_t count=0;
        {
            struct Reset {~Reset(){allocations=nullptr;}} reset;
            allocations=&count;
            for(uint64_t tick=2;tick<=512;++tick){
                if(tick%7==0)expect(host.post(fire,payload,tags,int64_t(tick)),"Input failed");
                check(host.step(),tick,0,tick%7==0?8:0);
            }
        }
        expect(!count,"Warm native step allocated on owner thread");
        auto stats=host.close();
        expect(!stats.failed&&stats.queued&&stats.queued==stats.retired&&stats.delivered+stats.cancelled==stats.retired,
               "Unaccounted asynchronous observers");
        reject([&]{host.step();},"No active");
        expect(!host.close().queued,"Repeated close repeated work");
        unloaded(bindings);
    }

    // 30 Hz live-only module, 120 Hz world. No fake graphic frame is supplied.
    plan.modules={"clock"};
    plan.events={"clock.tick"};
    for(bool replay:{false,true}){
        host.install(plan,bindings,replay);
        for(uint32_t i=1;i<=120;++i){
            const auto step=host.step();
            expect(step.events.size()==1&&step.events.front()==uint32_t(!replay&&i%4==1),
                   "Unexpected live event cadence");
        }
        expect(!host.close().failed,"Clock module rejected world step");
        unloaded(bindings);
    }
    {
        Host implicit;
        implicit.install(plan,bindings);
        expect(implicit.step().events.front()==1,"No live clock publication");
    }
    unloaded(bindings);
    plan.entities.clear();
    reject([&]{host.install(plan,bindings);},"activation rejected");
    unloaded(bindings);
    plan.modules.clear();
    plan.events.clear();
    host.install(plan);
    expect(host.step().events.empty()&&host.sources().empty(),"Empty native plan created a producer");
    host.close();
    std::cout<<"PASS native Runtime steps=1268 active_modules=3 stale_inputs_rejected=1 warm_owner_allocations=0"
               " rollback_modules=4 unload_verified=1 destructor_steps=1\n";
}
}
int wmain(int argc,wchar_t** argv)try{
    if(argc==3&&std::wstring_view(argv[1])==L"--load"){
        Host host;
        host.load(argv[2]);
        auto step=host.step();
        std::cout<<"tick="<<step.version.sequence<<'\n';
        return 0;
    }
    expect(argc==5||argc==6,"Expected relay, aggregate, event, periodic and optional Runtime IR path");
    const std::string_view partial="relay-trailing";
    const std::array aliases{Module{partial.substr(0,5),argv[1]},Module{"sum",argv[2]},Module{"events",argv[3]},
        Module{"clock",argv[4]},Module{"noFile","missing.dll"}};
    exercise(aliases,argc==6?argv[5]:L"");
    return 0;
}catch(const std::exception& ex){
    std::cerr<<ex.what()<<'\n';
    return 1;
}
