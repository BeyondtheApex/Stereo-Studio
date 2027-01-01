#include "Events.hpp"
#include <algorithm>
#include <stdexcept>

namespace studio::bridge {
Events::Events(runtime::Host& h,render::Session& s):host(h),session(s),previous(h.version()){
    auto next=resolve(s.events());
    pending.reserve(next.size());
    reconnect(std::move(next));
}
void Events::validate()const{
    auto v=host.version();
    if(v.world!=previous.world||v.generation!=previous.generation||session.installation()!=installation)
        throw std::invalid_argument("Stale world or renderer event subscription");
}
std::vector<Events::Binding> Events::resolve(std::span<const std::string> names)const{
    auto channels=host.events();
    std::vector<Binding> next;
    next.reserve(names.size());
    for(auto& name:names){
        auto it=std::ranges::find(channels,name);
        if(it==channels.end())throw std::invalid_argument("Missing Runtime subscription "+name);
        auto channel=uint32_t(it-channels.begin());
        auto before=std::ranges::find(bindings,channel,&Binding::channel);
        next.push_back(before==bindings.end()?Binding{channel}:*before);
    }
    for(auto& old:bindings)if(old.count&&std::ranges::find(next,old.channel,&Binding::channel)==next.end())
        throw std::invalid_argument("Cannot remove a pending event subscription");
    return next;
}
void Events::reconnect(std::vector<Binding> next){
    installation=session.installation();
    for(uint32_t i=0;i<next.size();++i)next[i].target={installation,i};
    bindings=std::move(next);
}
void Events::replace(const render::Session::Prepared& candidate){
    validate();
    auto next=resolve(candidate.events());
    pending.reserve(next.size());
    session.replace(candidate);
    reconnect(std::move(next));
}
bool Events::observe(const runtime::Step& step){
    validate();
    if(step.version!=host.version()||step.events.size()!=host.events().size())
        throw std::invalid_argument("Event batch does not identify the active step");
    if(step.version.sequence==previous.sequence)return false;
    if(step.version.sequence!=previous.sequence+1)throw std::invalid_argument("Missed Runtime event step");
    for(auto& item:bindings)
        if(item.count>UINT64_MAX-step.events[item.channel])throw std::overflow_error("Event count exhausted");
    for(auto& item:bindings)if(auto n=step.events[item.channel]){
        item.count+=n;
        item.sequence=step.version.sequence;
    }
    previous=step.version;
    return true;
}
std::span<const render::Decision> Events::advance(render::Pulse pulse){
    validate();
    if(!pulse.events.empty()||pulse.sample.origin!=previous.world||pulse.sample.epoch!=previous.generation||
       previous!=host.version())throw std::invalid_argument("Inconsistent presentation or unobserved event batch");
    pending.clear();
    for(auto& item:bindings)if(item.count)pending.push_back({item.target,item.sequence});
    pulse.events=pending;
    auto result=session.advance(pulse);
    delivered+=pending.size();
    for(auto& item:bindings)if(item.count){
        merged+=item.count-1;
        item.count=0;
    }
    return result;
}
}
