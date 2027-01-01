#pragma once
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <optional>
#include <stop_token>
#include <type_traits>
#include <utility>

namespace studio::jobs {
struct Cancelled final:std::runtime_error {
    Cancelled():std::runtime_error("CPU job cancelled"){}
};
struct Superseded final:std::runtime_error {
    Superseded():std::runtime_error("CPU job result belongs to another generation"){}
};

// A separate, owning API for work which outlives a single synchronous graph.
// Poll and consume the result on the receiving thread. Never wait for pending
// background work from inside a foreground task.
template<class T> class Ticket {
    static_assert(!std::is_reference_v<T>,"Background results must own their data");
    std::future<T> result;
    std::stop_source stop;
    uint64_t generation_;
public:
    Ticket(std::future<T> f,std::stop_source source,uint64_t gen):
        result(std::move(f)),stop(std::move(source)),generation_(gen) {}
    uint64_t generation() const {return generation_;}
    bool ready() const {
        return result.valid()&&result.wait_for(std::chrono::seconds(0))==std::future_status::ready;
    }
    bool cancel() noexcept {return stop.request_stop();}
    // Join before destroying an external owner borrowed by the callback.
    // Reserved for shutdown outside any foreground or background job.
    void waitOnShutdown()const {if(result.valid())result.wait();}
    T take(uint64_t current) {
        if(generation_!=current){cancel();result={};throw Superseded();}
        if(!ready())throw std::logic_error("CPU job unavailable or already consumed");
        // A producer may have finished between the receiver's last poll
        // and cancellation. Never publish its value after the receiver stops.
        if(stop.stop_requested()){result={};throw Cancelled();}
        return result.get();
    }
};

struct Background {
    std::stop_source stop;
    std::move_only_function<void()> run;
};

template<class F> using Result=std::invoke_result_t<std::decay_t<F>&,std::stop_token>;

// Requesting cancellation does not unwind another thread. The callback may
// check its token between chunks. Publication is suppressed if stopped.
template<class F> auto makeBackground(uint64_t generation,F&& callback) {
    using R=Result<F>;
    std::stop_source stop;
    auto body=[fn=std::forward<F>(callback),token=stop.get_token()]() mutable -> R {
        if(token.stop_requested())throw Cancelled();
        if constexpr(std::is_void_v<R>) {
            std::invoke(fn,token);
            if(token.stop_requested())throw Cancelled();
        } else {
            auto value=std::invoke(fn,token);
            if(token.stop_requested())throw Cancelled();
            return value;
        }
    };
    std::packaged_task<R()> task(std::move(body));
    auto receipt=Ticket<R>(task.get_future(),stop,generation);
    return std::pair(std::move(receipt),Background{std::move(stop),[op=std::move(task)]() mutable {op();}});
}
} // namespace studio::jobs
