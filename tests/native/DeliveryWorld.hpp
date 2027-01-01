#pragma once
#include "runtime/control/Bus.hpp"
#include "runtime/entities/Registry.hpp"
#include "runtime/native/Runtime.hpp"
#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace studio::control::test {
inline void expect(bool ok,const char* what){if(!ok)throw std::runtime_error(what);}

struct World {
    entities::Registry db;
    native::Runtime runtime;
    Bus bus;
    uint64_t connection=3,epoch=1,frame=7;
    Time nowUs=10000;
    uint32_t command{},output{};
    bool replay{};
    explicit World(std::span<const std::filesystem::path> paths,bool replaying=false)
        :runtime(paths),bus(runtime),replay(replaying){
        runtime.activate(runtime.stage(db,epoch,120,replay));
        auto& plan=runtime.catalog();
        for(uint32_t i=0;i<plan.exposed.size();++i){
            auto& type=*plan.streams[plan.exposed[i]].type;
            if(type.kind==STUDIO_COMMAND)command=i+1;
            if(type.kind==STUDIO_RESOURCE)output=i+1;
        }
        expect(command&&output,"Failed to discover generic ports");
    }
    Reply query(Command cmd,Result want,bool locked=false){
        Reply reply{};
        reply.clockUs=nowUs;reply.epoch=Time(epoch);
        auto actual=bus.request({cmd,nowUs,connection},reply,locked);
        if(actual!=want){
            std::cerr<<"op "<<int(cmd.op)<<" got "<<int(actual)<<" want "<<int(want)<<"\n";
            throw std::runtime_error("Wrong result");
        }
        return reply;
    }
    Command send(uint32_t level)const{
        Command cmd{.op=Op::Send};
        cmd.port=command;cmd.epoch=Time(epoch);cmd.ttlMs=1;
        cmd.value.emplace().words[0]=level;
        return cmd;
    }
    Reply ticket(Time id,Result want){
        Command cmd{.op=Op::Receipt};
        cmd.ticket=id;cmd.epoch=Time(epoch);
        return query(cmd,want);
    }
    wire::RuntimeBus stats(){
        Status status{};
        bus.telemetry(status);
        return status.bus.value();
    }
    void advance(){
        ++frame;
        bus.begin(connection,epoch,nowUs);
        native::Sample sample{{db.world(),epoch,frame},frame*2,{frame,frame/60.,true}};
        for(auto id:runtime.before())runtime.invoke(id,sample);
        runtime.dispatch(sample);
        bus.complete(frame,frame*2);
    }
    void reset(){
        db.revoke();++epoch;
        runtime.activate(runtime.stage(db,epoch,120,replay));
    }
};
} // namespace studio::control::test
