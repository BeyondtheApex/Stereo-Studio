#include "native/Interaction.h"
#include "Fixture.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <thread>

using namespace std::chrono_literals;

namespace {
std::atomic<Test> mode{Test::Normal};
std::atomic_uint64_t started{},ended{},entered{},observed{},errors{},events{},applied{},periodic{};
std::atomic_bool pending{},release{},refused{};

struct Context {
    StudioWorld world;
    std::thread::id owner;
    bool consumer;
    uint64_t frames{},changes{},count{},commands{},due{},solved{},tick{},sequence{},lastSerial{};
    Test trial;
};
void* create(const StudioWorld* world,bool consumer){
    if(consumer&&mode==Test::FailOpen)return nullptr;
    if(consumer&&world->generation==2&&std::getenv("STUDIO_TEST_REJECT")&&!refused.exchange(true))
        return nullptr;
    auto trial=mode.load();
    if(consumer&&std::getenv("STUDIO_TEST_SLOW"))trial=Test::DeliberatelySlow;
    auto p=new(std::nothrow) Context{*world,std::this_thread::get_id(),consumer};
    if(p){++started;p->trial=trial;}
    return p;
}
void* STUDIO_CALL openMap(const StudioStart* start){return create(&start->identity,false);}
void* STUDIO_CALL openReader(const StudioStart* start){return create(&start->identity,true);}
void STUDIO_CALL finish(void* state){
    auto& c=*static_cast<Context*>(state);
    if(c.consumer)std::printf("fixture generation=%llu replay=%u observed=%llu periodic=%llu events=%llu commands=%llu solved=%llu last_tick=%llu\n",
        c.world.generation,c.world.replay,c.frames,c.due,c.count,c.commands,c.solved,c.tick);
    delete &c;
    ++ended;
}

uint32_t STUDIO_CALL map(void* state,const StudioBatch* batch){
    auto* frame=static_cast<const StudioControlView*>(batch->ports[0].read.data);
    auto& command=batch->ports[1].write;
    auto* out=static_cast<StudioEdits*>(command.data);
    auto& c=*static_cast<Context*>(state);
    ++entered;
    if(c.owner!=std::this_thread::get_id()||c.consumer||c.world.replay||
       uint64_t(frame->version.world)!=c.world.world||uint64_t(frame->version.generation)!=c.world.generation||
       frame->sample.tick!=frame->previous.tick||frame->previous.tick<c.tick){++errors;return 0;}
    const auto& receipt=frame->receipt;
    if(c.frames&&(!receipt.version.sequence||
        receipt.version.world!=frame->version.world||receipt.version.generation!=frame->version.generation||
        receipt.version.sequence>=frame->version.sequence||
        (receipt.status==STUDIO_EDIT_ACCEPTED&&!receipt.mask))){
        ++errors;return 0;
    }
    ++c.frames;
    c.tick=frame->previous.tick;
    if(mode==Test::Fault)return 0;
    const auto& hand=frame->sample.right;
    if(!frame->sample.has_right||!hand.targeted||hand.cancelled)return 1;
    command.count=1;
    out->source=frame->version;
    out->mask=STUDIO_RIGHT;
    auto& value=out->right;
    value.position[0]=hand.position[0]*.75f;
    value.position[1]=hand.position[1];
    value.position[2]=hand.position[2];
    value.has_rotation=hand.has_rotation;
    for(unsigned i=0;i<4;++i)value.rotation[i]=hand.rotation[i];
    value.weight=std::min(hand.weight,.875f);
    value.pressed=hand.pressed;
    switch(mode.load()){
        case Test::Stale:--out->source.generation;break;
        case Test::StaleSequence:--out->source.sequence;break;
        case Test::Partial:out->mask|=STUDIO_LEFT;out->left.position[1]=std::numeric_limits<float>::quiet_NaN();break;
        case Test::BadQuaternion:value.has_rotation=1;value.rotation[0]=4;break;
        case Test::InventGrip:value.pressed=1;break;
        default:break;
    }
    return 1;
}

uint32_t STUDIO_CALL consume(void* state,const StudioBatch* sample){
    const auto& actions=sample->ports[1].read;
    auto& c=*static_cast<Context*>(state);
    if(c.owner==std::this_thread::get_id()||!c.consumer){++errors;return 0;}
    if(c.trial==Test::Jam||c.trial==Test::DeliberatelySlow){
        auto until=std::chrono::steady_clock::now()+(c.trial==Test::Jam?5s:180ms);
        pending.store(true);
        while(!release.load()&&std::chrono::steady_clock::now()<until&&
              !sample->cancelled(sample->cancellation))std::this_thread::sleep_for(1ms);
        pending.store(false);
    }
    auto& f=*static_cast<const StudioFixedView*>(sample->ports[0].read.data);
    if(uint64_t(f.logical.world)!=c.world.world||uint64_t(f.logical.generation)!=c.world.generation||
       uint64_t(f.logical.sequence)<c.sequence||f.tick<c.tick||!std::isfinite(sample->seconds)||
       (f.has_solved&&(!f.solved.input.source||f.solved.firstTick>f.solved.lastTick||
                       uint64_t(f.solved.lastTick)>f.tick))){
        ++errors;return 0;
    }
    c.sequence=uint64_t(f.logical.sequence);c.tick=f.tick;
    for(uint32_t i=0;i<actions.count;++i){
        auto& ev=static_cast<const StudioEvent*>(actions.data)[i];
        if((ev.serial&&ev.serial<=c.lastSerial)||ev.type>STUDIO_EVENT_TYPE_RECOVER||
           (c.trial==Test::Jam&&ev.value!=42)){++errors;return 0;}
        c.lastSerial=ev.serial;
        c.commands+=ev.applied;
        applied+=ev.applied;
    }
    c.solved+=f.has_solved;
    c.count+=actions.count;
    c.due+=sample->periodic;
    ++c.frames;
    events+=actions.count;
    periodic+=sample->periodic;
    ++observed;
    return 1;
}
} // namespace

