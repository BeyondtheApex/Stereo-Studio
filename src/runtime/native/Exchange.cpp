#include "Exchange.hpp"
#include "../entities/Column.hpp"
#include "../jobs/Plan.hpp"
#include "../resources/SharedSlots.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <optional>
#include <stdexcept>

namespace studio::native {
bool Catalog::identifier(std::string_view v)noexcept{
    return !v.empty()&&v.size()<=64&&v.find_first_not_of(
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-")==v.npos;
}
namespace {
constexpr uint32_t absent=UINT32_MAX;
constexpr uint64_t maxBytes=256ull<<20;
void check(bool valid,const char* reason){
    if(!valid)throw std::invalid_argument(reason);
}
void validate(const StudioChannel& c){
    check(Catalog::identifier(c.name)&&Catalog::identifier(c.format)&&c.kind>=STUDIO_COMPONENT&&c.kind<=STUDIO_RESOURCE&&
        c.stride&&std::has_single_bit(c.alignment)&&c.alignment<=16&&!(c.stride%c.alignment)&&
        c.capacity&&c.capacity<=(1u<<24)&&uint64_t(c.stride)*c.capacity<=maxBytes&&
        (!c.device||(c.kind==STUDIO_RESOURCE&&!(c.stride%4)&&c.device->slots&&c.device->open))&&
        !(c.flags&~(STUDIO_EXPOSE|STUDIO_ACCEPT))&&
        (!(c.flags&STUDIO_ACCEPT)||c.kind==STUDIO_COMMAND||c.kind==STUDIO_EVENT),
        "Invalid channel definition");
}
bool same(const StudioChannel& a,const StudioChannel& b){
    return a.kind==b.kind&&a.stride==b.stride&&a.alignment==b.alignment&&
        a.capacity==b.capacity&&a.flags==b.flags&&a.device==b.device&&!std::strcmp(a.format,b.format);
}
uint64_t area(const StudioChannel& c){
    return uint64_t(c.capacity)*(c.stride+(c.kind==STUDIO_RESOURCE?0:sizeof(StudioMark)));
}
}
uint32_t Catalog::find(std::string_view key)const noexcept{
    for(uint32_t i=0;i<streams.size();++i)if(key==streams[i].type->name)return i;
    return absent;
}

Catalog::Catalog(std::span<const StudioSystem* const> declarations,std::span<const Service> services){
    check(declarations.size()<=256&&services.size()<=256,"Too many systems or host services");
    for(auto& s:services){
        check(s.type&&s.phase>=STUDIO_BEFORE&&s.phase<=STUDIO_AFTER&&
              (s.access==STUDIO_READ||s.access==STUDIO_WRITE),"Invalid host service");
        validate(*s.type);
        check(!s.type->flags&&!s.type->device&&find(s.type->name)==absent,"Duplicate or externally exposed host service");
        streams.push_back({s.type,uint32_t(streams.size())});
    }
    jobs::Plan plan;
    for(auto* declaration:declarations){
        check(declaration&&identifier(declaration->name),"Missing native system");
        const auto& e=*declaration;
        check(e.phase>=STUDIO_BEFORE&&e.phase<=STUDIO_ASYNC&&!(e.flags&~STUDIO_LIVE_ONLY)&&
              e.rateHz>=0&&e.rateHz<=100000&&e.count<=128&&(!e.count||e.ports)&&e.begin&&e.end&&e.run,
              "Invalid system schedule, ports or lifecycle");
        auto& sys=systems.emplace_back(System{declaration});
        plan.add(e.name);
        for(const auto& port:std::span(e.ports,e.count)){
            check(port.channel,"Missing channel");
            const auto& c=*port.channel;
            validate(c);
            auto id=find(c.name);
            if(id==absent){
                id=uint32_t(streams.size());
                streams.push_back({&c});
            }
            auto& stream=streams[id];
            check(same(c,*stream.type),"Conflicting channel schemas");
            check(std::ranges::none_of(sys.ports,[&](auto& p){return p.channel==id;}),"Duplicate port");
            const auto access=port.access;
            const bool read=access&STUDIO_READ,write=access&STUDIO_WRITE,watch=access&STUDIO_WATCH;
            check(!(access&~(STUDIO_READ|STUDIO_WRITE|STUDIO_WATCH))&&(read||write)&&(!watch||read)&&
                  (!write||e.phase!=STUDIO_ASYNC)&&(!(read&&write)||c.kind==STUDIO_COMPONENT||c.kind==STUDIO_RESOURCE),
                  "Invalid channel access");
            // A device slice can only be consumed through a leased GPU
            // publication. It is never an addressable CPU record array.
            check(!c.device||(!read&&write),"Device records require GPU consumers");
            if(stream.service!=absent){
                const auto& service=services[stream.service];
                check((access&~STUDIO_WATCH)==service.access&&std::min(e.phase,STUDIO_AFTER)==service.phase,
                      "Host port in wrong phase or direction");
            }
            sys.ports.push_back({id,access});
            stream.readers+=read;
            stream.writers+=write;
            stream.watched|=watch;
            stream.changes|=watch&&c.kind==STUDIO_COMPONENT;
            sys.watched|=watch;
        }
    }
    if(systems.empty())return;
    std::vector<std::vector<uint32_t>> writers(streams.size());
    for(uint32_t i=0;i<systems.size();++i)for(const auto& route:systems[i].ports)
        if(route.access&STUDIO_WRITE)writers[route.channel].push_back(i);
    for(uint32_t i=0;i<systems.size();++i){
        auto& consumer=systems[i];
        std::vector<bool> used(systems.size());
        for(auto& route:consumer.ports){
            auto& stream=streams[route.channel];
            if(stream.service!=absent||!(route.access&STUDIO_READ))continue;
            for(auto producer:writers[route.channel]){
                if(producer==i||used[producer])continue;
                auto before=systems[producer].entry->phase,after=consumer.entry->phase;
                check(before<=after,"A current batch cannot read a later phase");
                if(before==after)plan.depends(i,producer);
                used[producer]=true;
            }
        }
    }
    // Reuse the engine's ordinary cycle detection and stable order. The
    // resulting array is also the owner order for batched delivery.
    plan.seal();
    for(auto i:plan.order()){
        auto phase=systems[i].entry->phase;
        (phase==STUDIO_BEFORE?before:phase==STUDIO_AFTER?after:background).push_back(i);
    }
    for(auto& stream:streams){
        if(stream.service!=absent)continue;
        auto& c=*stream.type;
        check(stream.writers<=1||(c.kind==STUDIO_EVENT||c.kind==STUDIO_COMMAND),
              "Mutable state or resource has multiple authors");
        check(c.kind!=STUDIO_COMMAND||stream.readers==1,"Commands require one receiver");
        if(c.flags){
            auto id=uint32_t(&stream-streams.data());
            if(c.flags&STUDIO_ACCEPT){
                check(!stream.writers&&c.stride<=64,"IPC input must be an independent short message");
                bool receiver=false;
                for(auto& s:systems)for(auto& p:s.ports)
                    if(p.channel==id&&s.entry->phase!=STUDIO_ASYNC&&(p.access&STUDIO_WATCH))receiver=true;
                check(receiver,"External requests require an owner subscriber");
            }
            exposed.push_back(id);
        }
        if(!stream.required())continue;
        if(c.device){
            check(stream.writers==1,"Missing device producer");
            reservedBytes+=sizeof(StudioSharedSlice)+sizeof(StudioSharedWrite)+uint64_t(c.device->slots)*sizeof(StudioSharedReceipt);
            check(reservedBytes<=maxBytes,"World device slot budget exceeded");
            stream.leases=std::make_shared<resources::SharedSlots>(c.device->slots);
            continue;
        }
        if(c.kind==STUDIO_COMPONENT){
            keyCapacity=std::max(keyCapacity,size_t(c.capacity));
            reservedBytes+=uint64_t(c.capacity)*(sizeof(StudioEntity)+c.stride+4);
        }
        if(stream.writers)reservedBytes+=area(c);
        if(c.kind!=STUDIO_COMPONENT||stream.changes)reservedBytes+=area(c);
        check(reservedBytes<=maxBytes,"World channel budget exceeded");
    }
}

// Slabs are never resized after preparation. Separate read and scratch
// storage allows validation of an entire batch before any consumer sees it.
namespace {
// Private event listeners share the existing world channel budget, including
// the temporary keys and lane views reserved beside the catalog payload.
uint64_t workingBytes(const Catalog& plan)noexcept{
    auto bytes=plan.reservedBytes+plan.keyCapacity*sizeof(uint64_t);
    for(auto& system:plan.systems)bytes+=system.ports.size()*(sizeof(StudioPort)+sizeof(uint64_t));
    return bytes;
}
struct alignas(16) Block {std::byte data[16];};
struct Slab {
    std::vector<Block> bytes;
    std::vector<StudioMark> marks;
    void allocate(const StudioChannel& c){
        bytes.resize((size_t(c.stride)*c.capacity+15)/16);
        if(c.kind!=STUDIO_RESOURCE)marks.resize(c.capacity);
    }
    void* at(size_t offset=0)noexcept{
        return bytes.empty()?nullptr:std::as_writable_bytes(std::span(bytes)).data()+offset;
    }
    StudioMark* tags()noexcept{return marks.empty()?nullptr:marks.data();}
};
struct DevicePublication {
    resources::SharedSlots& leases;
    StudioSharedSlice current{};
    StudioSharedWrite write{};

    explicit DevicePublication(resources::SharedSlots& bank):leases(bank){}
    ~DevicePublication(){leases.discard(current);}
};
struct Channel {
    Slab value,scratch;
    std::unique_ptr<DevicePublication> device;
    entities::Column* column{};
    uint32_t count{},latest{},touched{},limit{};
    uint64_t sequence{},consumed{};
    int64_t time{};
    bool dirty{};
};
struct Lane {
    std::vector<StudioPort> io;
    std::vector<uint64_t> seen;
};
}
// A pulse consumer needs a write target and validation, but no retained
// payload. A normal reader, telemetry client or async observer already has
// storage. Do not allocate a second pair of slabs for these channels.
struct Exchange::Listening {
    struct Writer {uint32_t id;Slab scratch;};
    std::weak_ptr<const void> owner;
    std::vector<uint32_t> ids,counts;
    std::vector<Writer> privateWriters;
    std::optional<uint64_t> frame;
    uint64_t bytes{};
};
void Exchange::Release::operator()(Listening* set)const noexcept{delete set;}

Exchange::EventSet Exchange::listen(const Catalog& plan,std::weak_ptr<const void> owner,
                                    std::span<const std::string_view> names){
    if(names.empty())return {};
    check(names.size()<=plan.streams.size(),"Too many event subscriptions");
    EventSet next(new Listening);
    next->owner=std::move(owner);
    next->bytes=sizeof(Listening)+2*names.size()*sizeof(uint32_t);
    next->ids.reserve(names.size());
    std::vector<bool> used(plan.streams.size());
    size_t writers=0;
    for(auto name:names){
        auto id=plan.find(name);
        check(id!=absent,"Unknown event channel");
        check(!used[id],"Duplicate event subscription");
        used[id]=true;
        const auto& stream=plan.streams[id];
        const auto& c=*stream.type;
        check(c.kind==STUDIO_EVENT&&stream.service==absent,"Expected a native event channel");
        check(stream.writers||(c.flags&STUDIO_ACCEPT),"Event channel has no producer");
        if(!stream.required()){
            ++writers;
            const auto bytes=size_t(c.stride)*c.capacity;
            next->bytes+=sizeof(Listening::Writer)+((bytes+15)&~size_t(15))+sizeof(StudioMark)*c.capacity;
        }
        next->ids.push_back(id);
    }
    check(next->bytes+workingBytes(plan)<=maxBytes,"Event subscription exceeds the world channel budget");
    next->privateWriters.reserve(writers);
    next->counts.resize(names.size());
    for(auto id:next->ids)if(!plan.streams[id].required()){
        auto& writer=next->privateWriters.emplace_back();
        writer.id=id;
        writer.scratch.allocate(*plan.streams[id].type);
    }
    return next;
}

struct Exchange::State {
    const Catalog& plan;
    entities::Registry& db;
    const uint64_t world;
    std::vector<Channel> channels;
    std::vector<Lane> lanes;
    std::vector<uint32_t> touched;
    std::vector<uint64_t> keys;
    BusStats stats;
    EventSet events;
    uint32_t prepared=absent;

    State(const Catalog& schema,entities::Registry& registry)
        :plan(schema),db(registry),world(db.world()),channels(plan.streams.size()),lanes(plan.systems.size()){
        stats.reservedBytes=workingBytes(plan);
        touched.reserve(channels.size());
        for(uint32_t i=0;i<channels.size();++i){
            auto& stream=plan.streams[i];
            if(stream.service!=absent||!stream.required())continue;
            auto& state=channels[i];
            auto& c=*stream.type;
            state.limit=c.capacity;
            if(c.device){
                state.device=std::make_unique<DevicePublication>(*stream.leases);
                continue;
            }
            if(c.kind==STUDIO_COMPONENT)state.column=&db.column(c.name,c.format,c.stride,c.capacity);
            if(c.kind!=STUDIO_COMPONENT||stream.changes)state.value.allocate(c);
            if(stream.writers)state.scratch.allocate(c);
        }
        keys.reserve(plan.keyCapacity);
        for(uint32_t i=0;i<lanes.size();++i){
            auto count=plan.systems[i].ports.size();
            lanes[i].io.resize(count);
            lanes[i].seen.resize(count);
        }
    }

    StudioRows rows(uint32_t id,bool delta=false)const{
        const auto& s=channels[id];
        const auto& stream=plan.streams[id];
        const auto& c=*stream.type;
        if(s.column&&!delta)
            return {s.column->data(),nullptr,s.column->entities().data(),s.column->count(),c.stride,
                    s.column->revision(),s.time};
        return {s.device?nullptr:s.value.bytes.data(),s.value.marks.empty()?nullptr:s.value.marks.data(),
                nullptr,s.count,c.stride,s.sequence,s.time};
    }
    bool reject(bool full=false){
        ++stats.rejected;
        stats.overflow+=full;
        return false;
    }
    bool valid(uint32_t id,const StudioRows& next,uint32_t flags){
        auto& s=channels[id];
        auto& c=*plan.streams[id].type;
        const uint32_t n=next.count;
        if(db.world()!=world||next.stride!=c.stride||next.timestampNs<0||
           (n&&!next.data&&!s.device)||(flags&&!(flags==STUDIO_CLEAR&&c.kind==STUDIO_RESOURCE&&!n)))return reject();
        if(n>c.capacity)return reject(true);
        if(s.device){
            const auto& sample=s.device->write.next;
            if(!n)return (!sample.ready&&!sample.firstByte&&!sample.slot)||reject();
            const auto offset=sample.firstByte;
            if(!s.device->leases.accepts(sample)||
               offset%std::max(c.alignment,4u)||uint64_t(n)*c.stride+offset>uint64_t(c.capacity)*c.stride)
                return reject();
            return true;
        }
        if(!n||c.kind==STUDIO_RESOURCE)return true;
        if(!next.marks)return reject();
        if((!s.column||plan.streams[id].changes)&&n>c.capacity-s.count)return reject(true);
        // Event and command batches have no column operations or key set.
        // Validate broadcast and generation-tagged targets in one pass.
        if(!s.column){
            for(auto& mark:std::span(next.marks,n)){
                auto h=mark.target;
                if((mark.operation|mark.reserved)||(h?!db.alive(h):h.key!=0))return reject();
            }
            return true;
        }
        size_t projected=s.column->count();
        keys.clear();
        bool ordered=true;
        for(auto& mark:std::span(next.marks,n)){
            auto h=mark.target;
            if(mark.reserved||!h||!db.alive(h)||mark.operation>STUDIO_REMOVE)return reject();
            auto exists=s.column->find(h)!=absent;
            if(mark.operation==STUDIO_REMOVE){
                if(!exists)return reject();
                --projected;
            }else if(!exists)++projected;
            ordered&=keys.empty()||keys.back()<h.key;
            keys.push_back(h.key);
        }
        if(projected>c.capacity)return reject(true);
        if(!ordered){
            std::ranges::sort(keys);
            if(std::ranges::adjacent_find(keys)!=keys.end())return reject();
        }
        return true;
    }
    void append(uint32_t id,const StudioRows& next){
        auto& s=channels[id];
        if(!s.dirty){s.dirty=true;touched.push_back(id);}
        // First writer owns its complete channel slab. Hand it off in
        // place. Subsequent writers append to preserve declaration order.
        if(!s.count&&next.data==s.scratch.bytes.data()&&next.data){
            std::swap(s.scratch,s.value);
            s.touched=s.latest;
            s.count=next.count;
            return;
        }
        const size_t bytes=size_t(next.count)*next.stride;
        std::memmove(s.value.at(size_t(s.count)*next.stride),next.data,bytes);
        std::memmove(s.value.tags()+s.count,next.marks,next.count*sizeof(StudioMark));
        stats.copiedBytes+=bytes+next.count*sizeof(StudioMark);
        s.count+=next.count;
    }
    void apply(uint32_t id,const StudioRows& next,uint32_t flags){
        auto& stream=plan.streams[id];
        auto& c=*stream.type;
        auto& s=channels[id];
        if(!next.count&&!flags)return;
        ++stats.writes;
        ++s.sequence;
        s.time=next.timestampNs;
        const size_t bytes=size_t(next.count)*next.stride;
        switch(c.kind){
        case STUDIO_COMPONENT:
            // Free outgoing rows first. A full column can atomically replace
            // an entity even if the new row precedes removal in the batch.
            for(auto& mark:std::span(next.marks,next.count))if(mark.operation==STUDIO_REMOVE){
                s.column->remove(mark.target);
                ++stats.removed;
            }
            for(size_t i=0;i<next.count;++i)if(!next.marks[i].operation){
                const auto* p=static_cast<const std::byte*>(next.data)+i*c.stride;
                s.column->put(next.marks[i].target,p);
                stats.copiedBytes+=c.stride;
            }
            stats.mutations+=next.count;
            if(stream.changes)append(id,next);
            s.sequence=s.column->revision();
            break;
        case STUDIO_RESOURCE:
            if(s.device){
                auto& p=*s.device;
                p.leases.discard(p.current);
                p.current=p.write.next;
                if(next.count)p.leases.offer(p.current);
            }else if(next.data==s.scratch.bytes.data()&&!s.scratch.bytes.empty())
                std::swap(s.scratch,s.value);
            else if(bytes){
                std::memmove(s.value.at(),next.data,bytes);
                stats.copiedBytes+=bytes;
            }
            s.count=next.count;
            ++stats.resources;
            break;
        default:
            if(c.kind==STUDIO_COMMAND)stats.commands+=next.count;else stats.events+=next.count;
            // Payload readers own a retained slab. A private observer only
            // needs the same row count and capacity checks as other events.
            if(!s.value.bytes.empty())append(id,next);
            else if(s.limit)s.count+=next.count;
            else stats.unobserved+=next.count;
        }
        stats.peakRows=std::max(stats.peakRows,uint64_t(s.column?s.column->count():s.count));
    }
    bool fresh(const Route& p,uint64_t seen,std::span<const StudioPort> local)const{
        const auto& stream=plan.streams[p.channel];
        if(stream.service!=absent){
            check(stream.service<local.size(),"Missing borrowed port");
            return local[stream.service].read.count!=0;
        }
        auto& source=channels[p.channel];
        if(source.column)return seen!=source.column->revision();
        return seen!=source.sequence&&(source.count||stream.type->kind==STUDIO_RESOURCE);
    }
};
Exchange::Exchange(const Catalog& plan,entities::Registry& db):data(std::make_unique<State>(plan,db)){}
Exchange::~Exchange()=default;
const BusStats& Exchange::stats()const{return data->stats;}
StudioRows Exchange::read(uint32_t id)const{
    auto& stream=data->plan.streams.at(id);
    check(stream.service==absent,"Borrowed host port has no retained data");
    auto rows=data->rows(id);
    if(!stream.required())rows.count=0; // never expose counts without a payload
    return rows;
}
StudioSharedSlice Exchange::device(uint32_t id)const{
    const auto& device=data->channels.at(id).device;
    return device?device->current:StudioSharedSlice{};
}
StudioRows Exchange::latest(uint32_t id)const{
    auto result=read(id);
    const auto& s=data->channels[id];
    if(!s.dirty&&s.latest&&!s.column)result.count=s.latest;
    return result;
}
uint64_t Exchange::consumed(uint32_t id)const{return data->channels.at(id).consumed;}
StudioRows Exchange::changes(uint32_t id)const{
    check(data->plan.streams.at(id).changes,"Unobserved component changes");
    return data->rows(id,true);
}
bool Exchange::post(uint32_t id,const StudioRows& next,uint32_t flags){
    auto& d=*data;
    if(id>=d.channels.size()||d.plan.streams[id].service!=absent||d.prepared!=absent||
       (d.plan.streams[id].writers&&d.plan.streams[id].type->kind==STUDIO_RESOURCE))
        return d.reject();
    if(!d.valid(id,next,flags))return false;
    d.apply(id,next,flags);
    return true;
}
bool Exchange::changed(uint32_t system,std::span<const StudioPort> local)const{
    auto& d=*data;
    auto& spec=d.plan.systems.at(system);
    auto& seen=d.lanes[system].seen;
    for(size_t i=0;i<spec.ports.size();++i)if((spec.ports[i].access&STUDIO_WATCH)&&
       d.fresh(spec.ports[i],seen[i],local))return true;
    return false;
}
StudioPort* Exchange::prepare(uint32_t system,std::span<const StudioPort> local){
    auto& d=*data;
    check(d.prepared==absent&&d.db.world()==d.world,"Reentrant or stale system batch");
    auto& spec=d.plan.systems.at(system);
    auto& lane=d.lanes[system];
    for(size_t i=0;i<spec.ports.size();++i){
        const auto route=spec.ports[i];
        const auto id=route.channel;
        auto& stream=d.plan.streams[id];
        auto& out=lane.io[i];
        if(stream.service!=absent){
            check(stream.service<local.size(),"Missing borrowed port");
            out=local[stream.service];
            continue;
        }
        auto& s=d.channels[id];
        if(route.access&STUDIO_READ){
            out.read=d.rows(id);
            if((route.access&STUDIO_WATCH)&&s.column)out.changes=d.rows(id,true);
            lane.seen[i]=out.read.sequence;
        }
        if(route.access&STUDIO_WRITE){
            auto& scratch=s.scratch;
            if(s.touched&&scratch.tags())std::fill_n(scratch.tags(),s.touched,StudioMark{});
            s.touched=0;
            out.write={scratch.at(),scratch.tags(),0,s.limit};
            if(s.device){
                s.device->write={{},s.device->leases.data()};
                out.write.device=&s.device->write;
            }
        }
    }
    ++d.stats.dispatches;
    d.prepared=system;
    return lane.io.data();
}
bool Exchange::commit(uint32_t system,std::span<StudioPort> local){
    auto& d=*data;
    auto& spec=d.plan.systems.at(system);
    check(d.prepared==system,"No matching system batch");
    // Failure of an early port can leave dirty marks in later ports that
    // another writer is about to borrow. Invalidate the entire reservation.
    auto rejected=[&]{cancel(system);return d.reject();};
    auto input=[](const StudioWrite& out,uint32_t stride){
        return StudioRows{out.data,out.marks,nullptr,out.count,stride,0,out.timestampNs};
    };
    auto& lane=d.lanes[system];
    // Validate all proposed writes before changing any persistent row.
    for(size_t i=0;i<spec.ports.size();++i){
        const auto route=spec.ports[i];
        auto& out=lane.io[i].write;
        if(!(route.access&STUDIO_WRITE)){
            if(out.count||out.flags||out.data||out.marks||out.device)return rejected();
            continue;
        }
        auto& stream=d.plan.streams[route.channel];
        auto& c=*stream.type;
        if(stream.service!=absent){
            if(stream.service>=local.size())return rejected();
            auto& expected=local[stream.service].write;
            if(expected.data!=out.data||expected.marks!=out.marks||out.flags||out.device||
               out.capacity!=expected.capacity||out.count>expected.capacity)return rejected();
        }else{
            auto& s=d.channels[route.channel];
            s.touched=std::min(out.count,c.capacity);
            if(out.data!=s.scratch.at()||out.marks!=s.scratch.tags()||
               out.device!=(s.device?&s.device->write:nullptr)||
               (s.device&&s.device->write.receipts!=s.device->leases.data())||
               out.capacity!=s.limit)return rejected();
            if(!d.valid(route.channel,input(out,c.stride),out.flags)){
                cancel(system);
                return false;
            }
        }
    }
    d.prepared=absent;
    for(size_t i=0;i<spec.ports.size();++i){
        const auto route=spec.ports[i];
        auto& stream=d.plan.streams[route.channel];
        if((route.access&STUDIO_WATCH)&&(stream.type->flags&STUDIO_ACCEPT)){
            auto& input=d.channels[route.channel];
            if(input.count)input.consumed=input.sequence;
        }
        if(!(route.access&STUDIO_WRITE))continue;
        const auto& out=lane.io[i].write;
        if(stream.service!=absent)local[stream.service].write.count=out.count;
        else d.apply(route.channel,input(out,stream.type->stride),out.flags);
    }
    return true;
}
void Exchange::cancel(uint32_t system){
    auto& d=*data;
    check(d.prepared==system,"No matching system batch");
    d.prepared=absent;
    for(const auto& route:d.plan.systems[system].ports)if(route.access&STUDIO_WRITE){
        auto& s=d.channels[route.channel];
        s.touched=uint32_t(s.scratch.marks.size());
    }
}
bool Exchange::subscribe(EventSet&& next,const void* owner)noexcept{
    auto& d=*data;
    if(d.prepared!=absent||!d.touched.empty()||(next&&next->owner.lock().get()!=owner))return false;
    if(d.events){
        for(auto& writer:d.events->privateWriters)if(d.channels[writer.id].count)return false;
        // Release only our own private write targets. Ordinary readers and
        // telemetry keep their current values, sequence and latest batch.
        for(auto& writer:d.events->privateWriters){
            auto& c=d.channels[writer.id];
            c.scratch={};
            c.limit=c.touched=0;
        }
        d.stats.reservedBytes-=d.events->bytes;
    }
    d.events=std::move(next);
    if(d.events){
        for(auto& writer:d.events->privateWriters){
            auto& c=d.channels[writer.id];
            c.scratch=std::move(writer.scratch);
            c.limit=d.plan.streams[writer.id].type->capacity;
        }
        d.stats.reservedBytes+=d.events->bytes;
    }
    return true;
}
void Exchange::inherit(Exchange& previous)noexcept{
    auto& old=*previous.data;
    if(!old.events)return;
    auto& d=*data;
    d.events=std::move(old.events);
    d.events->frame.reset();
    for(auto& writer:d.events->privateWriters){
        auto& from=old.channels[writer.id];
        auto& to=d.channels[writer.id];
        to.scratch=std::move(from.scratch);
        to.limit=from.limit;
        // Clear any dirty marks before a new writer sees the storage. No
        // pending count, entity, or sequence from the old bus is delivered.
        to.touched=old.prepared==absent?from.touched:to.limit;
    }
    d.stats.reservedBytes+=d.events->bytes;
}
std::span<const uint32_t> Exchange::pulses(uint64_t frame)const noexcept{
    if(auto& events=data->events;events&&events->frame==frame)return events->counts;
    return {};
}
void Exchange::end(uint64_t frame){
    end();
    if(auto& events=data->events)events->frame=frame;
}
void Exchange::end(){
    auto& d=*data;
    check(d.prepared==absent,"System batch still open");
    if(auto& events=d.events){
        // Sample current committed rows before clearing them. latest() is
        // deliberately not used: it survives a dispatch with no new rows.
        for(size_t i=0;i<events->ids.size();++i){
            auto& c=d.channels[events->ids[i]];
            events->counts[i]=c.count;
            if(!c.dirty)c.count=0; // only retained events enter the touched list
        }
        events->frame.reset();
    }
    for(auto id:d.touched){
        auto& s=d.channels[id];
        s.latest=s.count;s.count=0;s.dirty=false;
    }
    d.touched.clear();
}
} // namespace studio::native
