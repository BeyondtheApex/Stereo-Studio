#pragma once
#include "Device.hpp"
#include <cstdio>
#include <type_traits>

namespace studio::gpu {
namespace detail {
// External calls can block or perform queue work internally. Keep their host
// intervals separate from GPU timestamps and from our own submit receipts.
template<bool Serialize>
auto driverCall(const Device& device,const char* site,auto& invoke){
    const auto begin=device.recordStart();
    uint64_t locked{};
    auto call=[&]{
        if constexpr(Serialize){
            std::lock_guard guard(device.queueMutex);
            if(begin)locked=device.recordStart();
            return invoke();
        }else return invoke();
    };
    // Never write to stdout while holding the application queue mutex.
    auto report=[&](int result,bool hasResult){
        if(begin)std::printf("gpu_driver queue=%p site=%s begin_ns=%llu locked_ns=%llu "
                             "end_ns=%llu result=%d has_result=%d\n",
                             static_cast<void*>(device.queue),site,begin,locked,
                             device.recordStart(),result,int(hasResult));
    };
    if constexpr(std::is_void_v<decltype(call())>){
        call();
        report(0,false);
    }else{
        const auto result=call();
        report(int(result),true);
        return result;
    }
}
} // namespace detail

// Only calls that already own external synchronization belong here.
inline auto queueCall(const Device& device,const char* site,auto invoke){
    return detail::driverCall<true>(device,site,invoke);
}
inline auto driverWait(const Device& device,const char* site,auto invoke){
    return detail::driverCall<false>(device,site,invoke);
}
} // namespace studio::gpu
