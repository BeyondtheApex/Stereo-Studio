#pragma once
#include "Protocol.hpp"
#include <rigtorp/SPSCQueue.h>
#include <atomic>
#include <memory>

namespace studio::control {
// One transport worker and one world owner. The worker reserves an answer
// for each admitted request and drains the entire batch before reading more.
class Port {
    struct Transport;
    std::atomic<std::uint64_t> connected{};
    rigtorp::SPSCQueue<Request> requests{capacity};
    rigtorp::SPSCQueue<Reply> answers{capacity};
    std::optional<Reply> deferred;
    std::unique_ptr<Transport> transport;
public:
    explicit Port(std::string_view channel);
    ~Port();
    std::uint64_t connection()const noexcept{return connected.load(std::memory_order_acquire);}
    template<class Accept> void poll(Accept&& accept)noexcept{
        if(deferred){
            if(!answers.try_push(*deferred))return;
            deferred.reset();
        }
        for(std::size_t i=0;i<capacity;++i){
            auto* request=requests.front();
            if(!request)break;
            auto reply=accept(*request);
            requests.pop();
            // Keep an already applied command's answer without ever blocking
            // or re-running a discrete command if the pipe consumer stalls.
            if(!answers.try_push(reply)){deferred=reply;return;}
        }
    }
};
} // namespace studio::control