extern "C" STUDIO_EXPORT uint64_t studio_test_control(Test op,Test value){
    switch(op){
        case Test::Use:mode=value;return 1;
        case Test::Started:return started;
        case Test::Ended:return ended;
        case Test::Entered:return entered;
        case Test::Observed:return observed;
        case Test::Errors:return errors;
        case Test::Pending:return pending;
        case Test::Release:release.store(true);return 1;
        case Test::Events:return events;
        case Test::Applied:return applied;
        case Test::Periodic:return periodic;
        default:return UINT64_MAX;
    }
}

extern "C" STUDIO_EXPORT const StudioModule* STUDIO_CALL studio_module_v2(uint32_t abi,uint32_t features){
    if(abi!=STUDIO_ABI||(features&STUDIO_FEATURES)!=STUDIO_FEATURES)return nullptr;
    static constexpr StudioAccess control[]={{&studio_control_sample,STUDIO_READ},{&studio_control_edits,STUDIO_WRITE}};
    static constexpr StudioAccess watch[]={{&studio_fixed,STUDIO_READ},{&studio_actions,STUDIO_READ|STUDIO_WATCH}};
    static constexpr StudioSystem mapSystem{"reach",STUDIO_BEFORE,STUDIO_LIVE_ONLY,0.,2,control,openMap,finish,map};
    static constexpr StudioSystem reader{"sample",STUDIO_ASYNC,0,15.,2,watch,openReader,finish,consume};
    static constexpr StudioSystem normal[]={mapSystem,reader};
    static constexpr StudioSystem duplicate[]={mapSystem,mapSystem};
    static constexpr StudioSystem missing[]={{"unknown",1u<<14,0,0.,2,control,openMap,finish,map}};
    static constexpr StudioSystem edges[]={{"edges",STUDIO_ASYNC,0,0.,2,watch,openReader,finish,consume}};
    static constexpr StudioModule valid{STUDIO_ABI,sizeof(StudioModule),STUDIO_DATA_ID,sizeof(StudioSystem),2,normal,STUDIO_LAYOUT};
    static const StudioObject repeated[]={{"probe","value"},{"probe","value"}};
    static const StudioModule variants[]={
        {42,sizeof(StudioModule),STUDIO_DATA_ID,sizeof(StudioSystem),2,normal,STUDIO_LAYOUT},
        {STUDIO_ABI,sizeof(StudioModule),STUDIO_DATA_ID,1,2,normal,STUDIO_LAYOUT},
        {STUDIO_ABI,sizeof(StudioModule),STUDIO_DATA_ID^1,sizeof(StudioSystem),2,normal,STUDIO_LAYOUT},
        {STUDIO_ABI,sizeof(StudioModule),STUDIO_DATA_ID,sizeof(StudioSystem),1,missing,STUDIO_LAYOUT},
        {STUDIO_ABI,sizeof(StudioModule),STUDIO_DATA_ID,sizeof(StudioSystem),2,duplicate,STUDIO_LAYOUT},
        {STUDIO_ABI,sizeof(StudioModule),STUDIO_DATA_ID,sizeof(StudioSystem),1,edges,STUDIO_LAYOUT},
        {STUDIO_ABI,sizeof(StudioModule),STUDIO_DATA_ID,sizeof(StudioSystem),2,normal,{1,1,1,1,1}},
        {STUDIO_ABI,sizeof(StudioModule),0,sizeof(StudioSystem),2,normal,STUDIO_LAYOUT},
        {STUDIO_ABI,sizeof(StudioModule),STUDIO_DATA_ID,sizeof(StudioSystem),2,normal,STUDIO_LAYOUT,1,nullptr},
        {STUDIO_ABI,sizeof(StudioModule),STUDIO_DATA_ID,sizeof(StudioSystem),2,normal,STUDIO_LAYOUT,2,repeated},
    };
    switch(mode.load()){
        case Test::BadAbi:return variants+0;
        case Test::BadSize:return variants+1;
        case Test::NoContract:return variants+7;
        case Test::BadObjects:return variants+8;
        case Test::DuplicateObject:return variants+9;
        case Test::BadLayout:return variants+6;
        case Test::BadContract:return variants+2;
        case Test::Unknown:return variants+3;
        case Test::Duplicate:return variants+4;
        case Test::EventOnly:return variants+5;
        default:return &valid;
    }
}
