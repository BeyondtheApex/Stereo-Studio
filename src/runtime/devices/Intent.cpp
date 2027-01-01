#include "Intent.hpp"
#include <cmath>
#include <limits>

namespace studio::devices {
namespace {
struct Choice {
    Owner source;
    const HandIntent* current{};
    const IntentPlan::Channel::Sample* from{};
    const IntentPlan::Channel::Sample* to{};
};
Choice choose(const IntentPlan::Channel& channel,double when,const Inputs& inputs,bool left){
    const auto& live=left?inputs.left:inputs.controller;
    // A sub-nanosecond tolerance keeps decimal lease boundaries identical
    // under rational sample clocks and accumulated clocks.
    const double boundary=when+1.e-9;
    Owner who=Owner::Auto;
    double leaseEnd=std::numeric_limits<double>::infinity();
    const auto next=std::ranges::upper_bound(channel.leases,boundary,{},&IntentPlan::Lease::at);
    if(next!=channel.leases.begin()&&boundary<next[-1].until){
        who=next[-1].source;
        leaseEnd=next[-1].until;
    }
    const bool available=live.hand&&(left||inputs.eligible(when));
    if(who==Owner::Auto)
        who=available?Owner::Controller:(!left&&inputs.desktop.hand)?Owner::Desktop:Owner::Timeline;
    if(who==Owner::Desktop&&inputs.desktop.hand)return {who,&inputs.desktop};
    if(who==Owner::Controller&&available)return {live.source,&live};
    if(who==Owner::Replay){
        const auto end=std::ranges::upper_bound(channel.replay,boundary,{},&IntentPlan::Channel::Sample::at);
        if(end!=channel.replay.begin()){
            const auto& lower=end[-1];
            const bool blend=channel.linear&&end!=channel.replay.end()&&end->at<=leaseEnd&&
                             !lower.cancelled&&!end->cancelled;
            return {lower.source,&lower,&lower,blend?&*end:nullptr};
        }
    }
    return {who==Owner::Timeline?who:Owner::Unavailable};
}
} // namespace

Owner IntentPlan::owner(double when,const Inputs& inputs,bool leftHand)const{
    return choose(leftHand?left:right,when,inputs,leftHand).source;
}

HandIntent IntentPlan::resolve(double when,const Inputs& inputs,Target authored,bool leftHand)const{
    const auto chosen=choose(leftHand?left:right,when,inputs,leftHand);
    if(!chosen.current){
        HandIntent value;
        value.source=chosen.source;
        value.position=authored.position;
        value.grip=!leftHand&&value.source==Owner::Timeline&&authored.grip;
        value.timestamp=when;
        return value;
    }
    HandIntent sample=*chosen.current;
    sample.source=chosen.source;
    // Only authored resampling blends poses. Buttons, ownership and
    // timestamps retain the latest observation at or before this instant.
    if(auto next=chosen.to){
        auto& from=*chosen.from;
        float u=float(std::clamp((when-from.at)/(next->at-from.at),0.,1.));
        sample.position=glm::mix(sample.position,next->position,u);
        sample.weight=std::lerp(sample.weight,next->weight,u);
        if(sample.orientation&&next->orientation)
            sample.rotation=glm::normalize(glm::slerp(sample.rotation,next->rotation,u));
    }
    return sample;
}

void IntentPlan::display(double when,uint64_t tick,const Inputs& live,Target authored,
                         HandIntent& rightHand,HandIntent& leftHand)const{
    // A take replaces motion only. View and exposure remain with their owner.
    const auto* recorded=take?take->at(tick):nullptr;
    const auto& selected=recorded?*recorded:live;
    rightHand=resolve(when,selected,authored);
    leftHand=resolve(when,selected,authored,true);
}
} // namespace studio::devices
