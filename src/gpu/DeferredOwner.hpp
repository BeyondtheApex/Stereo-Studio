#pragma once
#include "FailedSubmissions.hpp"
#include <cstdio>
#include <exception>
#include <memory>
#include <source_location>
#include <tuple>
#include <type_traits>
#include <utility>

namespace studio::gpu {
// This predicate is for destruction only. Device loss never makes data valid.
constexpr bool terminal(VkResult result)noexcept{
    return result==VK_SUCCESS||result==VK_ERROR_DEVICE_LOST;
}

// The queue owner may acquire the entire allocation without allocating memory
// or invoking a destructor after a failed mandatory wait.
template<class T>
struct DeferredOwner:FailedSubmissions::Entry {
    explicit DeferredOwner(VkDevice device,VkResult(*confirm)(FailedSubmissions::Entry*)noexcept=nullptr)noexcept:
        Entry(device,release,confirm){}
private:
    static void release(Entry* e,VkResult)noexcept{delete static_cast<T*>(e);}
};

template<class... T>
struct Backup final:DeferredOwner<Backup<T...>> {
    explicit Backup(VkDevice device):DeferredOwner<Backup<T...>>(device){}
    std::tuple<T...> owned;
    void take(T&... resources)noexcept{
        static_assert((std::is_nothrow_move_assignable_v<T>&&...));
        owned=std::tuple<T&&...>{std::move(resources)...};
    }
};

template<class Owner>
void retain(FailedSubmissions& failures,std::unique_ptr<Owner>& owner,VkResult reason,
            std::source_location site=std::source_location::current())noexcept{
    std::fprintf(stderr,"GPU work still pending at %s:%u, VkResult %d, retaining resources until device teardown\n",
                 site.file_name(),site.line(),int(reason));
    // A repeated transfer or foreign device here is an ownership error. In
    // either case unwinding would destroy objects still referenced by Vulkan.
    if(!owner||!failures.hold(*owner,reason))std::terminate();
    owner.release();
}
} // namespace studio::gpu
