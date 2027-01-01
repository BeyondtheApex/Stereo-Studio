#include "runtime/RealtimeSimulation.hpp"
#include "runtime/FixedWorld.hpp"
#include "PublicationDraw.hpp"

#include <atomic>
#include <chrono>
#include <future>

using namespace studio_test;
using namespace std::chrono_literals;

namespace {

using Live=RealtimeSimulation;
using Pick=Live::Result;
constexpr uint64_t epoch=27;
constexpr double hz=120.;

PhysicsConfig world(){
    PhysicsConfig cfg;
    cfg.enableHand=cfg.enableProp=cfg.enablePad=cfg.enableFluid=false;
    cfg.enableProfiling=true;
    cfg.bodies={{.id=7,.position={-.34f,1.55f,.32f},.mass=.31f},
                {.id=8,.position={-.46f,1.62f,.52f},.mass=.24f}};
    return cfg;
}
Live::Observation at(uint64_t tick,bool paused=true){
    Live::Observation poll{.frame=tick,.paused=paused};
    poll.inputs.desktop.timestamp=double(tick)/hz;
    return poll;
}
template<class F>void eventually(F done,const char* reason){
    const auto timeout=Clock::now()+5s;
    while(!done()){
        check(Clock::now()<timeout,reason);
        std::this_thread::yield();
    }
}
struct Signal {
    VkDevice device;
    gpu::TimelinePoint point{VK_NULL_HANDLE,13};
    explicit Signal(VkDevice d):device(d){
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type.semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,&type};
        vk(vkCreateSemaphore(device,&ci,nullptr,&point.timeline),"create pending publication");
    }
    void release(){
        VkSemaphoreSignalInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
        info.semaphore=point.timeline;
        info.value=point.value;
        vk(vkSignalSemaphore(device,&info),"release pending publication");
    }
    ~Signal(){vkDestroySemaphore(device,point.timeline,nullptr);}
};

void delivery(){
    FixedPublication pending,display;
    Signals source;
    ContactMemory contact;
    EventState feedback{.capture=true};
    StepTotals totals;
    bool cut=true;
    for(unsigned i=1;i<=4;++i){
        ++totals.steps;
        contact.grasp=.1f*float(i);
        feedback.style=int(i);
        source.push({EventType::Marker,i,epoch,double(i)/hz,i});
        pending.levels(i,{},contact,totals,feedback,cut,source);
        check(!feedback.capture&&!cut&&!source.count,"retained producer edges");
    }
    pending.deliver(display);
    check(display.tick==4&&display.totals.steps==4&&display.contact.grasp==.4f&&display.feedback.style==4,
          "mixed fixed levels");
    check(display.feedback.capture&&display.cut&&display.events.count==4,"lost pulse on skipped tick");
    for(size_t i=0;i<4;++i)
        check(display.events.items[i].value==i+1,"reordered edges");
    display.feedback.capture=display.cut=false;
    display.events.count=0;
    pending.deliver(display);
    check(!display.feedback.capture&&!display.cut&&!display.events.count,"duplicated pulse");
    for(size_t i=0;i<source.items.size()+3;++i)source.push({EventType::Touch});
    source.transfer(pending.events);
    source.push({EventType::Release});
    source.transfer(pending.events);
    pending.deliver(display);
    check(display.events.count==display.events.items.size()&&display.events.missed==4&&!source.missed,
          "unreported event overflow");
}

