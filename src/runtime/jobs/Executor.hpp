#pragma once
#include "Plan.hpp"
#include "Background.hpp"

namespace studio::jobs {

// One synchronous invocation. The submitted ranges must exactly partition
// [0, call(id).size()). A backend joins every sink, even after a callback fails.
class Run {
    using Clock=std::chrono::steady_clock;
    Plan& plan_;
    detail::Guard guard_;
    std::span<const Call> calls_;
    std::span<Timing> timings_;
    Clock::time_point epoch_{};

    int64_t stamp() const {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-epoch_).count();
    }
    void record(detail::State& s,int64_t begin,uint32_t worker) const noexcept {
        auto finish=stamp();
        auto prev=s.start.load(std::memory_order_relaxed);
        while(begin<prev&&!s.start.compare_exchange_weak(prev,begin,std::memory_order_relaxed)) {}
        prev=s.end.load(std::memory_order_relaxed);
        while(finish>prev&&!s.end.compare_exchange_weak(prev,finish,std::memory_order_relaxed)) {}
        s.busy.fetch_add(finish-begin,std::memory_order_relaxed);
        s.parts.fetch_add(1,std::memory_order_relaxed);
        if(worker<64)s.workers.fetch_or(uint64_t(1)<<worker,std::memory_order_relaxed);
    }
public:
    Run(Plan& plan,std::span<const Call> calls,std::span<Timing> timings):
        plan_(plan),guard_(plan.inUse_),calls_(calls),timings_(timings) {
        if(!plan.sealed())throw std::logic_error("Jobs run requires a sealed plan");
        if(calls_.size()!=plan.nodes_.size()||(!timings.empty()&&timings.size()!=calls_.size()))
            throw std::invalid_argument("Jobs bindings must match plan size");
        for(Id id=0;id<calls_.size();++id) {
            auto& s=plan_.state_[id];
            s.failed.store(false,std::memory_order_relaxed);
            s.error=nullptr;
            if(!timings.empty()) {
                s.start.store(std::numeric_limits<int64_t>::max(),std::memory_order_relaxed);
                s.end.store(0,std::memory_order_relaxed);
                s.busy.store(0,std::memory_order_relaxed);
                s.parts.store(0,std::memory_order_relaxed);
                s.workers.store(0,std::memory_order_relaxed);
            }
            s.remaining.store(calls_[id].size(),std::memory_order_relaxed);
        }
        if(!timings.empty())epoch_=Clock::now();
    }
    const Plan& plan() const {return plan_;}
    std::unique_ptr<Cache>& cache() {return plan_.cache_;}
    const Call& call(Id id) const {return calls_[id];}

    void execute(Id id,uint32_t a,uint32_t b,uint32_t worker) const noexcept {
        const auto& call=calls_[id];
        auto& s=plan_.state_[id];
        auto begin=timings_.empty()?int64_t(0):stamp();
        try {
            bool blocked=false;
            for(auto parent:plan_.nodes_[id].after) {
                const auto& prev=plan_.state_[parent];
                // Explicitly publish application data independently of any
                // scheduler's internal ready queue and dependency counters.
                if(prev.remaining.load(std::memory_order_acquire)!=0)
                    throw std::logic_error("Jobs executor released a dependency too early");
                blocked|=prev.failed.load(std::memory_order_relaxed);
            }
            if(blocked)s.failed.store(true,std::memory_order_relaxed);
            else if(call.items&&!s.failed.load(std::memory_order_relaxed))
                call.invoke(call.object,a,b,worker);
        } catch(...) {
            if(!s.failed.exchange(true,std::memory_order_relaxed))
                s.error=std::current_exception();
        }
        if(!timings_.empty())record(s,begin,worker);
        s.remaining.fetch_sub(b-a,std::memory_order_acq_rel);
    }

