#pragma once
#include "SimulationInput.hpp"
#include "RealtimeTrace.hpp"
#include "gpu/Timeline.hpp"
#include "resources/Simulation.hpp"
#include <rigtorp/SPSCQueue.h>
#include <array>
#include <atomic>
#include <chrono>
#include <exception>
#include <optional>
#include <utility>
#include <type_traits>
#include <mutex>
#include <semaphore>
#include <stop_token>
#include <thread>

namespace studio {

// The fixed-step writer owns its scene and runs outside the presentation
// graph. A presentation need not join a late or blocked solver.
class RealtimeSimulation final {
public:
    using Observations=rigtorp::SPSCQueue<devices::Poll>;
    using Wall=std::chrono::steady_clock;
    using Time=Wall::time_point;
    struct Observation {
        Inputs inputs;
        uint64_t frame{};
        bool paused{},cut{};
        Time wall{Wall::now()};
        // An external display clock may advance more slowly than the host.
        // Without a forecast the clock keeps running independently.
        uint64_t predictedThrough{UINT64_MAX};
        Time offered{}; // diagnostic stamp, independent of the prediction anchor
        double seconds()const noexcept {return inputs.desktop.timestamp;}
    };
    struct Step {
        uint64_t epoch{},tick{},frame{};
        double seconds{};
        bool cut{};
        Time deadline{},started{};
        std::stop_token stop;
    };
    struct Sample {
        PhysicsRead current,previous;
        uint64_t epoch{},producedFrame{};
        uint64_t tick()const noexcept {return current?current->state.tick:0;}
        Time started{},completed{};
        double workMs{},signalMs{},lateMs{};
    };
    using Result=resources::Selection;
    struct Stats {
        uint64_t polls{},backpressure{},peakPolls{},fresh{},held{},contended{},future{},skipped{};
        uint64_t maxLagTicks{};
        double maxAcquireMs{};
    };
private:
    // The input queue holds plain copies. Producer and consumer never
    // dereference one another's mutable input, profile or command buffer.
    static constexpr size_t inputCapacity=64;
    const uint64_t epoch,firstTick,lastTick;
    const double rate;
    const resources::Series series;
    rigtorp::SPSCQueue<Observation> inbox{inputCapacity};
    std::counting_semaphore<> messages{0};
    // Preserve the FIFO. When it fills, reserve one wake for the latest
    // observation behind it. A display going idle need never poll again.
    // Each endpoint owns one packet. The third packet is either spare or
    // the queued tail. Its dirty bit also owns the single extra wake.
    struct Overflow {
        static constexpr unsigned queued=4;
        static_assert(std::atomic<unsigned>::is_always_lock_free);
        std::array<Observation,3> slots{};
        std::atomic<unsigned> middle{2};
        unsigned writing=0,reading=1;
        bool offered{}; // producer only

        bool replace(const Observation& sample) noexcept {
            if(!offered)return false;
            unsigned prior=middle.load(std::memory_order_acquire);
            if(prior&queued){
                auto& value=slots[writing];
                value=sample;
                const auto& old=slots[prior^queued];
                auto& now=value.inputs;
                const auto& prev=old.inputs;
                now.desktopRelease|=prev.desktopRelease||(prev.desktop.hand&&prev.desktop.grip&&
                                    (!now.desktop.hand||!now.desktop.grip));
                now.controllerRelease|=prev.controllerRelease||(prev.controller.hand&&prev.controller.grip&&
                                       (!now.controller.hand||!now.controller.grip));
                now.controller.cancelled|=prev.controller.cancelled;
                value.cut|=old.cut;
                // If the writer took this packet, its edges were delivered.
                // Enqueue the original sample instead of replaying them.
                if(middle.compare_exchange_strong(prior,writing|queued,std::memory_order_acq_rel)){
                    writing=prior^queued;
                    return true;
                }
            }
            offered=false;
            return false;
        }
        void begin(const Observation& value) noexcept {
            slots[writing]=value;
            writing=middle.exchange(writing|queued,std::memory_order_acq_rel);
            offered=true;
        }
        bool take(std::optional<Observation>& value) noexcept {
            const auto prior=middle.exchange(reading,std::memory_order_acq_rel);
            if(!(prior&queued))return false;
            reading=prior^queued;
            value.emplace(slots[reading]);
            return true;
        }
    } overflow;
    bool desktopGrip{},controllerGrip{};
    double lastTime{};
    Stats stats_;
    mutable std::mutex receipt;
    Sample ready;
    std::exception_ptr failure;
    bool started{};
    RealtimeTrace* const steps;
    Observations* const log;
    uint64_t missed{};
    RealtimeTrace::Row* activeStep{};
    std::jthread task;

