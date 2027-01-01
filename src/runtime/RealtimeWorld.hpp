#pragma once
#include "FixedWorld.hpp"
#include "Interaction.hpp"
#include "RealtimeSimulation.hpp"

namespace studio {

// One instance per active simulation epoch. The writer receives an immutable
// context, a mutable FixedWorld and its own scratch. It never calls the
// renderer, the input logger or the editor.
class RealtimeWorld final {
    using Live=RealtimeSimulation;
    struct Trace {double at{};uint64_t tick{};HandIntent hand;};
    using TraceQueue=rigtorp::SPSCQueue<Trace>;
    struct Batch {
        uint32_t steps{},host{},device{},deferred{};
        double cpu{};
        void append(const Measure& m)noexcept{
            steps+=m.simSteps;
            host+=m.hostSamples;
            device+=m.deviceOnly;
            deferred+=m.advanceOnly;
            cpu+=m.physics;
        }
        void deliver(Measure& target)noexcept{
            target.simSteps=steps;
            target.hostSamples=host;
            target.deviceOnly=device;
            target.advanceOnly=deferred;
            target.physics=cpu;
            *this={};
        }
    };
    const FixedContext context;
    FixedWorld& writer;
    const bool profiling;
    std::unique_ptr<TraceQueue> trace;
    std::unique_ptr<Live::Observations> observed;
    uint64_t lostInputs{};
    Live::Sample held;
    PhysicsStreamStats displayedPool{};
    // Only touched inside the receipt lock. Slots for all property cells
    // are allocated before the first sample is requested.
    FixedPublication pending;
    Batch batch;
    FrameCost collected{};
    bool running{},bootstrapped{},retired{};
    std::optional<Live::Observation> last;
    Live clock;

    template<class Observe>
    void solve(const Live::Step& step,InputWindow inputs,InputHistory& history,Observe& observe){
        auto previous=context.interpolate?context.stream->latest():PhysicsRead{};
        Measure row;
        FrameCost costs;
        if(profiling)row.costs=&costs;
        row.frame=step.frame;
        // A native producer can require one more same-device signal. This
        // supplements the PhysX publication point and never replaces it.
        const gpu::TimelinePoint additional=observe(step);
        if(step.stop.stop_requested())return;
        PhysicsRead read;
        writer.advance(context,StepWindow::solved(step.tick,context.rate),inputs,history,step.cut,row,read,
            [&](uint64_t,double at,uint64_t tick,const HandIntent& input){
                if(trace&&!trace->try_emplace(Trace{at,tick,input}))++lostInputs;
            });
        if(profiling){
            const auto& p=costs.total;
            const auto ns=[](double ms){return uint64_t(ms*1.e6+.5);};
            clock.account({p.queueSubmissions,ns(p.queueLockMs),ns(p.queueSubmitMs),
                           ns(p.sdkWaitMs),ns(p.waitMs)});
            clock.device(context.stream->solver());
        }
        if(previous&&!previous.canBlendTo(read))previous.reset();
        const auto* sample=&*read;
        clock.publish(step,std::move(read),std::move(previous),additional,[&]()noexcept{
            writer.publish(pending);
            batch.append(row);
            if(profiling){
                collected.record(costs.total,sample->slot,sample->state);
                collected.simulation=costs.simulation;
                auto& c=collected.controls;
                c.previous+=costs.controls.previous;
                c.released+=costs.controls.released;
                c.pending=costs.controls.pending;
                c.maxAgeMs=std::max(c.maxAgeMs,costs.controls.maxAgeMs);
            }
        });
    }
    void flush(InputLog* recording,uint64_t tick){
        if(observed){
            while(const auto* p=observed->front()){
                if(p->tick>tick)break;
                if(recording)recording->admission(context.epoch,context.rate,*p);
                observed->pop();
            }
        }
        if(trace){
            while(const auto* t=trace->front()){
                if(t->tick>tick)break;
                if(recording)recording->fixed(context.epoch,t->at,t->tick,t->hand,true);
                trace->pop();
            }
        }
    }
public:
    RealtimeWorld(FixedContext inputs,FixedWorld& state,bool profile,bool recording,uint64_t ceiling,
                  RealtimeTrace* timings=nullptr):
        context(inputs),writer(state),profiling(profile),
        trace(recording?std::make_unique<TraceQueue>(2048):nullptr),
        observed(recording&&!context.sequence.controls.take?std::make_unique<Live::Observations>(2048):nullptr),
        clock(context.epoch,context.rate,context.stream->latest(),ceiling,timings,observed.get()){
        pending.properties=writer.prepareView();
        ensure(clock.select(held,context.epoch,0)==Live::Result::Fresh,
               "Missing realtime boot sample");
        if(profile)displayedPool=context.stream->stats();
    }
    RealtimeWorld(const RealtimeWorld&)=delete;
    RealtimeWorld& operator=(const RealtimeWorld&)=delete;
    ~RealtimeWorld(){clock.stop();}