    void finish() const {
        // Stable node order selects the reported exception, independent of
        // worker completion order. Other branches are drained before unwind.
        std::exception_ptr failure;
        for(auto id:plan_.order_) {
            auto& s=plan_.state_[id];
            if(s.remaining.load(std::memory_order_acquire)!=0)
                throw std::logic_error("Jobs executor did not finish every partition");
            if(!timings_.empty()) {
                int64_t ready=0;
                for(auto parent:plan_.nodes_[id].after)ready=std::max(ready,timings_[parent].end);
                timings_[id]={ready,s.start.load(),s.end.load(),s.busy.load(),s.workers.load(),s.parts.load(),
                    s.error?Outcome::Failed:s.failed.load()?Outcome::Skipped:Outcome::Succeeded};
            }
            if(s.error&&!failure)failure=s.error;
            s.error=nullptr;
        }
        if(failure)std::rethrow_exception(failure);
    }
};

// A replacement backend only needs the read-only graph, the call sizes and
// Run::execute. Dispatch must not return or throw with outstanding callbacks.
class Executor {
public:
    virtual ~Executor()=default;
    virtual uint32_t workers() const noexcept=0;  // excludes owner
    virtual std::string_view name() const noexcept=0;
    virtual void dispatch(Run& run)=0;
    // Backends without workers use the same inline fallback as Serial.
    virtual bool room() {return true;}
    virtual void submit(Background&& work) {work.run();}
};
class Serial final: public Executor {
public:
    uint32_t workers() const noexcept override {return 0;}
    std::string_view name() const noexcept override {return "serial";}
    void dispatch(Run& run) override {
        for(auto id:run.plan().order())run.execute(id,0,run.call(id).size(),0);
    }
};

} // namespace studio::jobs

namespace studio {
class Jobs {
    std::thread::id owner=std::this_thread::get_id();
    std::unique_ptr<jobs::Executor> executor;
    bool active{};
    struct Scope {
        Jobs& jobs;
        explicit Scope(Jobs& instance):jobs(instance) {
            if(std::this_thread::get_id()!=jobs.owner)throw std::logic_error("Jobs dispatch from foreign thread");
            if(jobs.active)throw std::logic_error("Nested Jobs dispatch");
            jobs.active=true;
        }
        ~Scope(){jobs.active=false;}
    };
public:
    using Plan=jobs::Plan;
    using Mode=jobs::Mode;
    using Call=jobs::Call;
    using Timing=jobs::Timing;
    using Affinity=jobs::Affinity;
    using Id=jobs::Id;

    // Implemented by Jobs.hpp. A custom executor only needs this header.
    explicit Jobs(int requested);
    explicit Jobs(std::unique_ptr<jobs::Executor> backend):executor(std::move(backend)) {
        if(!executor)throw std::invalid_argument("Jobs requires an executor");
    }
    Jobs(const Jobs&)=delete;
    Jobs& operator=(const Jobs&)=delete;
    uint32_t count() const {return executor->workers();}
    std::string_view backend() const {return executor->name();}
    template<class F> static Call task(F& f) {return Call::task(f);}
    template<class F> static Call range(uint32_t count,uint32_t grain,F& f) {
        return Call::range(count,grain,f);
    }
    void run(Plan& plan,std::span<const Call> calls,Mode mode=Mode::Automatic,std::span<Timing> timings={}) {
        Scope guard(*this);
        jobs::Run run(plan,calls,timings);
        if(mode==Mode::Serial)jobs::Serial{}.dispatch(run);
        else executor->dispatch(run);
        run.finish();
    }
    // Backpressure is reported before moving from the caller's callback.
    // The zero-worker configuration completes synchronously.
    template<class F> auto trySubmit(uint64_t generation,F&& callback)
        -> std::optional<jobs::Ticket<jobs::Result<F>>> {
        Scope guard(*this);
        if(!executor->room())return std::nullopt;
        auto [ticket,work]=jobs::makeBackground(generation,std::forward<F>(callback));
        executor->submit(std::move(work));
        return std::move(ticket);
    }
};
} // namespace studio
