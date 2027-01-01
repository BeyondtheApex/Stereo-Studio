#pragma once
#include "Timing.hpp"
#include "core/Dependencies.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <concepts>
#include <cstdint>
#include <exception>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace studio::jobs {

using Id = uint32_t;
enum class Affinity { Any, Owner };
enum class Mode { Automatic, Serial };
struct Access {
    std::string resource;
    bool write{};
};
inline Access read(std::string name) { return {std::move(name), false}; }
inline Access write(std::string name) { return {std::move(name), true}; }

struct Node {
    std::string name;
    std::vector<Id> after;
    std::vector<Access> access;
    Affinity affinity{};
};

// Deliberately borrowed. The bind functions accept lvalues only. A range owns
// [begin,end) and the last partition may be smaller than its grain.
class Call {
    using Fn = void (*)(const void*,uint32_t,uint32_t,uint32_t);
    const void* object;
    Fn invoke;
    uint32_t items, grain;
    Call(const void* p,Fn f,uint32_t n,uint32_t g):object(p),invoke(f),items(n),grain(g){}
    friend class Run;
    template<class> friend class Schedule;
    template<class F> static F& get(const void* p) {
        return *static_cast<F*>(const_cast<void*>(p));
    }
public:
    template<class F> requires(std::is_object_v<F> && std::invocable<F&>)
    static Call task(F& fn) {
        return {std::addressof(fn), [](const void* p,uint32_t,uint32_t,uint32_t) {
            std::invoke(get<F>(p));
        },1,1};
    }
    template<class F> requires(std::is_object_v<F> && std::invocable<F&,uint32_t,uint32_t,uint32_t>)
    static Call range(uint32_t n,uint32_t grain,F& fn) {
        if(!grain)throw std::invalid_argument("Jobs range requires a nonzero grain");
        return {std::addressof(fn), [](const void* p,uint32_t a,uint32_t b,uint32_t w) {
            std::invoke(get<F>(p),a,b,w);
        },n,grain};
    }
    // The synthetic partition of an empty range publishes completion only.
    uint32_t size() const { return std::max(1u,items); }
    uint32_t minRange() const { return std::min(size(),grain); }
};

// An executor can retain topology-specific objects here. Cache entries may
// outlive an executor and must not own or retain per-dispatch callbacks.
struct Cache { virtual ~Cache()=default; };

namespace detail {
struct alignas(64) State {
    std::atomic<uint32_t> remaining{};
    std::atomic<bool> failed{};
    std::exception_ptr error;
    std::atomic<int64_t> start{}, end{}, busy{};
    std::atomic<uint32_t> parts{};
    std::atomic<uint64_t> workers{};
};

struct Guard {
    std::atomic_flag& inUse;
    explicit Guard(std::atomic_flag& flag):inUse(flag) {
        if(inUse.test_and_set(std::memory_order_acquire))
            throw std::logic_error("Jobs plan already running");
    }
    Guard(const Guard&)=delete;
    ~Guard(){inUse.clear(std::memory_order_release);}
};
} // namespace detail

// A topology is assembled and sealed once, then rebound to a new set of calls
// for each synchronous invocation. Separate plans permit independent runs.
class Plan {
    std::vector<Node> nodes_;
    std::vector<Id> order_;
    std::unique_ptr<detail::State[]> state_;
    std::unique_ptr<Cache> cache_;
    std::atomic_flag inUse_{};
    friend class Run;
    void editable() const {
        if(sealed())throw std::logic_error("Jobs plan already sealed");
    }
    void checkId(Id id) const {
        if(id>=nodes_.size())throw std::invalid_argument("Jobs unknown dependency");
    }
    // Validate only explicit resource declarations. An ordered write publishes
    // to its descendants. Unordered readers may observe the same immutable data.
    void checkAccess(const std::vector<Id>& order) const {
        struct Use { Id id; bool write; };
        std::unordered_map<std::string_view,std::vector<Use>> users;
        std::vector<bool> ancestors;
        std::vector<Id> stack;
        for(auto id:order) {
            bool visited=false;
            for(const auto& access:nodes_[id].access) {
                if(access.resource.empty())throw std::invalid_argument("Jobs empty resource name");
                auto& prior=users[access.resource];
                for(auto use:prior) {
                    if(use.id==id)throw std::invalid_argument("Jobs duplicate access to "+access.resource);
                    if(!use.write&&!access.write)continue;
                    if(!visited) {
                        ancestors.assign(nodes_.size(),false);
                        stack=nodes_[id].after;
                        while(!stack.empty()) {
                            const auto prev=stack.back();stack.pop_back();
                            if(ancestors[prev])continue;
                            ancestors[prev]=true;
                            for(auto dep:nodes_[prev].after)stack.push_back(dep);
                        }
                        visited=true;
                    }
                    if(!ancestors[use.id])throw std::invalid_argument("Unordered jobs "+nodes_[use.id].name+
                        " and "+nodes_[id].name+" access "+access.resource);
                }
                prior.push_back({id,access.write});
            }
        }
    }
public:
    Plan()=default;
    Plan(const Plan&)=delete;
    Plan& operator=(const Plan&)=delete;

    Id add(std::string name,std::initializer_list<Id> after={},Affinity affinity=Affinity::Any,
           std::initializer_list<Access> access={}) {
        return addNode({std::move(name),after,access,affinity});
    }
    Id addNode(Node node) {
        editable();
        if(node.name.empty())throw std::invalid_argument("Jobs empty node name");
        if(nodes_.size()>=std::numeric_limits<Id>::max())throw std::length_error("Too many jobs");
        const auto id=Id(nodes_.size());
        nodes_.push_back(std::move(node));
        return id;
    }
    void depends(Id id,Id predecessor) {
        editable();checkId(id);checkId(predecessor);
        nodes_[id].after.push_back(predecessor);
    }
    void seal() {
        editable();
        auto order=core::dependencyOrder(nodes_);
        checkAccess(order);
        state_=std::make_unique<detail::State[]>(nodes_.size());
        order_=std::move(order);
    }
    bool sealed() const {return bool(state_);}
    std::span<const Node> nodes() const {return nodes_;}
    std::span<const Id> order() const {return order_;}
};

} // namespace studio::jobs