    static double ms(Time a,Time b) noexcept {return std::chrono::duration<double,std::milli>(b-a).count();}
    static Time deadline(Time anchor,double offset)noexcept{
        return anchor+std::chrono::ceil<Wall::duration>(std::chrono::duration<double>(offset));
    }
    void report(std::exception_ptr error)noexcept{
        std::lock_guard lock(receipt);
        failure=std::move(error);
    }

    template<class F>void run(std::stop_token stop,F& solve){
        StepInputs batch;
        auto& history=batch.history;
        uint64_t tick=firstTick;
        Observation held{.paused=true};
        size_t drained=0;
        Time fetched{},taken{};
        RealtimeTrace::Parking parking;
        const auto elapsed=[](Time a,Time b){
            return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(b-a).count());
        };
        std::optional<Observation> next;
        auto fetch=[&]{
            if(stop.stop_requested())return;
            // Construct from the source once. Default construction would also
            // sample a new wall clock before immediately overwriting it.
            const auto take=[&](const Observation& value)noexcept{next.emplace(value);};
            if(!inbox.try_consume(take)&&!overflow.take(next))
                throw std::logic_error("Missing timed observation");
            if(steps){
                fetched=Wall::now();
                ++parking.observations;
            }
        };
        while(!stop.stop_requested()){
            if(!next&&drained<=inputCapacity&&messages.try_acquire())fetch();
            if(stop.stop_requested())return;
            if(tick>=lastTick)return;
            const auto at=double(tick+1)/rate;
            if(next&&next->seconds()<=at+1.e-9){
                batch.replace(held.inputs,epoch,next->cut);
                held=*next;
                if(log&&!log->try_emplace(tick+1,held.inputs,held.cut))++missed;
                taken=fetched;
                next.reset();
                ++drained;
                continue;
            }
            // An observation beyond this step wakes catch-up but its input
            // is ineligible. Always use the most recent eligible levels.
            if(!next&&(tick>=held.predictedThrough||
                       (held.paused&&timeTick(held.seconds(),rate)<=tick))){
                drained=0;
                const auto before=steps?Wall::now():Time{};
                messages.acquire();
                if(steps){
                    parking.inputWaitNs+=elapsed(before,Wall::now());
                    ++parking.notifications;
                }
                fetch();
                continue;
            }
            const auto& anchor=next?*next:held;
            const auto due=deadline(anchor.wall,at-anchor.seconds());
            if(!next&&due>Wall::now()){
                drained=0;
                const auto before=steps?Wall::now():Time{};
                const bool notified=messages.try_acquire_until(due);
                if(steps){
                    parking.timerWaitNs+=elapsed(before,Wall::now());
                    if(notified)++parking.notifications;
                    else ++parking.timers;
                }
                if(notified)fetch();
                continue;
            }
            const auto window=history.begin(held.inputs,epoch,true);
            Step step{epoch,++tick,held.frame,at,batch.takeCut(),due,Wall::now(),stop};
            if(steps){
                const auto& sample=*ready.current;
                activeStep=steps->begin(epoch,sample.world,sample.state.generation,
                                        step.tick,step.frame,due,step.started);
                if(activeStep){
                    activeStep->offered=held.offered;
                    activeStep->taken=taken;
                    activeStep->parking=std::exchange(parking,{});
                }
            }
            solve(step,window,history);
            if(activeStep){
                activeStep->returned=Wall::now();
                activeStep=nullptr;
            }
            batch.completed(window,held.inputs);
            drained=0;
        }
    }
public:
    RealtimeSimulation(uint64_t generation,double hz,const PhysicsRead& initial,
                       uint64_t ceiling=UINT64_MAX,RealtimeTrace* trace=nullptr,Observations* polls=nullptr)
        :epoch(generation),firstTick(initial?initial->state.tick:0),lastTick(ceiling),rate(hz),
         series(resources::publication(initial).version),steps(trace),log(polls) {
        if(!epoch||!series.owns(resources::publication(initial).version)||!std::isfinite(rate)||rate<=0||firstTick>lastTick)
            throw std::invalid_argument("Invalid simulation clock");
        // Admission is cold. Never hand the reader an unverified boot slot.
        if(initial->ready&&initial->ready.wait(initial->device,5'000'000'000ull)!=VK_SUCCESS)
            throw std::runtime_error("Initial simulation publication is not ready");
        ready.current=initial;
        ready.epoch=epoch;
        ready.completed=ready.started=Wall::now();
    }
    RealtimeSimulation(const RealtimeSimulation&)=delete;
    RealtimeSimulation& operator=(const RealtimeSimulation&)=delete;
    ~RealtimeSimulation(){stop();}
    template<class F>void start(F solve){
        if(started)throw std::logic_error("Simulation writer already active");
        task=std::jthread([this,callback=std::move(solve)](std::stop_token stop)mutable{
            try{run(stop,callback);}catch(...){report(std::current_exception());}
        });
        started=true;
    }
    // Only shutdown or explicit world replacement joins. Signal cancellation
    // before releasing the wake-up so it cannot be mistaken for an input.
    void stop()noexcept{
        if(!task.joinable())return;
        task.request_stop();
        messages.release();
        task.join();
    }
    void check()const{
        std::lock_guard guard(receipt);
        if(failure)std::rethrow_exception(failure);
    }
    const Stats& stats()const noexcept{return stats_;}
    double frequency()const noexcept{return rate;}
    uint64_t missedPolls()const noexcept{return missed;} // after stop only

    // False counts backpressure. The newest levels, releases, pause and
    // discontinuity still have a guaranteed path to the simulation thread.
    bool offer(Observation sample){
        if(!std::isfinite(sample.seconds())||sample.seconds()<0||sample.seconds()+1.e-9<lastTime)
            throw std::invalid_argument("Regressing realtime display clock");
        ++stats_.polls;
        lastTime=sample.seconds();
        if(steps)sample.offered=Wall::now();
        if(overflow.replace(sample)){
            ++stats_.backpressure;
            return false;
        }
        const auto& input=sample.inputs;
        const bool desktop=input.desktop.hand&&input.desktop.grip;
        const bool controller=input.controller.hand&&input.controller.grip;
        const bool accepted=inbox.try_push(sample);
        if(accepted){
            stats_.peakPolls=std::max<uint64_t>(stats_.peakPolls,inbox.size());
        }else{
            sample.inputs.desktopRelease|=desktopGrip&&!desktop;
            sample.inputs.controllerRelease|=controllerGrip&&!controller;
            overflow.begin(sample);
            ++stats_.backpressure;
        }
        desktopGrip=desktop;
        controllerGrip=controller;
        messages.release();
        return accepted;
    }
    // Writer only. Accounting inside the solve is inclusive: queue/SDK
    // timings can overlap and must not be added to wall-clock duration.
    void account(RealtimeTrace::Producer costs)noexcept{
        if(activeStep)activeStep->producer=costs;
    }

    void device(const Physics& solver)noexcept{
        if(activeStep)steps->device(*activeStep,solver);
    }

    // Writer only. Publication may need an asynchronous producer's device
    // point. Waiting happens outside both the queue mutex and receipt lock.
    // The sample's own completion is mandatory. The extra point may only
    // add another prerequisite. It never replaces the solver's completion.
    template<class Commit>
    bool publish(const Step& step,PhysicsRead read,PhysicsRead previous,
                 gpu::TimelinePoint point,Commit&& commit) {
        static_assert(std::is_nothrow_invocable_v<Commit>);
        if((point.timeline!=VK_NULL_HANDLE)!=(point.value!=0)||step.epoch!=epoch||
           !series.owns(resources::publication(read).version)||read->state.tick!=step.tick||
           (previous&&!previous.canBlendTo(read)))
            throw std::logic_error("Wrong realtime publication");
        const auto solved=Wall::now();
        if(activeStep){
            activeStep->sequence=read->sequence;
            activeStep->solved=solved;
        }
        for(auto completion:{read->ready,point}){
            if(!completion)continue;
            if(activeStep)++activeStep->queries;
            auto status=completion.query(read->device);
            while(status==VK_NOT_READY||status==VK_TIMEOUT){
                if(step.stop.stop_requested())return false;
                status=completion.wait(read->device,1000000);
                if(activeStep){
                    ++activeStep->waits;
                    activeStep->timeouts+=status==VK_TIMEOUT;
                }
            }
            if(status!=VK_SUCCESS)throw std::runtime_error("Producer readiness check failed");
        }
        if(step.stop.stop_requested())return false;
        auto stamp=Wall::now();
        Sample value{std::move(read),std::move(previous),epoch,step.frame,step.started,stamp,
                     ms(step.started,solved),ms(solved,stamp),std::max(0.,ms(step.deadline,stamp))};
        {
            std::lock_guard lock(receipt);
            if(series.select(resources::publication(ready.current),resources::publication(value.current),
                             lastTick)!=Result::Fresh)
                throw std::logic_error("Stale simulation publication");
            if(activeStep)activeStep->locked=Wall::now();
            commit();
            std::swap(ready,value);
            if(activeStep)activeStep->installed=Wall::now();
        }
        if(activeStep)activeStep->ready=stamp;
        return true;
    }
    bool publish(const Step& step,PhysicsRead read,PhysicsRead previous={},gpu::TimelinePoint point={}){
        return publish(step,std::move(read),std::move(previous),point,[]()noexcept{});
    }

    // Reader only. A held sample and its lower interpolation endpoint remain
    // leased through GPU retirement, including repeated display frames.
    template<class Consume>
    Result select(Sample& display,uint64_t generation,uint64_t limit,Consume&& consume) {
        static_assert(std::is_nothrow_invocable_v<Consume>);
        const auto retained=resources::publication(display.current);
        if(generation!=epoch||(display.current&&display.epoch!=epoch)||!series.usable(retained,limit))
            return Result::OldEpoch;
        const auto start=Wall::now();
        auto pick=[&]{
            std::unique_lock lock(receipt,std::try_to_lock);
            if(!lock){++stats_.contended;return Result::Busy;}
            if(failure)std::rethrow_exception(failure);
            const auto choice=series.select(retained,resources::publication(ready.current),limit);
            if(choice==Result::Future)++stats_.future;
            if(choice!=Result::Fresh)return choice;
            if(display.current)stats_.skipped+=ready.tick()-retained.tick-1;
            display=ready;
            consume();
            return Result::Fresh;
        };
        auto result=pick();
        if(result==Result::Fresh)++stats_.fresh;
        else ++stats_.held;
        if(limit>display.tick())stats_.maxLagTicks=std::max(stats_.maxLagTicks,limit-display.tick());
        stats_.maxAcquireMs=std::max(stats_.maxAcquireMs,ms(start,Wall::now()));
        return result;
    }
    Result select(Sample& display,uint64_t generation,uint64_t limit){
        return select(display,generation,limit,[]()noexcept{});
    }
};
} // namespace studio
