#pragma once
#include "Protocol.hpp"
#include "../devices/Sources.hpp"
#include <utility>

namespace studio::control {
// The native device and process adapters feed a single owner. Levels survive
// a missed frame. Edge requests are cleared by the actual consuming operation.
struct Playback {
    bool& paused;
    int& view;
    bool captureEnabled;
    Controls controls{};
    bool exit=false,reset=false,reload=false,recording=false,shot=false;

    Playback(bool& paused,int& view,int style,bool captureEnabled)
        :paused(paused),view(view),captureEnabled(captureEnabled){controls.style=style;}
    Result apply(const Command& command)noexcept{
        switch(command.op){
        case Op::Pause:paused=true;break;
        case Op::Play:paused=false;break;
        case Op::Restart:
            if(reset||reload||shot)return Result::Busy;
            reset=true;return Result::Queued;
        case Op::Reload:
            if(reload||reset||shot)return Result::Busy;
            reload=true;return Result::Queued;
        case Op::View:
            if(!command.view)return Result::Invalid;
            view=int(*command.view);break;
        case Op::Style:
            if(!command.style)return Result::Invalid;
            controls.style=int(*command.style);break;
        case Op::Capture:
            if(!captureEnabled)return Result::Disabled;
            if(shot||reset||reload)return Result::Busy;
            shot=true;return Result::Queued;
        case Op::Record:case Op::StopRecording:
            if(!captureEnabled)return Result::Disabled;
            recording=command.op==Op::Record;break;
        default:return Result::Invalid;
        }
        return Result::Applied;
    }
    void key(Op op)noexcept{
        Command command{.op=op};
        if(op==Op::Style)command.style=wire::RuntimeStyle((controls.style+1)%std::size(wire::RuntimeStyleNames));
        if(op==Op::View)command.view=wire::RuntimeView((view+1)%std::size(wire::RuntimeViewNames));
        apply(command);
    }
};

// Transport policy is separate from sampling. A channel id addresses an
// installed device, never an array owned by a session or a physics scene.
class Input {
    using Provider=devices::Provider;
    using Channel=devices::Channel;
    devices::Sources sources;
    devices::Id camera{},desktop{},pointer{},left{},right{};
public:
    explicit Input(bool window=false,bool xr=false){
        if(window){
            desktop=sources.add(Provider::Desktop,Channel::Camera);
            pointer=sources.add(Provider::Desktop,Channel::Right);
        }
        if(xr){
            left=sources.add(Provider::Xr,Channel::Left);
            right=sources.add(Provider::Xr,Channel::Right);
        }
        camera=sources.add(Provider::Process,Channel::Camera);
        sources.add(Provider::Process,Channel::Right);
        sources.add(Provider::Process,Channel::Left);
    }
    uint32_t count()const noexcept{return sources.size();}
    bool owned()const noexcept{return sources[camera].owner!=0;}
    std::optional<Time> sampleTime()const noexcept{
        const auto& v=sources[camera].latest;
        return v.source?std::optional{v.sampleUs}:std::nullopt;
    }
    Result accept(const Request& request,std::uint64_t connection,std::uint64_t epoch,
                  Time time,bool readOnly,Playback& target,Reply* feedback=nullptr,bool recorded=false)noexcept{
        sources.synchronize(connection,epoch,time);
        const auto& command=request.command;
        if(!connection||request.connection!=connection||
           (command.epoch&&*command.epoch!=Time(epoch)))return Result::Stale;
        if(!validArguments(command))return Result::Invalid;
        const auto at=command.sampleUs.value_or(request.receivedUs);
        if(at<0||at>time)return Result::Invalid;
        const auto lifespan=Time(command.ttlMs.value_or(1000))*1000;
        if(time-at>=lifespan)return Result::Expired;
        if(command.op==Op::Status)return Result::Snapshot;
        if(command.op==Op::Subscribe||command.op==Op::Unsubscribe)return Result::Applied;
        if(command.op==Op::Port||command.op==Op::Receipt||command.op==Op::Send)
            return command.op==Op::Send&&(recorded||readOnly)?Result::Disabled:Result::Snapshot;
        auto* source=sources.get(command.source.value_or(camera));
        if(!source)return Result::Invalid;
        const bool locked=readOnly||(recorded&&source->channel!=Channel::Camera);
        if(command.op==Op::Source){
            if(feedback)feedback->source=source->describe(locked);
            return Result::Snapshot;
        }
        if(locked||!source->writable())return Result::Disabled;
        switch(command.op){
        case Op::Claim:
            if(source->owner)return Result::Busy;
            sources.claim(*source,connection,at+lifespan);
            return Result::Applied;
        case Op::Release:
            if(!source->owner)return Result::Unowned;
            source->clear();
            return Result::Applied;
        case Op::Camera:case Op::Pose:
            if((command.op==Op::Camera)!=(source->channel==Channel::Camera))return Result::Invalid;
            if(!source->owner)return Result::Unowned;
            if(source->latest.source&&at<=source->latest.sampleUs)return Result::Stale;
            if(command.pose)source->update(*command.pose,at);
            else{source->camera=*command.camera;source->observe(at);}
            source->until=at+lifespan;
            if(feedback)feedback->accepted=source->latest;
            return Result::Applied;
        default:return target.apply(command);
        }
    }
    void sample(Inputs& out,std::uint64_t connection,std::uint64_t epoch,Time time)noexcept{
        sources.synchronize(connection,epoch,time);
        if(desktop){
            out.camera=sources.observed(desktop,time);
            out.desktop.origin=sources.observed(pointer,time);
        }
        if(left){
            out.left.origin=sources.observed(left,time);
            out.controller.origin=sources.observed(right,time);
        }
        sources.resolve(out,time);
    }
};
} // namespace studio::control