    template<class Observe>
    void start(Observe observe){
        clock.start([this,observe=std::move(observe)](const Live::Step& step,InputWindow inputs,
                                                     InputHistory& history)mutable{
            solve(step,inputs,history,observe);
        });
        running=true;
    }
    void start(){start([](const Live::Step&)noexcept{return gpu::TimelinePoint{};});}
    bool active()const noexcept{return running;}
    bool primed()const noexcept{return bootstrapped;}
    void prime(const Inputs& zero,FixedPublication& shown,InputLog* recording){
        ensure(!bootstrapped,"Duplicate realtime bootstrap");
        InputHistory history;
        Measure row;
        PhysicsRead read;
        writer.advance(context,StepWindow::solved(0,context.rate),InputWindow(zero),history,true,row,read,
                       [](uint64_t,double,uint64_t,const HandIntent&){});
        if(observed&&recording)recording->admission(context.epoch,context.rate,{0,zero,true});
        writer.publish(shown);
        ensure(shown.tick==0&&read->sequence==held.current->sequence,"Realtime boot mismatch");
        bootstrapped=true;
        if(!running)start();
    }
    void suspend(){
        if(!last||last->paused)return;
        auto pause=*last;
        pause.paused=true;
        pause.cut=false;
        pause.inputs.desktopRelease=pause.inputs.controllerRelease=pause.inputs.controller.cancelled=false;
        pause.wall=Clock::now();
        clock.offer(pause);
        last=pause;
    }
    const Live::Stats& stats()const noexcept{return clock.stats();}
    void stop(InputLog* recording){
        if(retired)return;
        clock.stop();
        running=false;
        clock.check();
        flush(recording,UINT64_MAX);
        ensure(!lostInputs&&!clock.missedPolls(),"Incomplete realtime input recording");
    }
    PhysicsBracket interval(const PhysicsRead& sample,double alpha)const{
        if(!held.previous)return {PhysicsMatch::NotReady};
        if(!held.previous.canBlendTo(sample))return {PhysicsMatch::Discontinuous};
        return {PhysicsMatch::Between,held.previous,sample,alpha};
    }

    void sample(const StepWindow& target,const Inputs& inputs,bool paused,bool cut,FixedPublication& shown,
                Measure& m,PhysicsRead& read,InputLog* recording,bool closing=false){
        ensure(!retired,"Sampling a retired realtime world");
        if(closing){
            // Cancel before selection. Never await a new publication or an
            // external device signal to fill the remainder of an old epoch.
            clock.stop();
            running=false;
            clock.check();
        }
        ensure(profiling==bool(m.costs),"Profile changed during a realtime epoch");
        const auto limit=target.tick;
        const auto t=target.at;
        const auto before=Clock::now();
        Live::Observation poll{inputs,m.frame,paused,cut};
        poll.inputs.desktop.timestamp=t;
        poll.predictedThrough=target.through;
        // Consume the current receipt before waking the writer with a new
        // forecast. A fast writer must not displace it with a future tick.
        const auto selected=clock.select(held,context.epoch,limit,[&]()noexcept{
            pending.deliver(shown);
            batch.deliver(m);
            if(profiling){
                auto& p=*m.costs;
                p.records=collected.records;
                p.solves=collected.solves;
                p.total=collected.total;
                p.controls=collected.controls;
                displayedPool=collected.simulation.pool;
                collected={};
            }
        });
        ensure(selected!=Live::Result::OldEpoch,"Stale or future realtime fallback");
        const auto accepted=closing||clock.offer(poll);
        if(closing){
            ensure(selected!=Live::Result::Busy&&selected!=Live::Result::Future,
                   "Unsettled committed receipt at retirement");
            writer.finishTimeline(context,inputs,shown,context.sequence.duration);
            retired=true;
        }else last=poll;
        const auto after=Clock::now();
        read=held.current;
        if(auto* p=m.costs){
            const auto& state=read->state;
            const bool reused=selected!=Live::Result::Fresh;
            p->simulation.record(*read,displayedPool,reused,(t-double(shown.tick)/context.rate)*1000.);
            if(reused){
                const PhysicsPublishMetrics repeat{.path=PhysicsPublishPath::Reuse,.generation=state.generation,
                    .tick=shown.tick,.slot=read->slot,.sourceSlot=read->slot};
                p->record(repeat,read->slot,state,false);
            }
            auto& rt=p->realtime;
            rt.active=true;
            rt.selection=uint32_t(selected);
            rt.lag=limit>shown.tick?limit-shown.tick:0;
            rt.skipped=clock.stats().skipped;
            rt.inputFull=!accepted;
            rt.acquireMs=millis(before,after);
            rt.sourceFrame=held.producedFrame;
            rt.signalMs=held.signalMs;
            rt.lateMs=held.lateMs;
            rt.beginNs=RealtimeCost::stamp(held.started);
            rt.endNs=RealtimeCost::stamp(held.completed);
        }
        flush(recording,shown.tick);
        if(closing)ensure(!lostInputs&&!clock.missedPolls(),"Incomplete realtime input recording");
    }
};
} // namespace studio
