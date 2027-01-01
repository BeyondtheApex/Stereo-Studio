#include "HostInterval.hpp"
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>

namespace studio {
static uint64_t asUint(FILETIME t) noexcept{
    return (uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime;
}
HostInterval::Point HostInterval::read(Edge edge) noexcept{
    Point p;
    const auto process=GetCurrentProcess();
    const auto thread=GetCurrentThread();
    p.threadId=GetCurrentThreadId();
    FILETIME created{},end{},system{},user{};
    auto processTimes=[&]{
        if(!GetProcessTimes(process,&created,&end,&system,&user))return false;
        p.processUser=asUint(user);
        p.processKernel=asUint(system);
        return true;
    };
    auto threadTimes=[&]{
        if(!GetThreadTimes(thread,&created,&end,&system,&user))return false;
        p.threadCreated=asUint(created);
        p.threadUser=asUint(user);
        p.threadKernel=asUint(system);
        return true;
    };
    auto memory=[&]{
        PROCESS_MEMORY_COUNTERS_EX m{};
        m.cb=sizeof(m);
        if(!K32GetProcessMemoryInfo(process,reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m),
                                    sizeof(m)))return false;
        p.faults=m.PageFaultCount;
        p.workingSet=m.WorkingSetSize;
        p.privateUsage=m.PrivateUsage;
        return true;
    };
    // Mirror the order. The narrower thread sample cannot include a tail
    // outside the process sample. Both memory calls stay outside CPU timing.
    if(edge==Edge::Begin)
        p.valid=memory()&&processTimes()&&QueryProcessCycleTime(process,&p.processCycles)&&
                threadTimes()&&QueryThreadCycleTime(thread,&p.threadCycles);
    else
        p.valid=QueryThreadCycleTime(thread,&p.threadCycles)&&threadTimes()&&
                QueryProcessCycleTime(process,&p.processCycles)&&processTimes()&&memory();
    return p;
}
} // namespace studio
#endif
