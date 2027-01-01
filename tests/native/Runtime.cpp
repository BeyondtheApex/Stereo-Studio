#include "Fixture.hpp"
#include "native/Interaction.h"
#include "runtime/devices/Extensions.hpp"
#include "runtime/entities/Registry.hpp"
#include "runtime/FixedWorld.hpp"
#include "contracts/generated/Native.hpp"
#include <bit>
#include <Windows.h>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace studio;
using namespace std::chrono_literals;
using Paths=std::span<const std::filesystem::path>;
using Runtime=devices::Extensions;
using entities::Registry;
Control fixtureControl{};
uint64_t query(Test key){return fixtureControl(key,Test::Normal);}
void chooseTrial(Test trial){fixtureControl(Test::Use,trial);}
void expect(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
template<class F> void reject(F&& call){
    try{call();}catch(const std::exception&){return;}
    throw std::runtime_error("Expected native rejection");
}
FixedPublication sample(Registry& db,uint64_t epoch=1){
    FixedPublication out{};
    out.version={db.world(),epoch,3};
    out.raw={9,2,2};
    out.tick=1;
    return out;
}
Inputs tracked(){
    Inputs in{};
    auto& hand=in.controller;
    hand.position={.25f,1,.25f};hand.hand=true;hand.grip=true;
    hand.origin={3,7,123};hand.timestamp=.25;hand.source=Owner::Controller;
    in.lease=9;in.validUntil=2;
    in.desktop.timestamp=.5;in.left=hand;
    in.controllerRelease=true;
    return in;
}
void registration(Paths paths){
    for(auto mode:{Test::BadAbi,Test::BadSize,Test::BadLayout,Test::BadContract,Test::Unknown,Test::Duplicate,
                   Test::NoContract,Test::BadObjects,Test::DuplicateObject}){
        chooseTrial(mode);
        reject([&]{Runtime bad(paths);});
    }
    chooseTrial(Test::Normal);
    reject([&]{std::array dup{paths.front(),paths.front()};Runtime bad(dup);});
    reject([&]{std::array relative{paths.front().filename()};Runtime bad(relative);});
    expect(!query(Test::Started),"Failed negotiation still opened a context");

    Registry a,b;
    Runtime r(paths);
    r.activate(r.stage(a,1,120,false));
    expect(r.before().size()==1&&r.name(0)=="reach"&&a.size()==2,"Missing system binding");
    const auto old=r.handle(0);
    auto shown=sample(a);
    chooseTrial(Test::FailOpen);
    reject([&]{r.stage(b,2,120,false);});
    expect(query(Test::Started)==3&&query(Test::Ended)==1&&r.handle(0)==old,
           "Failed staging changed active world or leaked handles");
    expect(!b.size(),"Failed staging leaked provisional ECS registrations");
    chooseTrial(Test::Normal);
    {
        auto unused=r.stage(b,2,120,false);
        expect(b.size()==2,"Aborted binding fixture not staged");
    }
    expect(!b.size()&&r.handle(0)==old&&query(Test::Ended)==3,"Unused candidate failed to roll back");
    auto input=tracked();
    auto wrong=sample(b);
    r.transform(0,input,wrong,1);
    expect(input.controller.weight==1,"Accepted foreign fixtureControl snapshot");
    r.transform(0,input,shown,1);
    expect(input.controller.weight==.875f&&input.controller.position.x==.1875f&&
           input.controllerRelease&&input.lease==9&&input.validUntil==2&&input.controller.origin==tracked().controller.origin,
           "Retained world cannot dispatch or transform changed host fields");

    bool foreign=false;
    std::thread worker([&]{try{r.publish(shown,{1,.125,true});}catch(const std::logic_error&){foreign=true;}});
    worker.join();
    expect(foreign,"Foreign dispatch reached the registry");
    expect(a.destroy(old),"Live instance cannot be detached");
    auto other=a.create("native","reach");
    expect(old!=other&&a.alive(other)&&!a.alive(old),"Entity generation did not change");
    auto n=query(Test::Entered);
    r.transform(0,input,shown,2);
    expect(query(Test::Entered)==n,"Destroyed instance dispatched through a reused slot");
    r.activate(r.stage(b,2,90,false));
    expect(old.world!=r.handle(0).world&&!b.alive(old)&&query(Test::Ended)==5,"Old module leaked on reload");
    auto current=r.handle(0);
    b.revoke();
    r.activate(r.stage(b,3,90,true));
    expect(!b.alive(current)&&r.handle(0).key==current.key&&b.size()==2,"Reset duplicated registrations");
    auto replay=sample(b,3);
    r.transform(0,input,replay,3);
    expect(query(Test::Entered)==n,"Mapped a replay a second time");
    auto stats=r.finish(&std::cout);
    expect(stats.changed==1&&stats.disabled==1&&stats.rejected==1&&
           query(Test::Started)==query(Test::Ended),"World and module leases disagree");
    reject([&]{r.publish(replay,{});});
}
void edits(Paths paths){
    Registry db;
    Runtime r(paths);
    r.activate(r.stage(db,1,120,false));
    auto shown=sample(db);
    uint64_t frame=0;
    for(auto mode:{Test::Stale,Test::StaleSequence,Test::Partial,Test::BadQuaternion,Test::InventGrip}){
        chooseTrial(mode);
        auto value=tracked();
        if(mode==Test::InventGrip)value.controller.grip=false;
        const auto status=r.transform(0,value,shown,frame++);
        const auto expected=mode==Test::InventGrip?STUDIO_EDIT_RELEASED:
            mode==Test::Partial||mode==Test::BadQuaternion?STUDIO_EDIT_POSE:STUDIO_EDIT_STALE;
        expect(status==expected,"Wrong per-command rejection reason");
        expect(value.controller.position.x==.25f&&value.controller.weight==1.f&&
               value.left.weight==1.f&&value.controller.grip==(mode!=Test::InventGrip),
               "Invalid fixtureControl transaction partially changed input");
    }
    chooseTrial(Test::Normal);
    auto value=tracked();
    value.validUntil=value.desktop.timestamp;
    expect(r.transform(0,value,shown,frame++)==STUDIO_EDIT_EXPIRED,"Missing lease rejection");
    expect(value.controller.position.x==.25f,"Expired lease mutated");
    value=tracked();
    chooseTrial(Test::Fault);
    expect(r.transform(0,value,shown,frame++)==STUDIO_EDIT_FAILED,"Missing fault receipt");
    chooseTrial(Test::Normal);
    expect(r.transform(0,value,shown,frame++)==STUDIO_EDIT_DISABLED,"Faulty system dispatched again");
    auto stats=r.finish(&std::cout);
    expect(stats.received==7&&stats.failed==1&&stats.rejected==6&&!stats.changed&&
           value.controller.weight==1.f,"Input failure not isolated");
}
void pressure(Paths paths){
    chooseTrial(Test::Jam);
    Registry old,current;
    Runtime r(paths);
    r.activate(r.stage(old,1,120,false));
    auto shown=sample(old);
    auto& e=shown.events.items[0];
    shown.events.count=1;
    e.type=EventType::Touch;e.serial=1;e.value=42;
    r.publish(shown,{0,0,true});
    const auto timeout=std::chrono::steady_clock::now()+1s;
    while(!query(Test::Pending)&&std::chrono::steady_clock::now()<timeout)std::this_thread::yield();
    expect(query(Test::Pending)!=0,"Cannot stop observer");
    // Mutate the producer after handing off. The old event must still be 42
    // inside the blocked callback, including after its registry is replaced.
    e.value=99;
    for(unsigned i=1;i<64;++i){
        e.serial=i+1;
        r.publish(shown,{i,i/15.,true});
    }
    expect(!query(Test::Observed),"Blocked receiver stalled the frame owner");
    chooseTrial(Test::Normal);
    r.activate(r.stage(current,2,120,false));
    query(Test::Release);
    const auto deadline=std::chrono::steady_clock::now()+1s;
    while(query(Test::Started)>query(Test::Ended)+2&&std::chrono::steady_clock::now()<deadline)
        std::this_thread::yield();
    auto latest=sample(current,2);
    r.publish(latest,{64,0,true});
    r.publish(latest,{65,.5,true});
    auto stats=r.finish(&std::cout);
    expect(stats.peakSlots==4&&stats.queued==6&&stats.overflow==60&&stats.lostEvents==60&&
           stats.retired==6&&stats.cancelled==3&&stats.delivered==3&&stats.skipped==6&&
           !stats.failed&&stats.reservedBytes<=256*1024&&stats.copiedBytes<2048,
           "Held observer exceeded budget, read the wrong event or lost retirement");
    expect(query(Test::Started)==query(Test::Ended)&&query(Test::Events)==1&&!query(Test::Errors),
           "Stale context or event survived retirement");
}
void eventOnly(Paths paths){
    chooseTrial(Test::EventOnly);
    Registry registry;
    Runtime r(paths);
    r.activate(r.stage(registry,1,120,false));
    auto shown=sample(registry);
    r.publish(shown,{0,0,true});
    shown.events.count=1;
    shown.events.items[0].applied=2;
    r.publish(shown,{1,.25,true});
    shown.events.count=0;
    r.publish(shown,{2,.5,true});
    auto stats=r.finish(&std::cout);
    expect(stats.due==1&&stats.delivered==1&&stats.queued==1&&query(Test::Applied)==2,
           "Event-only consumer called without a new event");
}
} // namespace

