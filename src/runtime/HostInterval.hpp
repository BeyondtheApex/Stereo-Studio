#pragma once
#include <cstdint>
#include <ostream>

namespace studio {

// Two boundary snapshots for a metrics run. No worker, periodic sampler,
// per-tick counter, virtual call or shader dependency. The interval includes
// submission of measured samples, excludes startup and final draining, and
// can include work still retiring from the last warmup frame.
class HostInterval final {
#ifdef _WIN32
    // Scope 1 (unversioned) sampled process then thread at both ends.
    // Scope 2 nests thread counters within the process measurement.
    static constexpr unsigned scopeVersion=2;
    enum class Edge {Begin,End};
    struct Point {
        uint64_t processUser{},processKernel{},processCycles{};
        uint64_t threadUser{},threadKernel{},threadCycles{};
        uint64_t workingSet{},privateUsage{};
        uint64_t threadCreated{};
        uint32_t faults{},threadId{};
        bool valid{};
    };
    static Point read(Edge) noexcept;
    Point first{},last{};
    uint64_t beginFrame{},endFrame{};
    bool active{},finished{};
public:
    void begin(uint64_t frame) noexcept{
        if(active||finished)return;
        beginFrame=frame;
        first=read(Edge::Begin);
        active=true;
    }
    void end(uint64_t frame) noexcept{
        if(!active)return;
        last=read(Edge::End);
        endFrame=frame;
        active=false;
        finished=true;
    }
    void report(std::ostream& out)const{
        if(!finished||endFrame<=beginFrame)return;
        out<<"host_interval first="<<beginFrame<<" frames="<<(endFrame-beginFrame);
        const auto nested=[](uint64_t p0,uint64_t p1,uint64_t t0,uint64_t t1){
            return p1>=p0&&t1>=t0&&p1-p0>=t1-t0;
        };
        const bool valid=first.valid&&last.valid&&first.threadId==last.threadId&&
            first.threadCreated==last.threadCreated&&last.faults>=first.faults&&
            nested(first.processUser,last.processUser,first.threadUser,last.threadUser)&&
            nested(first.processKernel,last.processKernel,first.threadKernel,last.threadKernel)&&
            nested(first.processCycles,last.processCycles,first.threadCycles,last.threadCycles);
        out<<" available="<<(valid?1:0)<<" scope_version="<<scopeVersion;
        if(!valid){out<<'\n';return;}
        out<<" process_user_100ns="<<(last.processUser-first.processUser)
           <<" process_kernel_100ns="<<(last.processKernel-first.processKernel)
           <<" process_cycles="<<(last.processCycles-first.processCycles)
           <<" main_user_100ns="<<(last.threadUser-first.threadUser)
           <<" main_kernel_100ns="<<(last.threadKernel-first.threadKernel)
           <<" main_cycles="<<(last.threadCycles-first.threadCycles)
           <<" page_faults="<<(last.faults-first.faults)
           <<" initial_resident_bytes="<<first.workingSet<<" final_resident_bytes="<<last.workingSet
           <<" initial_private_bytes="<<first.privateUsage<<" final_private_bytes="<<last.privateUsage<<'\n';
    }
#else
public:
    void begin(uint64_t) noexcept{}
    void end(uint64_t) noexcept{}
    void report(std::ostream&)const{}
#endif
};
} // namespace studio
