#include "Sequence.hpp"
#include "Behaviors.hpp"
#include "contracts/Vector.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include "contracts/Decode.hpp"
#include <set>
#include <cmath>
namespace studio {
namespace {
void parseShutter(Shutter& s,const wire::ShutterInput& j){
    s.open=j.openSeconds;s.close=j.closeSeconds;
    ensure(s.close-s.open>=1.e-6,"Invalid shutter interval");
    const auto n=j.samples;
    const auto* weights=j.curve?std::get_if<std::vector<double>>(&*j.curve):nullptr;
    const bool triangle=j.curve&&!weights&&std::get<wire::ShutterKind>(*j.curve)==wire::ShutterKind::Triangle;
    ensure(!weights||weights->size()==n,"Invalid shutter curve");
    double maximum=0;
    for(size_t i=0;i<n;++i){
        const double u=(i+.5)/n;
        double w=weights?(*weights)[i]:(triangle?1-std::abs(2*u-1):1);
        if(w>0)s.taps.push_back({std::lerp(s.open,s.close,u),w});
        maximum=std::max(maximum,w);
    }
    ensure(maximum>0,"Empty shutter curve");
    double total=0;
    for(auto& t:s.taps)total+=(t.weight/=maximum);
    for(auto& t:s.taps)t.weight/=total;
    std::erase_if(s.taps,[](auto& t){return float(t.weight)==0.f;});
}
void response(Response& s,const wire::SupportPlanInput& j){
    auto& q=s.defaults;
    s.enabled=true;
    q.mass=j.mass;q.weight=j.weight;
    q.recoveryHz=j.recoveryHz;q.dampingRatio=j.dampingRatio;q.allowStep=j.allowStep;
    if(j.inertia)q.inertia=vectorOf(*j.inertia);
    s.coupling=j.coupling;s.holdMass=j.holdMass;
    if(j.reaction){
        if(auto* mode=std::get_if<wire::SupportMode>(&*j.reaction)){
            if(*mode==wire::SupportMode::HandDrive)s.reaction=Response::HandDrive;
            else if(*mode==wire::SupportMode::Grip)s.reaction=Response::Grip;
        }else{
            s.actuators=std::get<wire::SupportDrives>(*j.reaction).drives;
            std::set<std::string_view> names;
            for(const auto& name:s.actuators)
                ensure(name.size()<=96&&names.insert(name).second,"Expected unique support drives");
            s.reaction=Response::BodyDrives;
        }
    }
    ensure(s.reaction==Response::Contact||!s.holdMass,"Measured reaction already includes payload");
    if(const auto& seat=j.seat){
        s.seated=seat->at;s.until=seat->until;
        ensure(s.until>s.seated,"Empty seated support interval");
        q.seat.position=vectorOf(seat->center);q.seat.halfExtents=vectorOf(seat->half);
        q.seat.yaw=seat->yaw;
    }
    if(!j.loads)return;
    for(const auto& l:*j.loads){
        ensure(s.loads.empty()||s.loads.back().at<=l.at,"Unordered body loads");
        auto& span=s.loads.emplace_back();
        span.at=l.at;
        auto& v=span.value;v.point=vectorOf(l.point);
        if(l.impulse){
            ensure(!l.duration&&!l.force&&!l.torque&&!l.carriedMass,"An impulse must be instantaneous");
            v.impulse=vectorOf(*l.impulse);
        }else{
            ensure(l.duration&&(l.force||l.torque||l.carriedMass),"Empty body load");
            span.length=*l.duration;
            if(l.force)v.force=vectorOf(*l.force);
            if(l.torque)v.torque=vectorOf(*l.torque);
            v.carriedMass=l.carriedMass.value_or(0);
        }
    }
}
}
AnimationClock AnimationClock::compile(const std::optional<std::vector<Key>>& keys,double seconds,std::optional<double> parent){
    AnimationClock result;
    result.duration=seconds;
    if(!keys)return result;
    using namespace wire::detail;
    decodeAt("time",[&]{
        result.map=*keys;
        double last=-1;
        for(size_t i=0;i<result.map.size();++i){
            auto& k=result.map[i];
            decodeAt(i,[&]{
                if((!i&&k.at!=0)||k.at<=last||(parent&&k.at>*parent))invalidField("at");
                if(k.animation>seconds+(parent?0.:.0001))invalidField("animation");
            });
            k.animation=std::min(k.animation,seconds);
            last=k.at;
        }
    });
    if(!parent)result.duration=result.map.back().at;
    return result;
}
devices::Take devices::Take::read(const wire::InputTake& source){
    Take out{source.rate,source.ticks};
    ensure(!source.observations.empty()&&source.observations.front().tick==0&&
           source.observations.front().at==0&&double(source.ticks)/source.rate<=3600,
           "Input take requires an initial observation");
    out.polls.reserve(source.observations.size());
    for(const auto& row:source.observations){
        ensure(row.tick<=source.ticks&&row.at<=double(row.tick)/source.rate+1.e-9&&
               (out.polls.empty()||(row.tick&&row.tick>=out.polls.back().tick&&
                                    row.at+1.e-9>=out.polls.back().value.desktop.timestamp)),
               "Inconsistent input take order");
        auto& poll=out.polls.emplace_back();
        poll.tick=row.tick;poll.cut=row.cut;
        auto& value=poll.value;
        auto bind=[&](HandIntent& intent,const std::optional<wire::RecordedControl>& src,bool desktop,bool released=false){
            if(!src)return;
            const auto& pose=*src;
            ensure(pose.at<=row.at+1.e-9&&
                   (desktop?(pose.owner==Owner::Desktop||pose.owner==Owner::Timeline):
                            (pose.owner==Owner::Controller||pose.owner==Owner::Unavailable))&&
                   (!(pose.pressed&&pose.cancelled)||released),"Invalid recorded input provider");
            intent.hand=pose.targeted;
            intent.position={pose.position[0],pose.position[1],pose.position[2]};
            intent.grip=pose.pressed;
            intent.cancelled=pose.cancelled;
            intent.source=pose.owner;
            intent.timestamp=pose.at;
            intent.weight=pose.weight;
            if(pose.rotation){
                const auto& q=*pose.rotation;
                intent.orientation=true;
                intent.rotation={q[3],q[0],q[1],q[2]};
                ensure(std::abs(glm::dot(intent.rotation,intent.rotation)-1.f)<.001f,"Recorded input rotation");
            }
            if(pose.origin)intent.origin=*pose.origin;
        };
        bind(value.desktop,row.desktop,true);
        bind(value.controller,row.right,false,row.controllerRelease);
        bind(value.left,row.left,false);
        value.desktop.timestamp=row.at;
        value.desktopRelease=row.desktopRelease;
        value.controllerRelease=row.controllerRelease;
        ensure(bool(row.lease)==bool(row.validUntil)&&(!row.lease||
               (*row.lease>0&&*row.validUntil>row.at&&value.controller.hand)),
               "Invalid recorded input lease");
        value.lease=uint64_t(row.lease.value_or(0));
        value.validUntil=row.validUntil.value_or(0);
    }
    return out;
}

Sequence Sequence::read(const Program& p){
    const auto seconds=p.declaredDuration();
    const auto* input=p.sequenceInput();
    if(!input){Sequence seq;seq.duration=seconds;return seq;}
    const auto& j=*input;
    Sequence seq{AnimationClock::compile(j.time,seconds)};
    if(j.inputTake)seq.controls.take=devices::Take::read(*j.inputTake);
    using Channel=devices::IntentPlan::Channel;
    auto loadChannel=[&](const auto& in,Channel& channel,bool left){
        channel.linear=in.sampling==wire::InputSampling::Linear;
        if(in.replay)for(const auto& k:*in.replay){
            ensure(channel.replay.empty()||k.at>channel.replay.back().at,"Unordered sequence timestamps");
            Channel::Sample sample;
            sample.hand=true;sample.source=Owner::Replay;sample.at=k.at;
            sample.timestamp=k.recordedAt.value_or(k.at);
            sample.position=vectorOf(k.position);sample.grip=k.grip;
            sample.weight=k.weight;sample.cancelled=k.cancelled;
            ensure(!sample.cancelled||!sample.grip,"Cancelled hands cannot hold");
            if(k.rotation){
                auto q=vectorOf(*k.rotation);
                ensure(std::abs(glm::length(q)-1.f)<.001f,"Unnormalized replay quaternion");
                // Preserve unit quaternions emitted by a previous recording.
                // Re-normalizing an already rounded float can change its low bit.
                sample.rotation=glm::quat(q.w,q.x,q.y,q.z);
                if(std::abs(glm::dot(q,q)-1.f)>5.e-7f)sample.rotation=glm::normalize(sample.rotation);
                sample.orientation=true;
            }
            channel.replay.push_back(sample);
        }
        if(in.ownership)for(const auto& lease:*in.ownership){
            const auto at=lease.at;
            const auto until=lease.until;
            const auto owner=lease.owner;
            ensure(until>at&&(channel.leases.empty()||at>=channel.leases.back().until),"Conflicting control intervals");
            ensure(!left||owner!=Owner::Desktop,"Desktop input only supplies the right target");
            ensure(owner!=Owner::Replay||!channel.replay.empty(),"Missing controller recording");
            channel.leases.push_back({at,until,owner});
        }
        // Merge lease boundaries and the first replay sample with authored markers.
        // An interval shorter than a fixed step is still observable, without
        // manufacturing a physics step or moving either of the display clocks.
        for(auto& k:channel.leases){seq.controls.transitions.push_back(k.at);seq.controls.transitions.push_back(k.until);}
        if(!channel.replay.empty())seq.controls.transitions.push_back(channel.replay.front().at);
    };
    loadChannel(j,seq.controls.right,false);
    if(j.left)loadChannel(*j.left,seq.controls.left,true);
    std::ranges::sort(seq.controls.transitions);
    seq.controls.transitions.erase(std::unique(seq.controls.transitions.begin(),seq.controls.transitions.end()),seq.controls.transitions.end());
    if(j.markers){
        using namespace wire::detail;
        seq.markers=*j.markers;
        decodeAt("markers",[&]{
            std::set<std::string_view> names;
            double last=-1;
            for(size_t i=0;i<seq.markers.size();++i){
                const auto& k=seq.markers[i];
                decodeAt(i,[&]{
                    if(k.at<last||k.at>seq.duration+.00001)invalidField("at");
                    if(!names.insert(k.name).second)invalidField("name");
                });
                last=k.at;
            }
        });
    }
    if(j.pulses)for(const auto& r:*j.pulses){
        auto& q=seq.pulses.emplace_back();
        if(r.hand==wire::HandSide::Left)q.side=ControllerSide::Left;
        q.amplitude=r.amplitude;q.seconds=r.seconds;q.hz=r.hz;q.on=r.on;
        if(q.on==EventType::Marker){
            ensure(r.marker.has_value(),"Missing feedback marker");
            auto marker=std::ranges::find(seq.markers,*r.marker,&Marker::name);
            ensure(marker!=seq.markers.end(),"Missing feedback marker");
            q.marker=uint32_t(marker-seq.markers.begin());
        }else ensure(!r.marker&&(q.on==EventType::Grab||q.on==EventType::Release||
                     q.on==EventType::Touch||q.on==EventType::Step||q.on==EventType::Recover),"Invalid feedback trigger");
    }
    if(j.shutter)parseShutter(seq.shutter,*j.shutter);
    if(j.support)response(seq.support,*j.support);
    if(j.photoHz)seq.photoHz=*j.photoHz;
    return seq;
}
double AnimationClock::animation(double when)const noexcept{
    if(map.empty())return std::clamp(when,0.,duration);
    auto next=std::ranges::upper_bound(map,when,{},&Key::at);
    if(next==map.begin())return next->animation;
    const auto& a=next[-1];if(next==map.end())return a.animation;
    return std::lerp(a.animation,next->animation,(when-a.at)/(next->at-a.at));
}
std::pair<double,double> AnimationClock::range(double begin,double end)const noexcept{
    if(begin>end)std::swap(begin,end);
    double lo=animation(begin),hi=animation(end);
    if(lo>hi)std::swap(lo,hi);
    if(!map.empty()){
        auto next=std::ranges::upper_bound(map,begin,{},&Key::at);
        while(next!=map.end()&&next->at<end){
            lo=std::min(lo,next->animation);hi=std::max(hi,next->animation);++next;
        }
    }
    return {lo,hi};
}
void Signals::push(Event e){
    // The diagnostic buffer is allowed to overflow. Never drop commands.
    if(behaviors){
        e.serial=++serial;
        e.firstInputTick=firstInputTick;
        const auto receipt=behaviors->observe(e.serial,e);
        e.result=receipt.status;
        e.applied=receipt.applied;
    }
    if(count<items.size())items[count++]=e;
    else ++missed;
}
void Signals::ownership(Owner source,uint64_t epoch,uint64_t tick,double when,bool leftHand){
    auto& past=leftHand?lastLeft:last;
    if(source==past)return;
    if(!leftHand||source!=Owner::Timeline||past!=Owner::Auto)
        push({EventType::Ownership,tick,epoch,when,0,source,leftHand});
    past=source;
}
void Signals::observe(const PhysicsState& state,uint64_t epoch,uint64_t tick,double when,Owner source,bool stepped,bool cancelled){
    auto emit=[&](EventType kind,uint32_t value=0){push({kind,tick,epoch,when,value,source});};
    ownership(source,epoch,tick,when);
    if(!stepped||!state.contacts.sampled)return;
    if(wasValid!=state.contacts.valid){
        wasValid=state.contacts.valid;emit(wasValid?EventType::Restored:EventType::Unknown);
    }
    if(state.justReleased)push({EventType::Release,tick,epoch,when,held,source,false,cancelled});
    if(state.justGrabbed)emit(EventType::Grab,state.grabbedId);
    held=state.grabbed?state.grabbedId:noBody;
    if(state.contacts.entered)emit(EventType::Touch,state.contacts.bodyId);
    if(state.contacts.exited)emit(EventType::Separate);
}
void Signals::cross(const Sequence& seq,InputWindow inputs,double when,uint64_t epoch,
                    double rate,bool& cut,bool& capture,double start){
    while(nextTransition<seq.controls.transitions.size()||nextMarker<seq.markers.size()){
        bool marker=nextMarker<seq.markers.size() && (nextTransition==seq.controls.transitions.size()
                    ||seq.markers[nextMarker].at<seq.controls.transitions[nextTransition]);
        double at=marker?seq.markers[nextMarker].at:seq.controls.transitions[nextTransition];
        if(at>when+1.e-9)break;
        auto tick=timeTick(at,rate);
        const auto& observed=inputs.at(at);
        ownership(seq.controls.owner(at,observed),epoch,tick,at);
        ownership(seq.controls.owner(at,observed,true),epoch,tick,at,true);
        if(!marker){++nextTransition;continue;}
        auto& cue=seq.markers[nextMarker];
        cut|=cue.cut;capture|=cue.capture&&at+1.e-9>=start;
        push({EventType::Marker,tick,epoch,cue.at,uint32_t(nextMarker),last});
        ++nextMarker;
    }
}
} // namespace studio