int main(int argc,char** argv){
    if(argc!=2)return 1;
    try{
        auto module=LoadLibraryW(std::filesystem::path(argv[1]).c_str());
        expect(module,"Fixture not loaded");
        fixtureControl=std::bit_cast<Control>(GetProcAddress(module,"studio_test_control"));
        expect(fixtureControl,"Missing fixture fixtureControl");
        const std::array paths{std::filesystem::path(argv[1])};
        registration(paths);
        edits(paths);
        pressure(paths);
        eventOnly(paths);
        expect(!query(Test::Errors)&&query(Test::Started)==query(Test::Ended),"Unbalanced lifecycle");
        std::cout<<"closed contexts="<<query(Test::Ended)<<" observed="<<query(Test::Observed)<<"\n";
        FreeLibrary(module);
        expect(!GetModuleHandleW(paths[0].c_str()),"Player retained DLL after shutdown");
        {
            Registry registry;
            Runtime loaded(paths);
            expect(loaded.before().size()==1,"Reload retained previous module state");
            loaded.activate(loaded.stage(registry,1,120,false));
            loaded.finish();
        }
        expect(!GetModuleHandleW(paths[0].c_str()),"Reloaded DLL remained resident");
        return 0;
    }catch(const std::exception& e){
        std::cerr<<e.what()<<"\n";
        return 1;
    }
}
