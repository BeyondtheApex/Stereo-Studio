#include "runtime/entities/Column.hpp"
#include "runtime/native/Exchange.hpp"
#include "runtime/resources/SharedSlots.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace {
using namespace studio;
using namespace studio::native;
using entities::Registry;
using entities::Handle;
void expect(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
template<class F> void invalid(F&& run){
    try{run();}catch(const std::invalid_argument&){return;}
    throw std::runtime_error("Expected rejection");
}
void* STUDIO_CALL openTest(const StudioStart*){return nullptr;}
void STUDIO_CALL closeTest(void*){}
uint32_t STUDIO_CALL runTest(void*,const StudioBatch*){return 1;}
template<size_t N>
StudioSystem system(const char* name,uint32_t phase,const StudioAccess (&ports)[N]){
    return {name,phase,0,0.,N,ports,openTest,closeTest,runTest};
}
constexpr StudioChannel signal{"sensor.trigger","u32",STUDIO_EVENT,4,4,4,STUDIO_ACCEPT};
constexpr StudioChannel task{"sensor.send","u32",STUDIO_COMMAND,4,4,4,0};
constexpr StudioChannel level{"sensor.level","u32",STUDIO_COMPONENT,4,4,3,STUDIO_EXPOSE};
constexpr StudioChannel bulk{"sensor.samples","u32",STUDIO_RESOURCE,4,4,4,0};
constexpr uint32_t watch=STUDIO_READ|STUDIO_WATCH;
constexpr StudioAccess source[]={{&signal,watch},{&task,STUDIO_WRITE},{&level,STUDIO_WRITE}};
constexpr StudioAccess process[]={{&task,watch},{&level,watch},{&bulk,STUDIO_WRITE}};
constexpr StudioAccess consume[]={{&bulk,watch}};
const auto producer=system("producer",STUDIO_BEFORE,source);
const auto processor=system("processor",STUDIO_BEFORE,process);
const auto receiver=system("receiver",STUDIO_AFTER,consume);
const std::array items{&receiver,&processor,&producer};

void schema(){
    const Catalog spec(items);
    expect(spec.before==std::vector<uint32_t>({2,1})&&spec.after==std::vector<uint32_t>({0})&&
        spec.background.empty(),"Dependencies did not order groups");
    auto broken=bulk;
    StudioAccess access[]={{&broken,STUDIO_READ}};
    auto bad=system("another",STUDIO_AFTER,access);
    auto reject=[&]{
        std::array all{items[0],items[1],items[2],static_cast<const StudioSystem*>(&bad)};
        invalid([&]{Catalog test(all);});
    };
    broken.stride=8;reject();broken=bulk;
    broken.alignment=3;reject();broken=bulk;
    broken.format="i32";reject();broken=bulk;
    broken.flags=STUDIO_ACCEPT;reject();broken=bulk;
    access[0].access=STUDIO_WRITE;reject();
    bad.phase=STUDIO_ASYNC;reject();
    bad.phase=STUDIO_BEFORE;
    access[0]={&task,STUDIO_READ};reject();
    access[0]={&signal,STUDIO_WATCH};reject();
    access[0]={&signal,STUDIO_WRITE};
    const StudioAccess loop[]={{&bulk,watch},{&signal,STUDIO_WRITE}};
    bad=system("cycle",STUDIO_BEFORE,loop);reject();
    bad.phase=STUDIO_AFTER;reject();
    const StudioAccess duplicate[]={{&bulk,STUDIO_READ},{&bulk,watch}};
    bad=system("duplicate",STUDIO_AFTER,duplicate);reject();
    bad=system("conflict",STUDIO_AFTER,consume);
    std::array services{Service{&bulk,STUDIO_BEFORE,STUDIO_READ}};
    invalid([&]{Catalog wrong(items,services);});
}

void devices(){
    const StudioSharedSource good{2,[](const char*,uint32_t,StudioSharedBufferInfo*,void**)->uint32_t{return 0;}};
    auto fixture=good;
    auto channel=bulk;
    channel.flags=STUDIO_EXPOSE;channel.device=&fixture;
    StudioAccess dev[]={{&channel,STUDIO_WRITE}};
    const auto produce=system("device",STUDIO_BEFORE,dev);
    std::array specs{&produce};
    auto reject=[&]{invalid([&]{Catalog fail(specs);});};
    channel.kind=STUDIO_EVENT;reject();channel.kind=STUDIO_RESOURCE;
    dev[0].access=watch;reject();dev[0].access=STUDIO_WRITE;
    fixture.slots=0;reject();fixture.slots=UINT32_MAX;reject();fixture=good;
    fixture.open=nullptr;reject();fixture=good;
    channel.stride=2;channel.alignment=2;reject();channel.stride=channel.alignment=4;
    Catalog spec(specs);
    Registry db;
    auto& receipts=*spec.streams.at(0).leases;
    expect(receipts.size()==2&&receipts.data()[0].state==STUDIO_SHARED_STATE_EMPTY,"Initial receipts");
    constexpr uint64_t wide=(uint64_t{0xf0020001}<<32)|0x7654321u;
    {
        Exchange bus(spec,db);
        auto offer=[&](StudioSharedSlice slice,uint32_t rows=1,uint32_t flags=0){
            auto& write=bus.prepare(0)->write;
            expect(!write.data&&!write.marks&&write.device&&write.capacity==4&&
                   !write.device->next.ready&&write.device->receipts==receipts.data(),
                   "Device resources must not expose CPU storage or prior offers");
            write.count=rows;write.device->next=slice;write.flags=flags;
            return bus.commit(0);
        };
        expect(offer({7,0,8},2)&&!bus.read(0).data&&bus.device(0).ready==7,"Missing shared publication");
        bus.end();
        expect(receipts.offered({7,0})&&!offer({8,0,0}),"Pending allocation overwritten");
        expect(!offer({7,0,0})&&!offer({6,0,4})&&!offer({0,1,0})&&!offer({8,2,0})&&
               !offer({8,0,2})&&!offer({8,0,12},2)&&!offer({8,0,0},5)&&!offer({8,0,0},0)&&
               !offer({8,0,0},1,STUDIO_CLEAR)&&!offer({8,0,0},0,STUDIO_CLEAR),
               "Malformed, repeated or out-of-range publication");
        auto& mutated=bus.prepare(0)->write;
        mutated.data=&channel;
        expect(!bus.commit(0),"Device writer spoofed a host buffer");
        bus.prepare(0)->write.device->receipts=nullptr;
        expect(!bus.commit(0)&&receipts.offered({7,0}),"Device writer spoofed receipts");
        bus.prepare(0)->write.device=nullptr;
        expect(!bus.commit(0)&&!bus.post(0,{},STUDIO_CLEAR)&&bus.read(0).sequence==1&&
               bus.read(0).count==2&&bus.device(0).firstByte==8,"Failed offer changed existing publication");
        expect(offer({1,1,12})&&offer({},0)&&bus.device(0).slot==1&&offer({},0,STUDIO_CLEAR)&&
               !bus.device(0).ready&&!bus.read(0).count&&!offer({7,0,0})&&!offer({1,1,0})&&
               offer({8,0,4})&&bus.stats().resources==4&&!bus.stats().copiedBytes,
               "Per-allocation ordering or clear across slots");
        expect(receipts.data()[1].state==STUDIO_SHARED_STATE_DISCARDED&&receipts.offered({8,0}),
               "A cleared allocation kept its offer");
        receipts.submitted({7,0});
        expect(receipts.offered({8,0}),"Late completion resolved the wrong offer");
        receipts.submitted({8,0});
        expect(offer({wide,1,0})&&receipts.data()[0].state==STUDIO_SHARED_STATE_SUBMITTED&&
               receipts.data()[1].ready[0]==uint32_t(wide)&&receipts.data()[1].ready[1]==uint32_t(wide>>32),
               "Physical return lost on replacement or 64-bit timeline truncated");
    }
    Registry replacement;
    Exchange reset(spec,replacement);
    auto& write=reset.prepare(0)->write;
    auto data=write.device->receipts;
    expect(data[0].state==STUDIO_SHARED_STATE_SUBMITTED&&data[1].state==STUDIO_SHARED_STATE_DISCARDED,
           "World retirement damaged the physical slot history");
    write.count=1;write.device->next={wide,1};
    expect(!reset.commit(0)&&!reset.read(0).count,"Reused the last timeline value in a new world");
    auto& ok=reset.prepare(0)->write;
    ok.count=1;ok.device->next={wide+1,1};
    expect(reset.commit(0)&&receipts.offered({wide+1,1}),"Fresh timeline value after reset");

    auto separate=channel;separate.name="other";
    const StudioAccess writes[]={{&separate,STUDIO_WRITE},{&bulk,STUDIO_WRITE}};
    auto pair=system("together",STUDIO_BEFORE,writes);
    Catalog two(std::array{&pair});
    Exchange atomic(two,replacement);
    auto* out=atomic.prepare(0);
    out[0].write.count=1;out[0].write.device->next={1,0};
    out[1].write.count=UINT32_MAX;
    expect(!atomic.commit(0)&&two.streams[0].leases->data()[0].state==STUDIO_SHARED_STATE_EMPTY,
           "A bad trailing port leaked a device receipt");
}

uint32_t word(const StudioRows& rows,uint32_t i){
    expect(i<rows.count&&rows.data&&rows.stride==4,"Invalid row span");
    uint32_t value;
    std::memcpy(&value,static_cast<const std::byte*>(rows.data)+4*i,4);
    return value;
}
void write(StudioWrite& out,uint32_t value,Handle handle={},uint32_t op=0){
    expect(out.data&&out.count<out.capacity,"Missing producer storage");
    if(out.marks)out.marks[out.count]={handle,100+value,op};
    std::memcpy(static_cast<std::byte*>(out.data)+4*out.count++,&value,4);
}
void dataflow(){
    Registry db,foreign;
    auto a=db.create("unit","a"),b=db.create("unit","b"),c=db.create("unit","c"),d=db.create("unit","d");
    auto unknown=foreign.create("unit","a");
    Catalog spec(items);
    Exchange bus(spec,db);
    auto id=[&](auto& channel){return spec.find(channel.name);};
    auto input=[&](Handle target,uint32_t value){
        StudioMark mark{target,3000+value};
        return bus.post(id(signal),{&value,&mark,nullptr,1,4,0,100});
    };
    auto& column=db.column(level.name,level.format,4,3);
    invalid([&]{db.column(level.name,"other",4,3);});
    expect(!bus.changed(0)&&!bus.changed(1)&&!bus.changed(2),"Empty trigger");
    expect(!input(unknown,7)&&!input({0,123},5)&&!bus.read(id(signal)).count,"Foreign or malformed target");
    expect(input(a,41)&&input(b,42)&&input({},43)&&input(c,44)&&!input(d,45),"Bounded event burst");
    expect(bus.changed(2)&&!bus.changed(1),"Wrong trigger");
    auto* source=bus.prepare(2);
    const auto& first=source[0].read;
    expect(first.timestampNs==100&&first.count==4&&word(first,1)==42&&
           first.marks[0].target==a&&!first.marks[2].target&&first.marks[3].correlation==3044,
           "Dropped, reordered or retargeted event");
    invalid([&]{bus.prepare(1);});
    expect(!input(a,99),"Reentrant source");
    write(source[1].write,1,a);write(source[2].write,9,unknown);
    expect(!bus.commit(2)&&!bus.read(id(task)).count&&!column.count()&&!bus.changed(1),
           "Late rejection partially applied an earlier port");
    source=bus.prepare(2);
    write(source[1].write,11,a);write(source[1].write,22,b);
    write(source[2].write,51,a);write(source[2].write,52,b);write(source[2].write,53,c);
    expect(bus.commit(2)&&bus.changed(1)&&!bus.changed(2),"Committed command was not delivered once");
    auto* proc=bus.prepare(1);
    expect(word(proc[0].read,0)==11&&word(proc[0].read,1)==22&&proc[1].changes.count==3&&
           word(proc[1].read,column.find(b))==52&&proc[1].read.entities[column.find(a)]==a,
           "State and event differ");
    auto ptr=proc[2].write.data;
    proc[2].write.timestampNs=700;
    write(proc[2].write,123);
    expect(bus.commit(1)&&bus.changed(0),"No resource publication");
    auto* sink=bus.prepare(0);
    expect(sink->read.data==ptr&&sink->read.timestampNs==700&&word(sink->read,0)==123&&
        bus.commit(0)&&!bus.changed(0),"Published bulk data was copied, corrupted or delivered twice");
    bus.end();
    expect(!bus.read(id(task)).count&&!bus.read(id(signal)).count&&!bus.changes(id(level)).count&&
           column.count()==3&&word(bus.read(id(bulk)),0)==123,"Wrong frame lifetime");

    // Entire column is full. Update and replace with no intermediate capacity.
    source=bus.prepare(2);
    write(source[2].write,54,d);write(source[2].write,0,a,STUDIO_REMOVE);write(source[2].write,56,b);
    expect(bus.commit(2)&&bus.changed(1)&&column.find(a)==UINT32_MAX&&column.count()==3&&
           word(bus.read(id(level)),column.find(d))==54&&word(bus.read(id(level)),column.find(b))==56&&
           bus.changes(id(level)).marks[1].operation==STUDIO_REMOVE,"State transition mismatch");
    bus.end();
    source=bus.prepare(2);
    write(source[2].write,0,d,STUDIO_REMOVE);write(source[2].write,999,d);
    expect(!bus.commit(2)&&column.count()==3,"Ambiguous component operation");
    source=bus.prepare(2);
    write(source[2].write,91,a);
    expect(!bus.commit(2)&&column.find(a)==UINT32_MAX,"Exceeded capacity");
    source=bus.prepare(2);
    source[1].write.count=UINT32_MAX;
    expect(!bus.commit(2),"Spoofed write count accepted");
    source=bus.prepare(2);source[2].write.data=nullptr;
    expect(!bus.commit(2),"Spoofed pointer accepted");
    source=bus.prepare(2);source[0].write.count=1;
    expect(!bus.commit(2),"Read-only port wrote data");
    StudioSharedWrite fabricated{};
    proc=bus.prepare(1);proc[2].write.device=&fabricated;
    expect(!bus.commit(1),"Host writer spoofed a device slice");
    proc=bus.prepare(1);proc[2].write.flags=STUDIO_CLEAR;
    expect(bus.commit(1)&&bus.changed(0)&&!bus.read(id(bulk)).count,"Revocation did not wake consumer");
    expect(db.destroy(b)&&column.count()==2&&column.find(b)==UINT32_MAX&&
           word(bus.read(id(level)),column.find(c))==53,"EnTT removal lost a dense row");
    auto next=db.create("unit","replacement");
    expect(column.find(next)==UINT32_MAX&&!input(b,3),"Reused entity inherited an old state");
    auto& stats=bus.stats();
    expect(stats.mutations==6&&stats.removed==1&&stats.commands==2&&stats.resources==2&&
           stats.events==4&&stats.overflow>=3&&stats.rejected>=9,"Missing measurements");
    db.revoke();
    expect(!column.count()&&!input(next,55),"Reset retained state");
    invalid([&]{bus.prepare(0);});
    std::printf("event_bus batches=%llu mutations=%llu rejected=%llu overflow=%llu reserved=%llu copied=%llu\n",
                stats.dispatches,stats.mutations,stats.rejected,stats.overflow,stats.reservedBytes,stats.copiedBytes);
}
}
int main()try{
    schema();devices();dataflow();
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Exchange: %s\n",e.what());
    return 1;
}
