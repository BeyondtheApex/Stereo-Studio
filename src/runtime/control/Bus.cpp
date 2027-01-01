#include "Bus.hpp"
#include "contracts/generated/Native.hpp"
#include "../resources/SharedSlots.hpp"
#include "../native/Runtime.hpp"
#include <algorithm>
#include <bit>
#include <cstring>
#include <stdexcept>

namespace studio::control {
namespace {
constexpr uint64_t exact=(uint64_t{1}<<53)-1;
constexpr size_t extent=sizeof(wire::RuntimeParcel::words);
static_assert(std::endian::native==std::endian::little);
Time counter(uint64_t n)noexcept{return Time(std::min(exact,n));}
wire::RuntimePortKind kind(uint32_t type){
    switch(type){
    case STUDIO_COMPONENT:return wire::RuntimePortKind::Component;
    case STUDIO_EVENT:return wire::RuntimePortKind::Event;
    case STUDIO_COMMAND:return wire::RuntimePortKind::Command;
    case STUDIO_RESOURCE:return wire::RuntimePortKind::Resource;
    default:throw std::logic_error("Invalid compiled channel");
    }
}
}
Bus::Bus(native::Runtime& host):owner(&host){
    const auto& plan=host.catalog();
    descriptions.reserve(plan.exposed.size());
    for(auto id:plan.exposed){
        auto& type=*plan.streams[id].type;
        auto& out=descriptions.emplace_back();
        out.port=uint32_t(descriptions.size());
        std::copy_n(type.name,std::strlen(type.name),out.name.begin());
        std::copy_n(type.format,std::strlen(type.format),out.format.begin());
        out.kind=kind(type.kind);out.stride=type.stride;out.capacity=type.capacity;
        if(type.device&&(type.flags&STUDIO_EXPOSE))out.deviceSlots=type.device->slots;
        out.writable=type.flags&STUDIO_ACCEPT;
        out.readable=!type.device&&bool(type.flags&STUDIO_EXPOSE)&&type.stride<=extent;
    }
}
void Bus::telemetry(wire::RuntimeStatus& status)const{
    auto& plan=owner->catalog();
    auto& s=owner->exchange().stats();
    status.bus=wire::RuntimeBus{counter(owner->world()),uint32_t(plan.systems.size()),uint32_t(plan.exposed.size()),
        pending,counter(delivered),counter(refused),counter(s.events),counter(s.commands),counter(s.mutations),
        counter(s.resources),counter(s.overflow+s.unobserved),counter(s.copiedBytes),counter(s.reservedBytes)};
}
Result Bus::inspect(const Command& command,Reply& reply,bool locked)const{
    auto& plan=owner->catalog();
    if(!command.port||!*command.port||*command.port>plan.exposed.size())return Result::Invalid;
    auto id=plan.exposed[*command.port-1];
    auto& c=*plan.streams[id].type;
    auto rows=owner->exchange().latest(id);
    const auto& d=descriptions[*command.port-1];
    if(command.row&&(!d.readable||*command.row>=rows.count))return d.readable?Result::Stale:Result::Disabled;
    if(command.slot&&(!d.deviceSlots||*command.slot>=*d.deviceSlots))
        return d.deviceSlots?Result::Stale:Result::Disabled;
    auto& out=reply.port.emplace(d);
    if(command.slot){
        out.slot=command.slot;
        const auto& source=plan.streams[id].leases->data()[*command.slot];
        if(!native::unpack(source,out.lease.emplace()))throw std::logic_error("Invalid shared receipt");
    }
    if(locked)out.writable=false;
    if(c.flags&STUDIO_EXPOSE){
        out.count=rows.count;out.sequence=counter(rows.sequence);out.timeUs=rows.timestampNs/1000;
    }
    if(command.row){
        auto i=*command.row;
        out.row=i;
        auto& value=out.value.emplace();
        std::memcpy(value.words.data(),static_cast<const std::byte*>(rows.data)+size_t(i)*c.stride,c.stride);
        StudioEntity entity{};
        if(rows.entities)entity=rows.entities[i];
        if(rows.marks){
            entity=rows.marks[i].target;
            auto correlation=rows.marks[i].correlation;
            if(correlation&&correlation<=exact)out.correlation=Time(correlation);
        }
        if(entity)value.entity=std::array{uint32_t(entity.key),uint32_t(entity.key>>32)};
    }
    return Result::Snapshot;
}
void Bus::reject(Item& item,Result status)noexcept{
    ++refused;
    item.result=status;
}
Result Bus::receipt(uint64_t connection,uint64_t epoch,Time ticket,
                    std::optional<wire::RuntimeReceipt>& reply)const noexcept{
    reply.reset();
    const auto& item=tickets[uint64_t(ticket)%tickets.size()];
    if(ticket<=0||item.connection!=connection||item.epoch!=epoch||item.receipt.ticket!=ticket)
        return Result::Stale;
    reply=item.receipt;
    return item.result;
}
Result Bus::accept(const Request& incoming,Reply& result,bool locked){
    const auto& c=incoming.command;
    if(!validArguments(c)||!c.epoch||*c.epoch<=0)return Result::Invalid;
    if(!incoming.connection||result.epoch!=*c.epoch)return Result::Stale;
    if(c.op==Op::Receipt)return receipt(incoming.connection,uint64_t(*c.epoch),*c.ticket,result.receipt);
    if(c.op!=Op::Send)return inspect(c,result,locked);
    if(locked)return Result::Disabled;
    const auto sample=c.sampleUs.value_or(incoming.receivedUs);
    if(!*c.ttlMs||sample<0||uint64_t(sample)>exact||sample>result.clockUs)return Result::Invalid;
    const auto until=sample+Time(*c.ttlMs)*1000;
    if(until<=result.clockUs)return Result::Expired;
    auto& catalog=owner->catalog();
    if(!*c.port||*c.port>catalog.exposed.size())return Result::Invalid;
    auto& type=*catalog.streams[catalog.exposed[*c.port-1]].type;
    if(!(type.flags&STUDIO_ACCEPT)||type.stride>extent)return Result::Disabled;
    auto bytes=std::as_bytes(std::span(c.value->words));
    if(std::ranges::any_of(bytes.subspan(type.stride),[](auto b){return b!=std::byte{};}))
        return Result::Invalid;
    if(pending==queued.size()||serial>=exact)return Result::Busy;
    auto index=uint32_t(++serial%tickets.size());
    auto& item=tickets[index];
    item={};
    item.connection=incoming.connection;item.epoch=uint64_t(*c.epoch);
    item.sample=sample;item.until=until;
    item.parcel=*c.value;
    item.receipt.ticket=Time(serial);item.receipt.port=*c.port;
    item.result=Result::Queued;
    queued[pending++]=index;
    result.receipt=item.receipt;
    return Result::Queued;
}
Result Bus::request(const Request& request,Reply& reply,bool locked)noexcept{
    try{return accept(request,reply,locked);}
    catch(...){return Result::Invalid;}
}
void Bus::expire(uint64_t connection,uint64_t epoch,Time clock){
    uint32_t left=0;
    for(uint32_t i=0;i<pending;++i){
        auto& item=tickets[queued[i]];
        if(item.connection!=connection||item.epoch!=epoch)reject(item,Result::Stale);
        else if(clock>=item.until)reject(item,Result::Expired);
        else queued[left++]=queued[i];
    }
    pending=left;
}
void Bus::begin(uint64_t connection,uint64_t epoch,Time clock){
    expire(connection,epoch,clock);
    if(!pending)return;
    auto& plan=owner->catalog();
    auto& exchange=owner->exchange();
    for(uint32_t i=0;i<pending;++i){
        auto& item=tickets[queued[i]];
        const auto index=plan.exposed[item.receipt.port-1];
        auto& type=*plan.streams[index].type;
        StudioMark mark{};
        if(auto& entity=item.parcel.entity)mark.target={owner->world(),uint64_t((*entity)[0])|(uint64_t((*entity)[1])<<32)};
        mark.correlation=uint64_t(item.receipt.ticket);
        const auto overflow=exchange.stats().overflow;
        if(exchange.post(index,{item.parcel.words.data(),&mark,nullptr,1,type.stride,0,item.sample*1000}))
            item.receipt.sequence=counter(exchange.read(index).sequence);
        else reject(item,exchange.stats().overflow!=overflow?Result::Busy:Result::Stale);
    }
}
void Bus::complete(uint64_t frame,uint64_t tick){
    if(!pending)return;
    auto& plan=owner->catalog();
    auto& exchange=owner->exchange();
    for(uint32_t i=0;i<pending;++i){
        auto& item=tickets[queued[i]];
        if(item.result!=Result::Queued)continue;
        auto id=plan.exposed[item.receipt.port-1];
        if(!item.receipt.sequence||exchange.consumed(id)<uint64_t(*item.receipt.sequence)){
            reject(item,Result::Disabled);continue;
        }
        item.receipt.frame=counter(frame);item.receipt.tick=counter(tick);
        item.result=Result::Applied;
        ++delivered;
    }
    pending=0;
}
} // namespace studio::control
