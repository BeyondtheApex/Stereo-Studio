#pragma once
#include "Observation.hpp"
#include <vector>

namespace studio::devices {
using Channel=wire::RuntimeChannel;
using Provider=wire::RuntimeProvider;
using Stamp=wire::RuntimeStamp;
using Time=int64_t;
using Id=uint32_t;

// Each sample is a value, never a device or mailbox reference. Sources are
// registered at activation. A transport can go away between two frames.
struct Source {
    Id id{};
    Provider provider{};
    Channel channel{};
    Time serial{};
    Stamp latest{};
    uint64_t owner{},lease{};
    Time until{};
    bool sampled{},released{};
    HandIntent intent;
    wire::RuntimeCamera camera;

    void clear()noexcept{
        latest={};owner=lease=0;until=0;sampled=released=false;
        intent={};
    }
    bool writable()const noexcept{return provider==Provider::Process;}
    wire::RuntimeSource describe(bool readOnly)const noexcept{
        wire::RuntimeSource info{id,provider,channel,writable()&&!readOnly,bool(owner)};
        if(latest.source)info.latest=latest;
        return info;
    }
    Stamp observe(Time stamp)noexcept{
        sampled=false;
        return latest={id,++serial,stamp};
    }
    void update(const wire::RuntimePose& value,Time stamp)noexcept{
        released|=intent.grip&&!value.pressed;
        intent={};
        intent.origin=observe(stamp);
        intent.source=Owner::Controller;
        intent.hand=true;
        apply(intent,value);
    }
    // Preserve the first admitted time across repeated displays. A paused
    // transport cannot keep the lease alive beyond its host deadline.
    void route(Inputs& out,Time now)noexcept{
        if(!owner||!latest.source||now>=until)return;
        if(!sampled)intent.timestamp=out.desktop.timestamp;
        sampled=true;
        switch(channel){
        case Channel::Camera:
            out.camera=latest;
            out.desktop.yaw=camera.yawRadians;
            out.desktop.pitch=camera.pitchRadians;
            out.desktop.zoom=camera.zoom;
            out.desktop.exposure=camera.exposureEv;
            break;
        case Channel::Right:
            out.controller=intent;
            out.controllerRelease=std::exchange(released,false);
            out.lease=lease;
            out.validUntil=out.desktop.timestamp+double(until-now)*1.e-6;
            break;
        case Channel::Left:out.left=intent;break;
        }
    }
};

// The frame owner resolves dense ids once. Native controls continue to be
// observed underneath a lease. Only the resolved packet reaches a worker.
class Sources {
    std::vector<Source> entries;
    uint64_t generation{},claims{};
public:
    Id add(Provider provider,Channel channel){
        for(const auto& e:entries)
            if(e.provider==provider&&e.channel==channel)throw std::invalid_argument("Duplicate device channel");
        const auto id=Id(entries.size()+1);
        entries.push_back({id,provider,channel});
        return id;
    }
    Id size()const noexcept{return Id(entries.size());}
    Source* get(Id id)noexcept{return id&&id<=size()?&entries[id-1]:nullptr;}
    const Source& operator[](Id id)const noexcept{return entries[id-1];}
    void synchronize(uint64_t owner,uint64_t epoch,Time stamp)noexcept{
        for(auto& e:entries)
            if(epoch!=generation||(e.owner&&(owner!=e.owner||stamp>=e.until)))e.clear();
        generation=epoch;
    }
    void claim(Source& source,uint64_t owner,Time until)noexcept{
        source.owner=owner;source.until=until;source.lease=++claims;
    }
    Stamp observed(Id id,Time time)noexcept{return entries[id-1].observe(time);}
    void resolve(Inputs& out,Time time)noexcept{
        for(auto& e:entries)if(e.owner)e.route(out,time);
    }
};
} // namespace studio::devices
