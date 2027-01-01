#include "Protocol.hpp"
#include "../devices/Pose.hpp"
#include "contracts/generated/OutputsJson.hpp"
#include "core/Document.hpp"
#include <stdexcept>

namespace studio::control {
bool validArguments(const Command& command)noexcept{
    const auto op=command.op;
    if((op==Op::View)!=command.view.has_value()||
       (op==Op::Style)!=command.style.has_value()||
       (op==Op::Camera)!=command.camera.has_value()||
       (op==Op::Pose)!=command.pose.has_value()||
       (op==Op::Subscribe)!=command.intervalMs.has_value())return false;
    if((op==Op::Send)!=command.value.has_value()||(op==Op::Receipt)!=command.ticket.has_value())return false;
    if(command.slot&&(!command.port||command.row||op==Op::Send))return false;
    if(command.port){
        if(!command.epoch||!*command.port||(op!=Op::Port&&op!=Op::Send&&op!=Op::Subscribe&&op!=Op::Status))return false;
    }else if(op==Op::Send||op==Op::Port||command.row)return false;
    if((op==Op::Send&&(!command.ttlMs||command.row))||
       (op==Op::Receipt&&(!command.epoch||*command.ticket<=0)))return false;
    if(command.source&&op!=Op::Source&&op!=Op::Claim&&op!=Op::Release&&op!=Op::Camera&&op!=Op::Pose)
        return false;
    if((op==Op::Source||op==Op::Pose)&&!command.source)return false;
    if(op==Op::Claim||op==Op::Camera||op==Op::Pose){
        if(!command.epoch||!command.ttlMs)return false;
        if(op!=Op::Claim&&!command.sampleUs)return false;
    }
    if(command.pose&&!devices::unitRotation(*command.pose))return false;
    return !command.sampleUs||command.ttlMs.has_value();
}
namespace {
struct CommandLimits : core::DocumentLimits {
    static constexpr size_t levels=4;
    static constexpr auto duplicate="Duplicate property";
    void open(size_t depth,bool object)const{
        if(!object&&depth!=2)throw std::invalid_argument("Unexpected list");
        if(object&&depth>=2)throw std::invalid_argument("Unexpected object");
    }
};
}
Command decode(std::string_view line){
    if(line.empty()||line.size()>maxLine||line.find('\0')!=line.npos)
        throw std::invalid_argument("Invalid command length");
    auto command=core::Document::decode<Command,CommandLimits>(line);
    if(!validArguments(command))throw std::invalid_argument("Unexpected command argument");
    return command;
}
std::string encode(const Reply& response){
    return nlohmann::json(response).dump()+'\n';
}
} // namespace studio::control
