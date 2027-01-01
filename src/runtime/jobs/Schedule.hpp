#pragma once
#include "Executor.hpp"
#include "FrameProfile.hpp"

namespace studio::jobs {

// Ports describe values in one invocation. Separate storage declarations
// cover aliases and in-place updates across successive values. A producer
// of "ready" on the CPU does not imply completion of any GPU work.
struct Task {
    std::string name;
    std::vector<std::string> inputs,outputs;
    std::vector<Access> storage;
    Affinity affinity{};
    std::vector<std::string> optional;
};
struct Extent {
    uint32_t items{},grain{1};
};

namespace detail {
inline std::unique_ptr<Plan> compile(std::span<const Task> tasks) {
    auto result=std::make_unique<Plan>();
    std::unordered_map<std::string_view,Id> producer;
    for(const auto& t:tasks) {
        const auto id=result->addNode({t.name,{},t.storage,t.affinity});
        for(const auto& key:t.outputs) {
            if(key.empty())throw std::invalid_argument("Empty output of "+t.name);
            if(!producer.emplace(key,id).second)
                throw std::invalid_argument("Duplicate producer of "+key);
        }
    }
    for(Id id=0;id<tasks.size();++id) {
        const auto& t=tasks[id];
        std::unordered_set<std::string_view> inputs;
        std::unordered_set<Id> parents;
        auto consume=[&](const std::string& key,bool required) {
            if(key.empty()||!inputs.insert(key).second)
                throw std::invalid_argument("Invalid or duplicate input of "+t.name);
            const auto it=producer.find(key);
            if(it==producer.end()) {
                if(required)throw std::invalid_argument("Missing producer of "+key+" for "+t.name);
                return;
            }
            // One predecessor can publish several values used by this task.
            if(parents.insert(it->second).second)result->depends(id,it->second);
        };
        for(const auto& key:t.inputs)consume(key,true);
        for(const auto& key:t.optional)consume(key,false);
    }
    result->seal();
    return result;
}
} // namespace detail

// One schedule per world and clock domain. Register any number of native
// systems before activation, then run against a fresh borrowed context.
// Stable task bindings point at the one dispatch cell, never at a previous
// frame's data. The executor joins every partition before the cell is reset.
template<class Context>
class Schedule final {
    struct Range {
        Id id;
        Extent (*size)(const Context&);
    };
    struct Indexed {
        Context** current;
        Id id;
        uint32_t key;
    };
    std::vector<Indexed> indices;
    std::vector<Task> declarations;
    std::vector<Call> calls;
    std::vector<Range> ranges;
    std::unique_ptr<Plan> compiled;
    FrameProfile::Schema names;
    bool usesWorkers{};
    Context* current{};
    std::atomic_flag busy{};

    Id add(Task spec,Call::Fn entry,Extent (*size)(const Context&)) {
        if(compiled)throw std::logic_error("Schedule already compiled");
        if(declarations.size()>=std::numeric_limits<Id>::max())throw std::length_error("Too many tasks");
        const auto id=Id(declarations.size());
        declarations.push_back(std::move(spec));
        try {
            calls.push_back(Call(&current,entry,1,1));
            if(size)ranges.push_back({id,size});
        }catch(...) {
            if(calls.size()>id)calls.pop_back();
            declarations.pop_back();
            throw;
        }
        return id;
    }
    static Context& active(const void* cell)noexcept {
        return **static_cast<Context* const*>(cell);
    }
public:
    Schedule()=default;
    Schedule(const Schedule&)=delete;
    Schedule& operator=(const Schedule&)=delete;

    template<auto Execute> requires std::invocable<decltype(Execute),Context&>
    Id task(Task spec) {
        return add(std::move(spec),[](const void* cell,uint32_t,uint32_t,uint32_t) {
            std::invoke(Execute,active(cell));
        },nullptr);
    }
    // Fixed instance selectors are resolved at activation. The execution
    // cell is shared with ordinary tasks, never with a previous invocation.
    template<auto Execute> requires std::invocable<decltype(Execute),Context&,uint32_t>
    Id task(Task spec,uint32_t key) {
        if(compiled)throw std::logic_error("Schedule already compiled");
        indices.push_back({&current,Id(declarations.size()),key});
        try {
            return add(std::move(spec),[](const void* binding,uint32_t,uint32_t,uint32_t) {
                const auto& item=*static_cast<const Indexed*>(binding);
                std::invoke(Execute,**item.current,item.key);
            },nullptr);
        }catch(...){
            indices.pop_back();
            throw;
        }
    }
    template<auto Execute,auto Size>
        requires std::invocable<decltype(Execute),Context&,uint32_t,uint32_t,uint32_t> &&
                 std::same_as<std::invoke_result_t<decltype(Size),const Context&>,Extent>
    Id range(Task spec) {
        return add(std::move(spec),[](const void* cell,uint32_t a,uint32_t b,uint32_t w) {
            std::invoke(Execute,active(cell),a,b,w);
        },[](const Context& frame) {return std::invoke(Size,frame);});
    }
    void compile() {
        if(compiled)throw std::logic_error("Schedule already compiled");
        auto labels=std::make_shared<FrameProfile::Labels>();
        labels->reserve(declarations.size());
        for(const auto& spec:declarations){
            if(spec.name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")
                !=std::string::npos)throw std::invalid_argument("Invalid task identifier "+spec.name);
            labels->push_back(spec.name);
        }
        compiled=detail::compile(declarations);
        // Bind only after registration stops. No vector growth after this point.
        for(const auto& item:indices)calls[item.id].object=&item;
        usesWorkers=std::ranges::any_of(declarations,[](const Task& t){return t.affinity==Affinity::Any;});
        names=std::move(labels);
    }
    std::span<const Task> tasks()const noexcept{return declarations;}
    const Plan& plan()const {
        if(!compiled)throw std::logic_error("Schedule needs compilation");
        return *compiled;
    }
    FrameProfile::Schema schema()const {
        if(!compiled)throw std::logic_error("Schedule needs compilation");
        return names;
    }
    void dispatch(Jobs& jobs,Context& context,Mode mode,FrameProfile* profile) {
        if(!profile)return run(jobs,context,mode);
        profile->schema=schema();
        profile->nodes.resize(calls.size());
        profile->parallel=usesWorkers&&mode!=Mode::Serial&&jobs.count()>0;
        using Clock=std::chrono::steady_clock;
        const auto start=Clock::now();
        run(jobs,context,mode,profile->nodes);
        profile->dispatch=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count();
    }
    void run(Jobs& jobs,Context& context,Mode mode=Mode::Automatic,std::span<Timing> timings={}) {
        if(!compiled)throw std::logic_error("Schedule needs compilation");
        detail::Guard guard(busy);
        for(const auto& r:ranges) {
            const auto [n,grain]=r.size(context);
            if(!grain)throw std::invalid_argument("Schedule range requires a nonzero grain");
            calls[r.id].items=n;
            calls[r.id].grain=grain;
        }
        struct Clear {
            Context*& cell;
            ~Clear(){cell=nullptr;}
        } clear{current};
        current=&context;
        jobs.run(*compiled,calls,usesWorkers?mode:Mode::Serial,timings);
    }
};

} // namespace studio::jobs
