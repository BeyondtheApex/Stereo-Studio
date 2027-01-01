#include "Handoff.hpp"
#include "runtime/SimulationInput.hpp"

#include <atomic>
#include <cstdio>
#include <future>
#include <stdexcept>

using namespace studio;
using namespace std::chrono_literals;

namespace {
template<class F> void rejects(F&& action) {
    try {action();}
    catch(const std::exception&) {return;}
    throw std::logic_error("Accepted mismatched simulation handoff");
}

void controls() {
    Sequence sequence;
    devices::Target authored{};
    InputHistory history;
    FrameCost costs;
    constexpr double dt=1./120;
    auto poll=[](double when,bool grip,bool cancelled=false){
        Inputs input;
        input.desktop.timestamp=when;
        input.controller.timestamp=when;
        input.controller.hand=true;
        input.controller.source=Owner::Controller;
        input.controller.grip=grip;
        input.controllerRelease=input.controller.cancelled=cancelled;
        return input;
    };
    auto start=poll(0.,false),press=poll(dt*2.5,true);
    history.finish(history.begin(start,1,true),true,&costs);
    auto next=history.begin(press,1,true);
    for(int i=1;i<=2;++i){
        auto a=history.fixed(next,sequence.controls,authored,i*dt,&costs);
        ensure(!a.grip && a.timestamp==0.,"Future press changed an earlier step");
    }
    ensure(sequence.controls.resolve(press.desktop.timestamp,press,authored).grip,"Latest display was delayed");
    history.finish(next,true,&costs);
    auto hold=poll(3*dt,true);
    auto exact=history.begin(hold,1,true);
    ensure(history.fixed(exact,sequence.controls,authored,3*dt,&costs).grip,"Missed exact input boundary");
    history.finish(exact,true,&costs);

    // A cancelled release and another press both fit between consecutive ticks.
    auto release=poll(3.1*dt,false,true),again=poll(3.3*dt,true),later=poll(5.5*dt,true);
    for(auto& p:{release,again})history.finish(history.begin(p,1,true),true,&costs);
    auto catchup=history.begin(later,1,true);
    auto latch=history.fixed(catchup,sequence.controls,authored,4*dt,&costs);
    ensure(latch.cancelled&&!latch.grip&&latch.timestamp==again.desktop.timestamp,"Release lost to rapid re-press");
    auto resumed=history.fixed(catchup,sequence.controls,authored,5*dt,&costs);
    ensure(!resumed.cancelled && resumed.grip,"Release delivered twice");
    history.finish(catchup,true,&costs);
    ensure(!costs.controls.pending && costs.controls.previous==4 && costs.controls.released==1 &&
           costs.controls.maxAgeMs>=16.,"Causal input counters");
    rejects([&]{(void)history.begin(start,1,true);});
    auto reset=history.begin(press,2,true);
    ensure(history.fixed(reset,sequence.controls,authored,dt,nullptr).source==Owner::Timeline,"Cross-epoch input leak");
    auto mouse=[](double when,bool held){
        Inputs input;
        input.desktop.timestamp=when;
        input.desktop.hand=true;
        input.desktop.grip=held;
        return input;
    };
    auto down=mouse(0,true),up=mouse(.1*dt,false),redo=mouse(.5*dt,true),stable=mouse(2*dt,true);
    for(auto& p:{down,up,redo})history.finish(history.begin(p,3,true),true,nullptr);
    auto desktop=history.begin(stable,3,true);
    ensure(!history.fixed(desktop,sequence.controls,authored,dt,nullptr).grip &&
           history.fixed(desktop,sequence.controls,authored,2*dt,nullptr).grip,"Desktop release was lost or repeated");
    // The most recent preview can already show a new press while the
    // underlying transition must not change an earlier tick.
    auto burst=mouse(2*dt,true);
    burst.desktopRelease=true;
    history.finish(history.begin(down,10,true),true,nullptr);
    auto edge=history.begin(burst,10,true);
    ensure(history.fixed(edge,sequence.controls,authored,dt,nullptr).grip&&
           !history.fixed(edge,sequence.controls,authored,2*dt,nullptr).grip&&
           sequence.controls.resolve(2*dt,burst,authored).grip,"A same-poll release was early, lost or delayed the display");
    history.finish(edge,true,nullptr);
    auto stableMouse=mouse(3*dt,true);
    auto repeat=history.begin(stableMouse,10,true);
    ensure(history.fixed(repeat,sequence.controls,authored,3*dt,nullptr).grip,"Delivered a same-poll release twice");
    history.finish(repeat,true,nullptr);
    burst.desktop.timestamp=4*dt;
    burst.controller=poll(4*dt,true).controller;
    auto priority=history.begin(burst,10,true);
    const auto selected=history.fixed(priority,sequence.controls,authored,4*dt,nullptr);
    ensure(selected.source==Owner::Controller&&selected.grip,"A desktop release overrode the controller");
    history.finish(priority,true,nullptr);
    // Paused observations can share the clock of a step that already ran.
    for(auto& p:{poll(0.,true),poll(0.,false,true),poll(0.,true)})
        history.finish(history.begin(p,4,true),true,nullptr);
    auto paused=history.begin(hold,4,true);
    auto resumedEdge=history.fixed(paused,sequence.controls,authored,dt,nullptr);
    ensure(!resumedEdge.grip&&resumedEdge.cancelled,"Lost a release on an already-solved boundary");
    ensure(history.fixed(paused,sequence.controls,authored,2*dt,nullptr).grip,"Paused release suppressed a later press");
    auto future=poll(3*dt,true);
    future.controller.timestamp+=dt;
    rejects([&]{history.fixed(history.begin(future,5,true),sequence.controls,authored,3*dt,nullptr);});
    Signals signals;
    sequence.markers.push_back({dt,"before-press",true,false});
    bool cut=false,capture=false;
    signals.cross(sequence,{press,&down},3*dt,7,120,cut,capture);
    ensure(cut&&!capture&&signals.count==2&&signals.items[1].type==EventType::Marker&&
           signals.items[1].owner==Owner::Desktop,"A later controller stole an earlier marker");
    sequence.controls.right.leases.push_back({0.,1.,Owner::Replay});
    devices::IntentPlan::Channel::Sample retimed;
    retimed.at=dt;
    retimed.source=Owner::Replay;
    retimed.timestamp=8.;
    sequence.controls.right.replay.push_back(retimed);
    auto replay=history.fixed(history.begin(press,6,true),sequence.controls,authored,dt,nullptr);
    ensure(replay.timestamp==8.&&replay.source==Owner::Replay,"Retimed source timestamp became a live clock");
}

void cycle(int workers) {
    Jobs jobs(workers);
    test::Handoff handoff(workers==0);
    FrameCost currentCost,nextCost;
    PhysicsRead read;
    auto current=handoff.begin(0,&currentCost);
    current.tick=21;
    ensure(!handoff.consume(current,7,.175,read),"Initialised with stale data");
    const auto owner=std::this_thread::get_id();
    std::atomic<unsigned> count{};
    auto produce=[&](Measure& result,PhysicsRead& lease){
        ++count;
        ensure(result.frame==1 && !lease,"Bad write slot");
        result.tick=23;
        result.version=(uint64_t(7)<<40)|1;
        result.costs->simulation.sequence=24;
        result.physics=12.;
    };
    auto consume=[&]{
        ++count;
        ensure(std::this_thread::get_id()==owner,"Wrong graphics owner");
        ensure(current.tick==21 && current.costs->simulation.sequence==0,
               "Consumed an incomplete simulation");
    };
    handoff.run(jobs,current,7,.192,produce,consume);
    ensure(handoff.ready() && count==2 && current.tick==21,"Bad dispatch");
    auto& cost=currentCost.pipeline;
    ensure(cost.nextFrame==1 && cost.nextTick==23 && cost.recorder.workers==1,"Bad provenance");
    if(!workers)ensure(!cost.overlap,"Serial executor overlapped work");
    rejects([&]{handoff.run(jobs,current,7,.2,produce,consume);});
    rejects([&]{handoff.begin(2,&nextCost);});
    rejects([&]{handoff.begin(1,nullptr);});
    auto next=handoff.begin(1,&nextCost);
    ensure(next.costs==&nextCost && next.physics==12. && next.tick==23 &&
           nextCost.simulation.sequence==24 && nextCost.pipeline.received &&
           !nextCost.pipeline.nextFrame,"Receipt alias or metadata error");
    rejects([&]{handoff.consume(next,8,.192,read);});
    rejects([&]{handoff.consume(next,7,.193,read);});  // Same tick, different transport.
    rejects([&]{handoff.consume(next,7,.192,read,121);}); // Same tick, different timebase.
    ensure(handoff.consume(next,7,.192,read) && !handoff.ready(),"Cannot consume matching receipt");
    ensure(!handoff.consume(next,7,.192,read),"Consumed twice");
    auto fail=[](Measure&,PhysicsRead&){throw std::runtime_error("Producer failure");};
    rejects([&]{handoff.run(jobs,current,7,.192,fail,consume);});
    ensure(!handoff.ready(),"Published failed simulation");
    rejects([&]{handoff.run(jobs,current,7,.192,produce,[]{throw std::runtime_error("Recorder failure");});});
    ensure(!handoff.ready(),"Reused receipt after recording failure");
    bool staleDraw=false;
    rejects([&]{handoff.run(jobs,current,7,.192,produce,[&]{staleDraw=true;},
                           []{throw std::runtime_error("Upload failure");});});
    ensure(!staleDraw&&!handoff.ready(),"Failed upload reached a consumer or published a receipt");
    auto off=handoff.begin(0,nullptr);
    handoff.run(jobs,off,7,.192,[](Measure& next,PhysicsRead&){
        ensure(!next.costs,"Unrequested profile");
        next.tick=23;
    },consume);
    next=handoff.begin(1,nullptr);
    ensure(next.tick==23 && handoff.consume(next,7,.192,read),"Unprofiled receipt");
}

void delayedProducer() {
    Jobs jobs(2);
    test::Handoff handoff;
    FrameCost metrics;
    auto now=handoff.begin(0,&metrics);
    now.tick=41;
    std::promise<void> started,recorded;
    auto released=recorded.get_future();
    auto running=started.get_future();
    handoff.run(jobs,now,1,.35,[&](Measure& result,PhysicsRead&){
        started.set_value();
        ensure(released.wait_for(3s)==std::future_status::ready,"Renderer waited on the new simulation");
        result.tick=42;
    },[&]{
        ensure(running.wait_for(3s)==std::future_status::ready,"Simulation did not start");
        ensure(now.tick==41 && !handoff.ready(),"Observed unpublished state");
        recorded.set_value();
    });
    ensure(metrics.pipeline.overlap>0 && metrics.pipeline.nextTick==42,"No overlap observed");
}
}

int main() try {
    controls();
    cycle(0);
    cycle(1);
    cycle(4);
    delayedProducer();
    std::puts("PASS deterministic simulation handoff");
    return 0;
} catch(const std::exception& e){
    std::fprintf(stderr,"FAIL %s\n",e.what());
    return 1;
}
