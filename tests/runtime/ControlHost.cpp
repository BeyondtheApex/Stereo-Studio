// Deliberately link just the transport. A host owns the clock, state and
// policy for accepted commands. No runtime world or presentation required.
#include "runtime/control/Port.hpp"
#include <atomic>
#include <cstdio>
#include <thread>

int main(int argc,char** argv)try{
    using namespace studio;
    using namespace studio::control;
    if(argc!=2||!validChannel(argv[1]))return 2;
    Port port(argv[1]);
    Status status;
    auto& sample=status.sample.emplace();
    constexpr int64_t epoch=1;
    std::atomic<bool> stop{};
    std::jthread input([&]{std::getchar();stop.store(true);});
    while(!stop.load()){
        ++sample.frame;
        port.poll([&](const Request& request)noexcept{
            const auto& command=request.command;
            Reply reply;
            reply.id=command.id;
            reply.epoch=epoch;
            reply.clockUs=now();
            if(request.connection!=port.connection()||(command.epoch&&*command.epoch!=epoch))
                reply.result=Result::Stale;
            else if(command.ttlMs&&reply.clockUs-request.receivedUs>int64_t(*command.ttlMs)*1000)
                reply.result=Result::Expired;
            else if(command.port||command.sampleUs)reply.result=Result::Disabled;
            else if(command.op==Op::Status)reply.result=Result::Snapshot;
            else if(command.op==Op::Subscribe||command.op==Op::Unsubscribe)reply.result=Result::Applied;
            else if(command.op==Op::Style&&command.style){
                status.style=*command.style;
                reply.result=Result::Applied;
            }else reply.result=Result::Disabled;
            reply.status=status;
            return reply;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return 0;
}catch(const std::exception& e){
    std::fprintf(stderr,"Control host: %s\n",e.what());
    return 1;
}
