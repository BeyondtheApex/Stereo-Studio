#include "Mailbox.hpp"
#include <stdexcept>

namespace studio::runtime {
Mailbox::Mailbox(Host& h,std::string_view channel):
    host(h),world(h.version().world),bus(h.systems()){
    if(!channel.empty())port=std::make_unique<control::Port>(channel);
}
void Mailbox::check()const{
    if(host.version().world!=world)throw std::invalid_argument("Stale Runtime mailbox");
}
uint64_t Mailbox::connection()const{return port?port->connection():0;}
std::span<const wire::RuntimePort> Mailbox::ports()const{check();return bus.ports();}
control::Reply Mailbox::request(const control::Request& r,uint64_t connection,control::Time nowUs){
    using namespace control;
    check();
    const auto epoch=host.version().generation;
    bus.expire(connection,epoch,nowUs);
    Reply reply{};
    const auto& cmd=r.command;
    reply.id=cmd.id;reply.clockUs=nowUs;reply.epoch=Time(epoch);
    if(!connection||r.connection!=connection||(cmd.epoch&&*cmd.epoch!=reply.epoch))
        reply.result=Result::Stale;
    else if(!validArguments(cmd)||cmd.version!=reply.version)reply.result=Result::Invalid;
    else if(cmd.port||cmd.op==Op::Receipt)reply.result=bus.request(r,reply,false);
    else if(cmd.op==Op::Status||cmd.op==Op::Subscribe||cmd.op==Op::Unsubscribe){
        reply.result=cmd.op==Op::Status?Result::Snapshot:Result::Applied;
        auto& status=reply.status.emplace();
        bus.telemetry(status);
        // Logical frame and tick belong to the same owner. The Runtime has
        // no presentation clock, so presented and presentation remain zero.
        auto& sample=status.sample.emplace();
        sample.tick=sample.frame=Time(host.version().sequence);
        sample.sampleSeconds=sample.simulationSeconds=host.seconds();
    }else reply.result=Result::Disabled;
    if(cmd.op==Op::Subscribe&&reply.result==Result::Snapshot)reply.result=Result::Applied;
    return reply;
}
Step Mailbox::step(uint64_t connection,control::Time nowUs){
    check();
    bus.begin(connection,host.version().generation,nowUs);
    auto result=host.step();
    bus.complete(result.version.sequence,result.version.sequence);
    return result;
}
Step Mailbox::step(){
    check();
    if(port)port->poll([this](const control::Request& r)noexcept{
        return request(r,connection(),control::now());
    });
    return step(connection(),control::now());
}
}
