#include "Extensions.hpp"
#include "Observation.hpp"
#include "Receipts.hpp"
#include "contracts/generated/Native.hpp"
#include "runtime/FixedWorld.hpp"
#include <array>

namespace studio::devices {
namespace {
using namespace studio::native;
enum : uint32_t {SamplePort,EditPort,FixedPort,EventPort,Total};
constexpr std::array services{
    Service{&studio_control_sample,STUDIO_BEFORE,STUDIO_READ},
    Service{&studio_control_edits,STUDIO_BEFORE,STUDIO_WRITE},
    Service{&studio_fixed,STUDIO_AFTER,STUDIO_READ},
    Service{&studio_actions,STUDIO_AFTER,STUDIO_READ}
};
using Local=std::array<StudioPort,Total>;
static_assert(studio_actions.capacity==std::tuple_size_v<decltype(EventBatch::items)>);

StudioFixedView view(const FixedPublication& shown) noexcept{
    StudioFixedView out{};
    out.logical=pack(devices::publication(shown.version));
    out.raw=pack(devices::publication(shown.raw));
    out.tick=shown.tick;
    if(shown.solved.input.source){
        out.has_solved=1;
        out.solved=pack(devices::solved(shown.solved));
    }
    out.grasp=shown.contact.grasp;
    out.separation=shown.contact.separation;
    out.contactId=shown.contact.anchorId;
    return out;
}


// The host, never the callback, commits an entire control batch. This
// prevents partial updates and prohibits resurrection of a released level.
uint32_t apply(const StudioEdits& edit,const StudioRuntimePublication& version,Inputs& in)noexcept{
    if(edit.source.world!=version.world||edit.source.generation!=version.generation||
       edit.source.sequence!=version.sequence)return STUDIO_EDIT_STALE;
    if(edit.mask&~(STUDIO_RIGHT|STUDIO_LEFT|STUDIO_DESKTOP))return STUDIO_EDIT_CHANNEL;
    struct Slot {uint32_t bit;const StudioRuntimePose& update; HandIntent& level;wire::RuntimePose pose{};};
    Slot slots[]={{STUDIO_RIGHT,edit.right,in.controller},{STUDIO_LEFT,edit.left,in.left},
                  {STUDIO_DESKTOP,edit.desktop,in.desktop}};
    for(auto& s:slots)if(edit.mask&s.bit){
        if(!s.level.hand||s.level.cancelled)return STUDIO_EDIT_CHANNEL;
        if(s.bit==STUDIO_RIGHT&&!in.eligible(in.desktop.timestamp))return STUDIO_EDIT_EXPIRED;
        if(!unpack(s.update,s.pose)||!devices::unitRotation(s.pose))return STUDIO_EDIT_POSE;
        if(s.pose.pressed&&!s.level.grip)return STUDIO_EDIT_RELEASED;
    }
    for(auto& s:slots)if(edit.mask&s.bit)devices::apply(s.level,s.pose);
    return STUDIO_EDIT_ACCEPTED;
}
} // namespace


Extensions::Extensions(std::span<const std::filesystem::path> paths)
    :Runtime(paths,services,STUDIO_DATA_ID),receipts(catalog().systems.size()),controls(receipts.size()){
    for(auto id:before())for(auto& route:catalog().systems[id].ports)
        if(route.channel==SamplePort||route.channel==EditPort)controls[id]=1;
    if(catalog().streams[EventPort].readers)actions.resize(studio_actions.capacity);
}
void Extensions::activate(Candidate&& candidate){
    Runtime::activate(std::move(candidate));
    std::fill(receipts.begin(),receipts.end(),StudioControlResult{});
}
uint32_t Extensions::transform(uint32_t id,Inputs& inputs,const FixedPublication& shown,
                               uint64_t frame,double time,bool live){
    requireOwner();
    native::Sample sample{shown.version,shown.tick,{frame,time}};
    if(!controls.at(id)){
        invoke(id,sample);
        return STUDIO_EDIT_NONE;
    }
    if(!live)return STUDIO_EDIT_DISABLED;
    auto& c=counters();
    if(shown.tick>UINT32_MAX||frame>PresentationId::frameMask){++c.rejected;return STUDIO_EDIT_STALE;}
    StudioControlView current{
        {int64_t(shown.version.world),int64_t(shown.version.generation),int64_t(frame+1)},
        frame,view(shown),receipts[id],pack(devices::sample(inputs,uint32_t(shown.tick),false))};
    StudioEdits result{};
    Local local{};
    local[SamplePort].read={&current,nullptr,nullptr,1,sizeof(current),frame+1};
    local[EditPort].write={&result,nullptr,0,1};
    const auto outcome=invoke(id,sample,local);
    if(outcome==native::Admission::Skipped||outcome==native::Admission::Disabled)return STUDIO_EDIT_DISABLED;
    ++c.received;
    uint32_t status=STUDIO_EDIT_NONE;
    if(outcome==native::Admission::Failed)status=STUDIO_EDIT_FAILED;
    else if(local[EditPort].write.count){
        status=apply(result,current.version,inputs);
        if(status==STUDIO_EDIT_ACCEPTED)++c.changed;
        else ++c.rejected;
    }
    receipts[id]={current.version,status,result.mask};
    return status;
}
void Extensions::publish(const FixedPublication& shown,native::Delivery delivery){
    requireOwner();
    Local local{};
    StudioFixedView fixed{};
    if(catalog().streams[FixedPort].readers){
        fixed=view(shown);
        local[FixedPort].read={&fixed,nullptr,nullptr,1,sizeof(fixed),shown.version.sequence};
    }
    if(!actions.empty()){
        for(size_t i=0;i<shown.events.count;++i){
            auto& e=shown.events.items[i];
            actions[i]={e.serial,e.tick,e.firstInputTick,e.at,uint32_t(e.type),uint32_t(e.owner),
                        e.value,e.leftHand,e.cancelled,e.applied,uint32_t(e.result)};
        }
        local[EventPort].read={actions.data(),nullptr,nullptr,uint32_t(shown.events.count),
                               sizeof(StudioEvent),shown.version.sequence};
    }
    dispatch({shown.version,shown.tick,delivery},local);
}
} // namespace studio::devices
