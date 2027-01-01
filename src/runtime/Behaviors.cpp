#include "Behaviors.hpp"
#include "contracts/Values.hpp"
#include "contracts/generated/Bindings.hpp"
#include "contracts/generated/Outputs.hpp"
#include "entities/Scene.hpp"
#include "entities/Registry.hpp"
#include "World.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace studio {
bool Behaviors::Rule::matches(const Event& e)const noexcept {
    return (!marker||*marker==e.value)&&(!owner||*owner==e.owner)&&
        (!left||*left==e.leftHand)&&(!cancelled||*cancelled==e.cancelled)&&
        e.at+1.e-9>=from&&e.at+1.e-9<until;
}

void Behaviors::reset(uint64_t token,uint64_t activeEpoch,double seek) noexcept {
    world=token;
    epoch=activeEpoch;
    start=seek;
    lastSequence=0;
    shutter=false;
    status={};
    for(auto& lane:lanes)for(auto& cell:lane)cell.enabled=false;
}

Behaviors::Receipt Behaviors::receive(uint64_t token,uint64_t sequence,const Event& event) noexcept {
    ++status.received;
    auto finish=[&](Result reason,uint32_t applied=0){
        if(applied)status.applied+=applied;
        else if(reason==Result::Unmatched||reason==Result::BeforeStart)++status.ignored;
        else ++status.rejected;
        status.last={reason,sequence,event.tick,applied,applied?event.firstInputTick:0};
        return status.last;
    };
    if(!world||token!=world)return finish(Result::StaleWorld);
    if(event.epoch!=epoch)return finish(Result::StaleEpoch);
    if(sequence<=lastSequence)return finish(Result::Replay);
    const auto index=static_cast<size_t>(event.type);
    if(index>=rules.size()||!std::isfinite(event.at)||event.at<0||
       static_cast<size_t>(event.owner)>=std::size(ownerNames)||
       (event.type==EventType::Marker&&event.value>=markerCount)||
       (event.cancelled&&event.type!=EventType::Release)||
       (event.leftHand&&event.type!=EventType::Ownership)||
       (event.firstInputTick&&event.firstInputTick<event.tick))return finish(Result::Invalid);
    lastSequence=sequence;
    uint32_t applied=0;
    bool skipped=false;
    for(const auto& rule:rules[index]){
        if(!rule.matches(event))continue;
        for(auto i=rule.begin;i<rule.end;++i){
            const auto& a=actions[i];
            if(a.op==wire::BehaviorOp::Capture){
                // Seek reconstructs persistent properties but never queues
                // one-shot captures that predate the requested interval.
                if(event.at+1.e-9<start){skipped=true;continue;}
                shutter=true;
            }else{
                auto& cell=lanes[a.lane][a.index];
                cell.enabled=a.op!=wire::BehaviorOp::Restore;
                cell.value=a.value;
            }
            ++applied;
        }
    }
    return finish(applied?Result::Applied:skipped?Result::BeforeStart:Result::Unmatched,applied);
}

std::unique_ptr<Behaviors> Behaviors::compile(const Program& program,const Sequence& sequence,
                                               entities::Scene& scene,const Evaluation& base) {
    const auto* model=program.behaviors();
    if(!model)return {};
    auto system=std::unique_ptr<Behaviors>(new Behaviors);
    auto& host=scene.registry();
    system->markerCount=uint32_t(sequence.markers.size());
    system->lanes.resize(scene.actorCount());
    host.emplace<PropertyReceiver>(scene.stage(),0u);
    host.emplace<CaptureReceiver>(scene.stage());
    for(uint32_t i=0;i<scene.actorCount();++i)
        host.emplace<PropertyReceiver>(scene.performer(i),i);
    uint32_t ordinal=0;
    for(const auto& item:model->rules){
        const auto& when=item.when;
        const auto context="behaviors/rules/"+std::to_string(ordinal++);
        Rule r;
        r.from=when.from.value_or(0);
        r.until=when.until.value_or(std::numeric_limits<double>::infinity());
        r.owner=when.owner;
        r.left=when.left;
        r.cancelled=when.cancelled;
        ensure(r.until>r.from,context+" invalid interval");
        ensure(!r.owner||*r.owner!=Owner::Auto,context+" auto cannot be an event source");
        ensure(!r.left||when.event==EventType::Ownership,context+" hand filter needs ownership");
        ensure(!r.cancelled||when.event==EventType::Release,context+" cancellation filter needs release");
        if(when.marker){
            auto iter=std::ranges::find(sequence.markers,*when.marker,&Marker::name);
            ensure(when.event==EventType::Marker&&iter!=sequence.markers.end(),context+" invalid marker");
            r.marker=uint32_t(iter-sequence.markers.begin());
        }
        system->needsHost|=when.event!=EventType::Marker&&when.event!=EventType::Ownership;
        r.begin=uint32_t(system->actions.size());
        for(const auto& action:item.actions){
            const auto path=context+"/actions/"+std::to_string(system->actions.size()-r.begin);
            auto& out=system->actions.emplace_back();
            std::visit([&](const auto& a){
                out.op=a.op;
                if constexpr(requires{a.target;}){
                    const auto* field=contract::find(static_cast<contract::PropertyId>(a.target.property));
                    ensure(field!=nullptr,path+" invalid property ID");
                    ensure(field->slot!=contract::Slot::ContactPressure||base.scene.world->pressure.has_value(),
                           path+" contact.pressure requires a pressure-enabled hand");
                    ensure(!a.target.actor||field->role,path+" unexpected actor on stage property");
                    const auto h=field->role?scene.actor(a.target.actor.value_or("$lead")):scene.stage();
                    const auto* receiver=host.get<PropertyReceiver>(h);
                    ensure(receiver!=nullptr,path+" unknown property receiver");
                    out.lane=receiver->lane;
                    system->controlsRoles|=out.lane!=0;
                    auto& lane=system->lanes.at(out.lane);
                    auto cell=std::ranges::find(lane,field->slot,&PropertyOverride::slot);
                    out.index=uint32_t(cell-lane.begin());
                    if(cell==lane.end()){
                        auto& entry=lane.emplace_back();
                        entry.slot=field->slot;
                        entry.restore=!field->role&&!program.targets(field->id);
                        if(entry.restore)entry.fallback=contract::read(field->slot,base).value();
                    }
                    if constexpr(requires{a.value;}){
                        std::optional<glm::vec4> value;
                        if constexpr(std::is_same_v<std::remove_cvref_t<decltype(a.value)>,bool>)
                            value=contract::booleanValue(*field,a.value);
                        else if constexpr(requires{a.value.data();})
                            value=contract::numberValue(*field,a.value);
                        else value=contract::numberValue(*field,std::array{a.value});
                        ensure(bool(value),path+" value does not match "+std::string(field->name));
                        out.value=*value;
                    }
                }else{
                    const auto* receiver=host.get<CaptureReceiver>(scene.stage());
                    ensure(receiver&&receiver->available,path+" missing capture receiver");
                }
            },action.value);
        }
        r.end=uint32_t(system->actions.size());
        system->rules[static_cast<size_t>(when.event)].push_back(r);
    }
    return system;
}
} // namespace studio
