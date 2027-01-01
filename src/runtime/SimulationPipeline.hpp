#pragma once
#include "Jobs.hpp"
#include "Launch.hpp"
#include "Sequence.hpp"
#include "jobs/Schedule.hpp"
#include <optional>

namespace studio {

// Exactly one deterministic simulation batch may cross the record boundary.
// The job graph joins its producer, so no pointer to a dispatch or FrameCost
// slot survives the call. A ready receipt owns its data until the next sample.
class SimulationPipeline final {
    struct Pending {
        Measure value{};
        FrameCost profile{};
        PhysicsRead sample;
        uint64_t epoch{};
        StepWindow time{};
        bool armed{};
    } next;
public:
    SimulationPipeline()=default;
    SimulationPipeline(const SimulationPipeline&)=delete;
    SimulationPipeline& operator=(const SimulationPipeline&)=delete;
    bool ready() const noexcept {return next.armed;}
    // Owner only, between joined batches. A full activation or explicit
    // clock reset makes the completed next step unusable. Other readers of
    // this publication keep their own leases independently.
    void discard() noexcept{
        next.armed=false;
        next.sample.reset();
    }
    Measure begin(uint64_t frame,FrameCost* slot) const {
        Measure result;
        if(ready()){
            ensure(frame==next.value.frame,"Skipped simulation receipt");
            ensure(bool(slot)==bool(next.value.costs),"Profile changed during simulation handoff");
            result=next.value;
            if(slot){
                *slot=next.profile;
                slot->pipeline.received=true;
            }
        }
        result.frame=frame;
        result.costs=slot;
        return result;
    }
    bool consume(const Measure& m,uint64_t epoch,const StepWindow& time,PhysicsRead& sample){
        if(!ready())return false;
        ensure(epoch==next.epoch && next.time==time && m.frame==next.value.frame &&
               m.tick==next.value.tick && m.version==next.value.version,
               "Simulation receipt does not match the destination sample");
        sample=std::move(next.sample);
        next.armed=false;
        return true;
    }
    struct Destination {
        Measure& value;
        PhysicsRead& sample;
        StepWindow time;
    };
    // Publish only after every branch finishes. Failure after acquiring the
    // candidate, even on a different branch, must release the candidate.
    template<class Run>
    void stage(Measure& now,uint64_t epoch,const StepWindow& time,Run&& execute) {
        ensure(!ready(),"Simulation receipt not yet consumed");
        next.value={};
        next.value.frame=now.frame+1;
        next.epoch=epoch;
        next.time=time;
        if(now.costs){
            next.profile={};
            next.value.costs=&next.profile;
        }
        PhysicsRead candidate;
        execute(Destination{next.value,candidate,time});
        next.sample=std::move(candidate);
        next.armed=true;
    }
};

// Providers add their own tasks to one schedule during activation. Only
// semantic timing links are retained, never offsets into a callback table.
namespace submission {
template<class Frame>
struct Tasks {
    jobs::Schedule<Frame> graph;
    std::optional<jobs::Id> advance,record;
    void run(Jobs& pool,SimulationPipeline& receipts,Measure& current,
             uint64_t epoch,std::optional<StepWindow> time,Frame&& frame){
        auto* cost=current.costs?&current.costs->pipeline:nullptr;
        auto* timing=cost?&cost->work:nullptr;
        if(!time){
            ensure(!receipts.ready(),"Unconsumed receipt before submission");
            graph.dispatch(pool,frame,Jobs::Mode::Automatic,timing);
            return;
        }
        ensure(advance&&record,"Missing forecast or recording provider");
        receipts.stage(current,epoch,*time,[&](SimulationPipeline::Destination next){
            frame.next.emplace(next);
            graph.dispatch(pool,frame,Jobs::Mode::Automatic,timing);
            if(cost)cost->complete(*advance,*record,next.value.frame,next.value.tick);
        });
    }
};

template<class Frame> void simulation(Tasks<Frame>& plan){
    using namespace jobs;
    plan.advance=plan.graph.template task<&Frame::advance>({"forecast",{},{"next.simulation"},
        {read("program"),read("input"),write("world.writer"),write("receipt")}});
}
template<class Frame> void graphics(Tasks<Frame>& plan){
    using namespace jobs;
    // Register the consumer first. Only the declared input may order it.
    plan.record=plan.graph.template task<&Frame::record>({"record",{"render.upload"},{"render.submitted"},
        {read("render.upload"),write("renderer"),write("commandBuffer")},Affinity::Owner});
    plan.graph.template task<&Frame::upload>({"upload",{},{"render.upload"},
        {read("presentation"),read("publishedSlots"),write("renderer"),write("render.upload")},Affinity::Owner});
}
} // namespace submission

} // namespace studio