// Two native producers can share every logical time coordinate. A lease
// from a sibling still cannot be used as the fallback on a late frame.
void sameTime(const PhysicsDevice& d){
    SimulationStream local(d,world(),{});
    SimulationStream sibling(local,world(),{});
    Live live(epoch,hz,local.latest());
    Live::Sample wrong{.current=sibling.latest(),.epoch=epoch};
    const auto original=wrong.current;
    check(wrong.current->world!=local.latest()->world&&wrong.tick()==local.latest()->state.tick&&
          wrong.current->sequence==local.latest()->sequence,"expected colliding local ordinals");
    check(live.select(wrong,epoch,0)==Pick::OldEpoch&& &*wrong.current==&*original,
          "same-tick lease from a different producer accepted");
    Live::Sample first,second;
    check(live.select(first,epoch,0)==Pick::Fresh&&live.select(second,epoch,0)==Pick::Fresh,"reader admission");
    check(local.step({}).status==PhysicsCommitStatus::Published,"separate reader advance");
    live.publish({.epoch=epoch,.tick=1},local.latest());
    check(live.select(first,epoch,1)==Pick::Fresh&&live.select(second,epoch,0)==Pick::Future&&
          first.tick()==1&&second.tick()==0,"readers lost independent horizons");
    check(live.select(first,epoch,0)==Pick::OldEpoch,"held sample newer than the requested time");
    check(live.select(second,epoch,1)==Pick::Fresh&& &*first.current==&*second.current,"two leases diverged");
    check(live.select(wrong,epoch,0)==Pick::OldEpoch,"future result bypassed held lease validation");
}

