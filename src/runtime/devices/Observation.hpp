#pragma once
#include "Intent.hpp"
#include "Pose.hpp"

namespace studio::devices {
// Both the recorder and the native task receive the same compact observation.
// The caller chooses which boundary supplied tick and cut.
inline wire::RecordedPoll sample(const Inputs& in,uint32_t tick,bool cut) noexcept{
    auto control=[](const HandIntent& v)->std::optional<wire::RecordedControl>{
        if(!v.hand&&!v.grip&&!v.cancelled&&v.source==Owner::Timeline)return {};
        wire::RecordedControl entry;
        entry.at=v.timestamp;
        entry.owner=v.source;
        entry.position={v.position.x,v.position.y,v.position.z};
        entry.targeted=v.hand;
        entry.pressed=v.grip;
        entry.weight=v.weight;
        entry.cancelled=v.cancelled;
        if(v.origin.source)entry.origin=v.origin;
        if(v.orientation)entry.rotation={{v.rotation.x,v.rotation.y,v.rotation.z,v.rotation.w}};
        return entry;
    };
    wire::RecordedPoll poll;
    poll.tick=tick;
    poll.at=in.desktop.timestamp;
    poll.desktop=control(in.desktop);
    poll.right=control(in.controller);
    poll.left=control(in.left);
    poll.desktopRelease=in.desktopRelease;
    poll.controllerRelease=in.controllerRelease;
    poll.cut=cut;
    if(in.lease){poll.lease=int64_t(in.lease);poll.validUntil=in.validUntil;}
    return poll;
}

inline void apply(HandIntent& intent,const wire::RuntimePose& value) noexcept{
    intent.position={value.position[0],value.position[1],value.position[2]};
    intent.grip=value.pressed;
    intent.weight=value.weight;
    intent.orientation=value.rotation.has_value();
    if(value.rotation){
        const auto& q=*value.rotation;
        intent.rotation=glm::normalize(glm::quat(q[3],q[0],q[1],q[2]));
    }else intent.rotation={1,0,0,0};
}
} // namespace studio::devices
