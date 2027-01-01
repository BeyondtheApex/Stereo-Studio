#pragma once
#include "FrameCost.hpp"
#include "devices/Intent.hpp"
#include <stdexcept>

namespace studio {

// One completed presentation bounds the next fixed interval. Several live
// polls can fit within one tick. Coalesce positions, but never lose a release
// to a newer press. Control ownership is still sampled at the fixed instant.
class InputHistory {
    Inputs previous{};
    uint64_t epoch{},heldLease{};
    HandIntent heldPose{};
    bool controller{},cancelled{},desktop{},sampled{};
public:
    InputWindow begin(const Inputs& newest,uint64_t generation,bool live) {
        if(!live)return {newest};
        sampled=false;
        if(generation!=epoch){
            previous={};heldLease=0;
            controller=cancelled=desktop=false;
            epoch=generation;
        }
        if(!std::isfinite(newest.desktop.timestamp)||newest.desktop.timestamp+1.e-9<previous.desktop.timestamp)
            throw std::invalid_argument("Invalid or regressing live input clock");
        return {newest,&previous};
    }
    HandIntent fixed(InputWindow window,const devices::IntentPlan& plan,devices::Target authored,double t,FrameCost* cost) {
        const auto& available=window.at(t);
        auto chosen=plan.resolve(t,available,authored);
        if(!window.previous)return chosen;
        const bool fromController=chosen.source==Owner::Controller||chosen.source==Owner::Unavailable;
        const bool fromDesktop=chosen.source==Owner::Desktop;
        // Authored replay timestamps describe the source recording. They need
        // not be in the transport domain of this playback.
        if(available.desktop.timestamp>t+1.e-9 || ((fromController||fromDesktop)&&
           (!std::isfinite(chosen.timestamp)||chosen.timestamp>t+1.e-9)))
            throw std::invalid_argument("Input is ahead of the requested simulation tick");
        if(!sampled && &available==&window.now){
            // The final desktop level stays available to the display. A release
            // followed by a new press in one poll must reach the solver first.
            // A saturated producer can fold release and re-press into
            // the same observation. Do not overwrite the continuous level.
            controller|=available.controllerRelease&&available.controller.grip;
            cancelled|=available.controller.cancelled;
            desktop|=available.desktopRelease&&available.desktop.grip&&
                     previous.desktop.hand&&previous.desktop.grip;
            sampled=true;
        }
        if((controller&&fromController)||(desktop&&fromDesktop)){
            chosen.grip=false;
            chosen.cancelled|=fromController&&cancelled;
            if(cost)++cost->controls.released;
        }
        // Release the actual solver-held intent once. A newer producer
        // must not inherit a grip, even across an entire missed display.
        const auto lease=available.eligible(t)&&fromController?available.lease:0;
        if(heldLease&&heldLease!=lease){
            chosen=heldPose;
            chosen.grip=false;
            chosen.cancelled=true;
            if(cost)++cost->controls.released;
        }
        heldLease=chosen.grip?lease:0;
        if(heldLease)heldPose=chosen;
        controller=cancelled=desktop=false;
        if(cost){
            auto& c=cost->controls;
            c.previous+=(&available==window.previous);
            if(fromController||fromDesktop)
                c.maxAgeMs=std::max(c.maxAgeMs,(t-chosen.timestamp)*1000.);
        }
        return chosen;
    }
    // Equal clocks during pause do not imply that a new poll was consumed.
    // Preserve the edge until a real tick or a world change.
    void finish(InputWindow window,bool simulating,FrameCost* cost) {
        if(!window.previous)return;
        const auto& newest=window.now;
        if(simulating&&!sampled){
            controller|=newest.controllerRelease;
            cancelled|=newest.controller.cancelled;
            desktop|=previous.desktop.hand&&previous.desktop.grip&&
                     (!newest.desktop.hand||!newest.desktop.grip||newest.desktopRelease);
        }
        previous=newest;
        previous.controller.cancelled=false;
        previous.controllerRelease=previous.desktopRelease=false;
        if(cost)cost->controls.pending=controller||desktop;
    }
};


// Both the live writer and recorded input consume a burst the same way.
// All but its last observation update history without advancing the world.
class StepInputs {
    bool fresh{},cut{};
public:
    InputHistory history;
    void replace(const Inputs& old,uint64_t epoch,bool disrupted){
        if(fresh){
            const auto previous=history.begin(old,epoch,true);
            history.finish(previous,true,nullptr);
        }
        cut|=disrupted;
        fresh=true;
    }
    bool takeCut()noexcept{return std::exchange(cut,false);}
    void completed(const InputWindow& window,Inputs& current){
        history.finish(window,true,nullptr);
        current.controllerRelease=current.desktopRelease=current.controller.cancelled=false;
        fresh=false;
    }
};

struct InputReplay {
    StepInputs pending;
    Inputs current;
    size_t next=1;
    bool initial=true;
    InputWindow step(const devices::Take& take,uint64_t tick,uint64_t epoch,bool& cut){
        while(next<take.polls.size()&&take.polls[next].tick==tick){
            const auto& poll=take.polls[next++];
            pending.replace(current,epoch,poll.cut);
            current=poll.value;
        }
        if(tick==take.ticks+1){
            pending.replace(current,epoch,false);
            current={};current.desktop.timestamp=double(tick)/take.rate;
        }
        cut|=pending.takeCut();
        return pending.history.begin(current,epoch,true);
    }
};
} // namespace studio