void retained(const PhysicsDevice& d,PublicationDraw& draw){
    SimulationStream stream(d,world(),{.pairReaders=2,.keepPrevious=true});
    Signal signal(d.device);
    std::promise<void> release;
    std::atomic_uint phase{};
    Live live(epoch,hz,stream.latest());
    Live::Sample selected;
    uint64_t sidecar=0,visible=0;
    auto sample=[&](uint64_t limit){
        return live.select(selected,epoch,limit,[&]()noexcept{visible=sidecar;});
    };
    check(sample(0)==Pick::Fresh&&selected.tick()==0,"missing initial sample");
    check(live.select(selected,epoch-1,0)==Pick::OldEpoch,"stale epoch");
    live.start([&](const Live::Step& step,InputWindow inputs,InputHistory&){
        if(step.tick==2){
            phase.store(1);
            check(release.get_future().wait_for(5s)==std::future_status::ready,"solver had to time out");
        }
        check(inputs.now.desktop.timestamp<=step.seconds+1.e-9,"future input");
        auto previous=stream.latest();
        const auto r=stream.step({});
        check(r.status==PhysicsCommitStatus::Published,"step did not publish");
        if(step.tick==3)phase.store(2);
        live.publish(step,stream.latest(),std::move(previous),step.tick==3?signal.point:gpu::TimelinePoint{},
                     [&]()noexcept{sidecar=step.tick;});
        if(step.tick==3)phase.store(3);
    });
    auto advance=[&](uint64_t tick){
        eventually([&]{sample(tick);return selected.tick()==tick;},"missed publication");
        check(visible==tick&&selected.previous.canBlendTo(selected.current),"receipt mismatch");
        check(selected.producedFrame==tick,"wrong poll for fixed step");
        std::printf("accepted=%llu work_ms=%.4f signal_ms=%.4f late_ms=%.4f\n",
                    static_cast<unsigned long long>(tick),selected.workMs,selected.signalMs,selected.lateMs);
    };
    auto hold=[&](uint64_t tick){
        const auto stable=selected.current;
        const auto started=Clock::now();
        for(unsigned i=0;i<8;++i){
            std::this_thread::sleep_until(started+i*11111us);
            const auto before=Clock::now();
            check(sample(tick+1+i)==Pick::Unchanged,"incomplete step reached display");
            const auto after=Clock::now();
            check(visible==tick&&selected.tick()==tick&& &*selected.current==&*stable,"lost immutable pair");
            draw.verify(selected.current->state,{});
            std::printf("display=%u tick=%llu seq=%llu age_ms=%.3f select_ms=%.6f draw_readback_ms=%.4f\n",
                        i,static_cast<unsigned long long>(selected.tick()),
                        static_cast<unsigned long long>(selected.current->sequence),
                        std::chrono::duration<double,std::milli>(after-selected.completed).count(),
                        std::chrono::duration<double,std::milli>(after-before).count(),
                        std::chrono::duration<double,std::milli>(Clock::now()-after).count());
        }
        const double elapsed=std::chrono::duration<double,std::milli>(Clock::now()-started).count();
        check(elapsed>70.,"did not cross a display period");
        std::printf("held=%llu draws=8 wall_ms=%.4f max_select_ms=%.6f\n",
                    static_cast<unsigned long long>(tick),elapsed,live.stats().maxAcquireMs);
    };
    check(live.offer(at(1)),"queue");
    advance(1);
    check(live.offer(at(2)),"queue");
    eventually([&]{live.check();return phase.load()==1;},"no blocked solver");
    hold(1);
    check(phase.load()==1,"solver released early");
    release.set_value();
    advance(2);
    check(selected.workMs>70.,"solver did not stall");
    check(live.offer(at(3)),"queue");
    eventually([&]{live.check();return phase.load()==2;},"no pending signal");
    hold(2);
    check(phase.load()==2&&signal.point.query(d.device)==VK_NOT_READY,"early signal");
    signal.release();
    eventually([&]{live.check();return phase.load()==3;},"writer did not recover");
    check(sample(2)==Pick::Future&&visible==2,"future receipt visible");
    advance(3);
    check(selected.signalMs>70.,"no device wait");
    draw.verify(selected.current->state,{});
    live.stop();
    live.check();
    check(live.stats().maxLagTicks==8&&live.stats().skipped==0,"wrong lag");
    bool stale=false;
    try{live.publish({.epoch=epoch,.tick=3},selected.current);}
    catch(const std::logic_error&){stale=true;}
    check(stale,"duplicate publication accepted");

    // A CPU cache hit cannot bypass queue order. Stall ALL_COMMANDS in a
    // prior submission, then draw a fully retired sample on the same queue.
    // The independent host release must not need the queue or the readback.
    Signal gate(d.device);
    VkTimelineSemaphoreSubmitInfo values{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    values.waitSemaphoreValueCount=1;
    values.pWaitSemaphoreValues=&gate.point.value;
    const VkPipelineStageFlags wait=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo pending{VK_STRUCTURE_TYPE_SUBMIT_INFO,&values};
    pending.waitSemaphoreCount=1;
    pending.pWaitSemaphores=&gate.point.timeline;
    pending.pWaitDstStageMask=&wait;
    std::promise<void> entering;
    auto unstick=std::async(std::launch::async,[&]{
        entering.get_future().wait_for(1s);
        std::this_thread::sleep_for(85ms);
        const auto time=Clock::now();
        gate.release();
        return time;
    });
    {
        std::lock_guard lock(*d.queueMutex);
        vk(vkQueueSubmit(d.queue,1,&pending,VK_NULL_HANDLE),"queue wait ahead of draw");
    }
    check(gate.point.query(d.device)==VK_NOT_READY,"no queue stall");
    const auto start=Clock::now();
    entering.set_value();
    const auto selection=sample(4);
    const auto picked=Clock::now();
    draw.verify(selected.current->state,{});
    const auto completed=Clock::now();
    const auto signaled=unstick.get();
    check(selection==Pick::Unchanged&&completed>=signaled,"shared queue bypassed ALL_COMMANDS");
    std::printf("queue_gate=shared tick=3 select_ms=%.5f wait_draw_readback_ms=%.4f completed_after_gate_ms=%.4f\n",
                std::chrono::duration<double,std::milli>(picked-start).count(),
                std::chrono::duration<double,std::milli>(completed-picked).count(),
                std::chrono::duration<double,std::milli>(completed-signaled).count());
}

void clocked(const PhysicsDevice& d){
    SimulationStream stream(d,world(),{.pairReaders=2,.keepPrevious=true});
    RealtimeTrace record(4);
    Live live(epoch,hz,stream.latest(),6,&record);
    Live::Sample display;
    check(live.select(display,epoch,0)==Pick::Fresh,"initial clock");
    std::atomic_uint ticks{};
    live.start([&](const Live::Step& step,InputWindow,InputHistory&){
        check(step.started>=step.deadline,"autonomous solver ran early");
        auto previous=stream.latest();
        check(stream.step({}).status==PhysicsCommitStatus::Published,"clocked solve");
        live.publish(step,stream.latest(),previous);
        ++ticks;
    });
    auto anchor=at(0,false);
    check(live.offer(anchor),"first observation");
    eventually([&]{live.check();return ticks==6;},"no display-independent progress");
    live.stop();
    live.check();
    check(live.select(display,epoch,6)==Pick::Fresh&&display.tick()==6&&live.stats().skipped==5,
          "clock ceiling or skipped publications");
    check(display.completed-anchor.wall>=50ms,"unpaced writer");
    check(record.count()==6&&record.dropped()==2,"step trace blocked on capacity or hid missing entries");
}

// Forecasts are bounds on speculative progress, not new solver rates.
// Backdate the observation so deadline pacing alone cannot satisfy the test.
void forecast(const PhysicsDevice& d){
    SimulationStream stream(d,world(),{});
    Live live(epoch,hz,stream.latest(),8);
    std::atomic_uint ticks{};
    live.start([&](const Live::Step& step,InputWindow window,InputHistory&){
        check(window.now.desktop.timestamp<=step.seconds+1.e-9,"future forecast input");
        if(step.tick<5)check(!window.now.desktop.grip,"forecast used input before its timestamp");
        else check(window.now.desktop.grip,"forecast lost eligible input");
        ++ticks;
    });
    auto issue=[&](uint64_t tick,uint64_t horizon,bool paused=false){
        auto obs=at(tick,paused);
        obs.wall-=1s;
        obs.predictedThrough=horizon;
        obs.inputs.desktop.grip=tick>=5;
        check(live.offer(obs),"forecast queue full");
    };
    auto hold=[&](unsigned count){
        eventually([&]{live.check();return ticks>=count;},"did not reach forecast");
        std::this_thread::sleep_for(25ms);
        live.check();
        check(ticks==count,"solver passed the external display horizon");
    };
    issue(0,1);
    hold(1);
    // Missing display predictions must not strand the writer at tick one.
    issue(5,7,true);
    hold(5);
    issue(5,6);
    hold(6);
    issue(6,8);
    eventually([&]{live.check();return ticks==8;},"writer did not resume after forecast");
    live.stop();
    live.check();
}

void overloaded(const PhysicsDevice& d){
    SimulationStream stream(d,world(),{});
    std::atomic_uint seen{};
    Live live(epoch,hz,stream.latest(),6);
    auto held=at(1,false);
    held.inputs.desktop.hand=held.inputs.desktop.grip=true;
    held.inputs.controller.hand=held.inputs.controller.grip=true;
    held.inputs.controller.source=Owner::Controller;
    for(unsigned i=0;i<64;++i)check(live.offer(held),"early queue saturation");
    // There may be no further display poll after loss of focus. Both this
    // release and the final paused level must reach the writer on their own.
    auto released=held;
    released.inputs.desktop.timestamp=2./hz;
    released.inputs.desktop.grip=false;
    released.inputs.controller.grip=false;
    released.inputs.controllerRelease=released.inputs.controller.cancelled=true;
    released.cut=true;
    held.inputs.desktop.timestamp=2./hz;
    held.frame=66;
    held.paused=true;
    check(!live.offer(released)&&!live.offer(held),"producer blocked on saturation");
    check(live.stats().backpressure==2,"missing overload count");
    live.start([&](const Live::Step& step,InputWindow window,InputHistory&){
        if(step.tick==1)check(!window.now.desktopRelease&&!step.cut,"future release");
        if(step.tick==2){
            check(step.frame==66&&window.now.desktopRelease&&window.now.desktop.grip&&step.cut,
                  "lost last release/cut without another poll");
            check(window.now.controllerRelease&&window.now.controller.grip&&window.now.controller.cancelled,
                  "lost controller cancellation during saturation");
        }
        if(step.tick==3)check(!window.now.desktopRelease&&!window.now.controllerRelease&&
                             !window.now.controller.cancelled&&!step.cut,"duplicate release after resume");
        ++seen;
    });
    eventually([&]{live.check();return seen>=2;},"did not consume paused overflow");
    std::this_thread::sleep_for(100ms);
    live.check();
    check(seen==2,"autonomous clock ignored final pause");
    held.inputs.desktop.timestamp=3./hz;
    ++held.frame;
    check(live.offer(held),"queue did not recover");
    eventually([&]{live.check();return seen==3;},"failed to resume");
    live.stop();
    live.check();
    bool regressed=false;
    try{live.offer(at(0));}catch(const std::invalid_argument&){regressed=true;}
    check(regressed,"regressing clock");
    bool restart=false;
    try{live.start([](const Live::Step&,InputWindow,InputHistory&){});}catch(const std::logic_error&){restart=true;}
    check(restart,"reusing stopped writer");
}

// Force overlapping producer and consumer access to the saturated tail.
// A unique final timestamp makes a lost last wake observable without a retry.
void pressureRace(const PhysicsDevice& d){
    SimulationStream stream(d,world(),{});
    constexpr uint64_t steps=256, polls=steps*256;
    Live live(epoch,hz,stream.latest(),steps+1);
    std::atomic_uint64_t seen{};
    auto send=[&](uint64_t n){
        auto input=at(n/256+1);
        input.frame=n;
        input.inputs.desktop.yaw=float(n);
        input.inputs.left.position.z=-float(n);
        live.offer(input);
    };
    for(uint64_t n=0;n<257;++n)send(n);
    live.start([&,prior=uint64_t{}](const Live::Step& step,InputWindow window,InputHistory&)mutable{
        check(step.frame>=prior&&step.frame/256+1<=step.tick&&window.now.desktop.yaw==float(step.frame)&&
              window.now.left.position.z==-float(step.frame),"torn, regressing or future observation");
        prior=step.frame;
        if(step.tick==steps+1)check(step.frame==polls,"missing last poll");
        seen=step.tick;
    });
    for(uint64_t n=257;n<=polls;++n)send(n);
    eventually([&]{live.check();return seen==steps+1;},"writer stranded after input burst");
    live.stop();
    live.check();
    const auto& s=live.stats();
    check(s.polls==polls+1&&s.peakPolls<=64&&s.backpressure,"unbounded input buffering");
    std::printf("polls=%llu pressure=%llu queued=%llu final=%llu\n",
                (unsigned long long)s.polls,(unsigned long long)s.backpressure,
                (unsigned long long)s.peakPolls,(unsigned long long)seen.load());
}

void cancellation(const PhysicsDevice& d){
    SimulationStream stream(d,world(),{});
    Signal pending(d.device);
    std::atomic_bool entered{},published{};
    Live live(epoch,hz,stream.latest());
    live.start([&](const Live::Step& step,InputWindow,InputHistory&){
        stream.step({});
        entered=true;
        published=live.publish(step,stream.latest(),{},pending.point);
    });
    live.offer(at(1));
    eventually([&]{live.check();return entered.load();},"writer did not enter wait");
    live.stop();
    live.check();
    check(!published,"cancelled publication");
    Live failure(epoch,hz,stream.latest());
    failure.start([](const Live::Step&,InputWindow,InputHistory&){throw std::logic_error("injected");});
    failure.offer(at(2));
    eventually([&]{
        try{failure.check();}catch(const std::logic_error& e){return std::string(e.what())=="injected";}
        return false;
    },"silent writer failure");
}
} // namespace

int main(int argc,char** argv) try {
    check(argc==1 || (argc==2 && !std::strcmp(argv[1],"--validation")),"invalid option");
    {
        delivery();
        TestDevice device;
        device.init(argc==2);
        PublicationDraw draw(device.borrowed);
        draw.init();
        sameTime(device.borrowed);
        retained(device.borrowed,draw);
        clocked(device.borrowed);
        forecast(device.borrowed);
        overloaded(device.borrowed);
        pressureRace(device.borrowed);
        cancellation(device.borrowed);
    }
    check(!validationErrors && !validationWarnings,"Vulkan diagnostics");
    std::puts("PASS realtime simulation");
    return 0;
} catch(const std::exception& error) {
    std::fprintf(stderr,"FAIL %s\n",error.what());
    return 1;
}
